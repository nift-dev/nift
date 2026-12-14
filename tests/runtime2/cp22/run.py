#!/usr/bin/env python3
"""CP22 coroutine fixtures: legacy oracle, VM differential, refusals, mutants.

  run.py --nift ./nift --mode legacy      legacy (NIFT_VM=0) == recorded goldens
  run.py --nift ./nift --mode vm          NIFT_VM=require == legacy golden (or the
                                          case's .r2 golden under its EXPECT.tsv
                                          policy); real VM execution checked in
                                          NIFT_VM_STATS (outcome, vm_executions,
                                          legacy_executions, coroutine statistics)
  run.py --nift ./nift --mode refuse      NIFT_VM=1: refused before execution with
                                          the exact REFUSE.tsv reason (vm_executions
                                          0), output == legacy golden
  run.py --nift ./nift --mode trace       tr_*.f: the Host-op trace (NIFT_TRACE_HOST) of
                                          each context ("script", "script/async#N", ...)
                                          is the legacy one, in order (rt-diff's rule)
  run.py --nift ./nift --mode default     the contractual default (no test switches):
                                          each case runs on the VM == its golden, or is
                                          refused before execution for an admission
                                          reason and legacy == its golden
  run.py --nift ./nift --mode vm-only     VM-determinism fixtures (vm-only/*.f) ==
                                          their .vm goldens (legacy is racy there)
  run.py --nift ./nift --record           (re)write legacy goldens from the oracle
  (binding.py: the for-loop/catch binding rule, prevalidation on, both engines)
  run.py --nift M --mutant N --oracle ./nift --mutant-info M.json
                                          a -DNIFT_CORO_MUTANT=N build must be caught
                                          by its named witness fixtures (MUTANTS)

Crashes, signals, timeouts and missing or malformed statistics are harness
failures, never detections or passes. Every fixture runs in a fresh
temporary directory with a minimal environment.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from fixture_paths import replace_fixture_root
from trace_subprocess import run_traced


HERE = Path(__file__).resolve().parent
CASES = HERE / "cases"
REFUSE = HERE / "refuse"
VM_ONLY = HERE / "vm-only"
TIMEOUT = int(os.environ.get("CP22_TIMEOUT", "120"))

# Mutant witnesses: fixture -> the exact observable signature of the defect.
# A detection needs a real VM execution (statistics written, vm_executions 1)
# and this signature; anything else is a miss or a harness failure.
MUTANTS = {
    1: ("lost wakeup", {"a02_nested_many.f": {"exit": 70, "outcome": "internal-error",
                                              "reason": "coroutine deadlock"}}),
    2: ("double resume", {"vm-only/v_double_resume.f": {"stdout": b"b\nc\nm\n", "exit": 0, "outcome": "vm"}}),
    3: ("timer fires early", {"vm-only/v_timer_not_early.f": {"stdout": b"false\n", "exit": 0, "outcome": "vm"}}),
    4: ("task frames leaked", {"vm-only/v_heap_baseline.f": {"stdout": b"done\n", "exit": 0, "outcome": "vm",
                                                             "heap_live_min": 4000000}}),
    5: ("await result from the wrong future", {"await_done_order.f": {"stdout": b"60\n60\n", "exit": 0,
                                                                  "outcome": "vm"}}),
    6: ("task global writes reach the caller", {"iso_global_snapshot.f": {"stdout": b"11\n11\n", "exit": 0,
                                                                          "outcome": "vm"}}),
    7: ("drain skipped", {"drain_exit.f": {"stdout": b"main\n", "exit": 0, "outcome": "vm"}}),
    8: ("awaited Error re-stamped at the await", {"err_thrown.f": {"stdout": b"boom\nuser.raised\n3\n12\n",
                                                                  "exit": 1, "outcome": "vm-error"}}),
    9: ("structured completion skipped", {"drain_structured.f": {"stdout": b"2\nafter\ninner done\n", "exit": 0,
                                                                 "outcome": "vm"}}),
    10: ("no preemption", {"vm-only/v_preempt.f": {"stdout": b"false\n", "exit": 0, "outcome": "vm"}}),
    11: ("await accepts a thread handle", {"th_await_thread.f": {"stdout": b"4\n4\n", "exit": 0, "outcome": "vm"}}),
    12: ("cooperative admission disabled", {"refuse/r_ca_cpu_loop.f": {"exit": 0, "outcome": "vm"},
                                           "refuse/r_ca_blocking_host.f": {"stdout": b"false\n", "exit": 0,
                                                                           "outcome": "vm"}}),
    14: ("A1 off (blocking Host calls admitted)", {"refuse/r_ca_main_blocking.f": {"stdout": b"true\n1\n", "exit": 0,
                                                                                "outcome": "vm"}}),
    15: ("A2 off (task recursion admitted)", {"refuse/r_ca_recursion.f": {"stdout": b"610\n", "exit": 0,
                                                                          "outcome": "vm"}}),
    16: ("A3 off (non-suspending task loops admitted)", {"refuse/r_ca_cpu_loop.f": {"exit": 0, "outcome": "vm"}}),
    17: ("A4 off (data-proportional built-ins admitted)", {"refuse/r_ca_cpu_native.f": {"exit": 0, "outcome": "vm"}}),
    # r_share_closure.f is also refused by A4 (GetUpvalue) under M18; this
    # witness's capturing lambdas never run as task code.
    18: ("captured cells admitted (coro-capture off)", {"refuse/r_share_closure_ret.f": {"stdout": b"32\n12\n", "exit": 0,
                                                                                         "outcome": "vm"}}),
    19: ("A3 accepts a sleep anywhere in the body (continue skips it)", {"refuse/r_f4_continue.f": {"exit": 0,
                                                                                              "outcome": "vm"}}),
    20: ("calls through values (callable fields) not followed", {"refuse/r_f3_member_loop.f": {"exit": 0,
                                                                                             "outcome": "vm"}}),
    # Round 7 (R2-1, R2-4): A3 identifies the suspension by the compiled
    # operation (a Sleep, with a constant >= 1), never by a callee's spelling.
    21: ("A3 identity dropped (any call counts as the suspension)", {
        "refuse/r_r2_identity_user_fn.f": {"stdout": b"20000\n", "exit": 0, "outcome": "vm"},
        "refuse/r_r2_identity_value_call.f": {"stdout": b"20000\n", "exit": 0, "outcome": "vm"},
        "refuse/r_r2_identity_builtin.f": {"stdout": b"20000\n", "exit": 0, "outcome": "vm"}}),
    22: ("A3 argument dropped (any Sleep counts, sleep(0) or a variable)", {
        "refuse/r_ca_sleep_zero_loop.f": {"stdout": b"10\n", "exit": 0, "outcome": "vm"},
        "refuse/r_r2_sleep_variable.f": {"stdout": b"20000\n", "exit": 0, "outcome": "vm"}}),
    # Independent review R3 Q1 (2026-10-28): the two remaining A3 soundness
    # conditions, each with a witness that flips only under its own mutant.
    23: ("A3 join check dropped (the Sleep argument reached by another path)", {
        "refuse/r_r3_sleep_ternary_join.f": {"stdout": b"20000\n", "exit": 0, "outcome": "vm"}}),
    24: ("A3 handler edge dropped (a throw in try skips the Sleep)", {
        "refuse/r_r3_handler_skips_sleep.f": {"stdout": b"20000\n", "exit": 0, "outcome": "vm"}}),
    # A5 is a cooperative-model rule: CP23's parallel default skips cooperative
    # admission, so it admits these `_default` fixtures on the oracle too
    # (tests/runtime2/cp23/CP22-CLASSIFICATION.tsv: vm, legacy-golden) and M13
    # is invisible there. The witnesses therefore run, on the oracle and on the
    # mutant alike, under the cooperative model with A5 on (`env`:
    # NIFT_VM_COOPERATIVE_THREADS=1 without NIFT_VM_COOPERATIVE_OBSERVE), where
    # the oracle still refuses each for its coro-observe reason and M13 runs it.
    13: ("scheduling observations admitted", {
        "refuse/r_obs_print_default.f": {"stdout": b"task 1\n2\n", "exit": 0, "outcome": "vm", "env": "A5_ON"},
        "refuse/r_obs_epoch_default.f": {"stdout": b"true\n2\n", "exit": 0, "outcome": "vm", "env": "A5_ON"},
        "refuse/r_obs_done_default.f": {"stdout": b"true\n2\n", "exit": 0, "outcome": "vm", "env": "A5_ON"},
        "refuse/r_obs_status_default.f": {"stdout": b"done\n", "exit": 0, "outcome": "vm", "env": "A5_ON"},
        "refuse/r_obs_task_epoch_default.f": {"stdout": b"true\n", "exit": 0, "outcome": "vm", "env": "A5_ON"}}),
}
# Named witness run conditions (a signature's `env`), replacing the corpus
# switches for that witness on both the oracle and the mutant.
#   A5_ON  the cooperative model (thread() as a cooperative task, the CP22
#          admission rules) with A5 on: scheduling observations refused
WITNESS_ENV = {"A5_ON": {"NIFT_VM_COOPERATIVE_THREADS": "1"}}


def table(path):
    rows = []
    if path.exists():
        for line in path.read_text().splitlines():
            line = line.rstrip()
            if line.strip() and not line.lstrip().startswith("#"):
                rows.append(line.split("\t"))
    return rows


# Non-contractual test switches (record §12): cooperative thread() and A5 off
# (scheduling observations admitted). Every VM run of the corpus sets them,
# except fixtures named `*_default.f` and the `default` mode, which check the
# contractual default.
SWITCHES = {"NIFT_VM_COOPERATIVE_THREADS": "1", "NIFT_VM_COOPERATIVE_OBSERVE": "1"}
# Reasons the contractual default may refuse a fixture for (record §12.1).
DEFAULT_REASONS = ("coro-observe:", "coro-task-", "coro-blocking-host:", "callable:thread")


def run(nift, folder, name, vm=None, extra=None, trace=None, switches=True):
    with tempfile.TemporaryDirectory(prefix="cp22-") as d:
        shutil.copy(folder / name, Path(d) / name)
        module = folder / (name[:-2] + ".m.nft")
        if module.exists():
            shutil.copy(module, Path(d) / "m.nft")
        stats = Path(d) / "stats.jsonl"
        env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": d, "TMPDIR": d, "LANG": "C",
               "LC_ALL": "C", "TZ": "UTC", "NIFT_PREVALIDATE": "off"}
        if not vm:
            # The legacy oracle (review of C67-C71, S-1): an unset NIFT_VM requires the VM since
            # the VM-default policy, so legacy is selected explicitly.
            env["NIFT_VM"] = "0"
        if vm:
            env.update({"NIFT_VM": vm, "NIFT_VM_STATS": str(stats)})
            # thread() compiles only with the cooperative opt-in (owner decision
            # pending); `*_default.f` fixtures check the default refusal.
            if switches and not name.endswith("_default.f"):
                env.update(SWITCHES)
        else:
            env["NIFT_VM"] = "0"  # explicit legacy engine (VM-default policy)
        env.update(extra or {})
        try:
            if trace is None:
                p = subprocess.run([nift, name], cwd=d, env=env, stdin=subprocess.DEVNULL, capture_output=True,
                                   timeout=TIMEOUT)
            else:
                p = run_traced([nift, name], Path(d) / "trace.jsonl", cwd=d, env=env, timeout=TIMEOUT)
            code = p.returncode
            out, err = p.stdout, p.stderr
        except subprocess.TimeoutExpired:
            return (b"", b"", "timeout"), None
        if trace is not None:
            trace.extend(replace_fixture_root((Path(d) / "trace.jsonl").read_text(), d, "$ROOT").splitlines())
        out, err = replace_fixture_root(out, d, "$ROOT"), replace_fixture_root(err, d, "$ROOT")
        st = None
        if vm and stats.exists():
            try:
                st = json.loads(stats.read_text().splitlines()[-1])
            except (OSError, IndexError, ValueError):
                st = None
        return (out, err, code), st


def golden(folder, name, suffix=""):
    stem = folder / name[:-2]
    try:
        return ((Path(str(stem) + suffix + ".stdout")).read_bytes(), (Path(str(stem) + suffix + ".stderr")).read_bytes(),
                int((Path(str(stem) + suffix + ".exit")).read_text().strip()))
    except OSError:
        return None


def harness_problem(result, st, executed=True):
    if result[2] == "timeout":
        return "harness: timeout"
    if not isinstance(result[2], int) or result[2] < 0 or result[2] >= 128:
        return f"harness: abnormal exit {result[2]}"
    if st is None:
        return "harness: statistics missing or malformed"
    for key in ("outcome", "vm_executions", "legacy_executions"):
        if key not in st:
            return f"harness: statistics without {key}"
    if executed and (st.get("vm_executions") != 1 or st.get("legacy_executions") != 0):
        return f"harness: not a real VM execution (vm={st.get('vm_executions')}, legacy={st.get('legacy_executions')})"
    return None


def check_vm(nift, name, policy):
    want = golden(CASES, name, ".r2") if policy else golden(CASES, name)
    if want is None:
        return [f"missing golden for {name}"]
    result, st = run(nift, CASES, name, "require")
    bad = harness_problem(result, st)
    if bad:
        return [bad + f" (stderr {result[1][:200]!r})"]
    problems = []
    if result != want:
        problems.append(f"VM {result!r} != expected {want!r}")
    expected_outcome = "vm" if want[2] == 0 else "vm-error"
    if st.get("outcome") != expected_outcome:
        problems.append(f"outcome {st.get('outcome')} != {expected_outcome} ({st.get('reason')})")
    if "coro_spawned" not in st:
        problems.append("no coroutine statistics (not a coroutine unit?)")
    if policy:
        legacy = golden(CASES, name)
        if legacy is None or legacy == want:
            problems.append(f"policy {policy}: the legacy golden must differ from the .r2 golden")
        elif not policy_ok(policy, legacy, want):
            problems.append(f"policy {policy} does not describe the difference {legacy!r} -> {want!r}")
    return problems


def default_policy_ok(name, policy, legacy, vm):
    """CP23 owner-approved uncaught parallel join context, one exact fixture.
    Cooperative VM and legacy expectations remain separate and unchanged.
    No location, exit, stdout, or unrelated diagnostic difference is allowed.
    """
    if name != "th_error_uncaught.f" or policy != "CP23:uncaught-thread-boundary":
        return False
    original = (b"start\n", b"error: $ROOT/th_error_uncaught.f:1:13: boom\n", 1)
    projected = (original[0], b"error: $ROOT/th_error_uncaught.f:1:13: thread: boom\n", 1)
    return legacy == original and vm == projected


def check_default(nift, name, policy):
    """The contractual default (no switches, NIFT_VM=1): either the fixture
    runs on the VM with the expected output, or it is refused before
    execution for an admission reason and legacy produces its golden."""
    result, st = run(nift, CASES, name, "1", switches=False)
    bad = harness_problem(result, st, executed=False)
    if bad:
        return [bad], None
    if st.get("outcome") in ("vm", "vm-error"):
        default_policy = dict(table(HERE / "DEFAULT_EXPECT.tsv")).get(name)
        want = golden(CASES, name, ".parallel") if default_policy else (
            golden(CASES, name, ".r2") if policy else golden(CASES, name))
        if default_policy and not default_policy_ok(name, default_policy, golden(CASES, name), want):
            return [f"invalid default diagnostic contract: {name} ({default_policy})"], None
        if st.get("vm_executions") != 1 or st.get("legacy_executions") != 0:
            return [f"not one VM execution ({st})"], None
        return ([] if result == want else [f"VM {result!r} != expected {want!r}"]), "vm"
    reason = st.get("reason", "")
    problems = []
    if st.get("outcome") != "fallback" or st.get("vm_executions") != 0:
        problems.append(f"outcome {st.get('outcome')} vm_executions={st.get('vm_executions')}")
    if not reason.startswith(DEFAULT_REASONS):
        problems.append(f"refused for {reason!r}, not an admission reason")
    if result != golden(CASES, name):
        problems.append(f"fallback output {result!r} != legacy golden")
    return problems, reason


POLICY_PREFIX = {"D-009#5-future": "future: ", "D-009#5-thread": "thread: "}


def correction_ok(policy, legacy, vm):
    """Deliberate semantic corrections (record §13): the VM's .r2 golden is the
    defined Runtime 2.0 behaviour; the legacy golden shows the legacy quirk.
      correction:lexical-scope   legacy resolves a free name in the caller's
                                 dynamic scope; same exit status, other stdout
      correction:lambda-registry legacy fails with `invalid lambda` (its per-worker
                                 lambda table); the VM succeeds
      correction:lambda-identity legacy's per-worker lambda ids collide: lambdas
                                 from different tasks compare equal, or a call
                                 runs another lambda; both exit 0, other stdout"""
    if policy == "correction:lexical-scope":
        return legacy[2] == vm[2] == 0 and legacy[0] != vm[0]
    if policy == "correction:lambda-registry":
        return legacy[2] == 1 and b"invalid lambda" in legacy[1] and vm[2] == 0
    if policy == "correction:lambda-identity":
        return legacy[2] == vm[2] == 0 and legacy[1] == vm[1] == b"" and legacy[0] != vm[0]
    return False


def policy_ok(policy, legacy, vm):
    """R11 first-class async values: legacy's named-async-value defect (the
    future fails with `invalid async callable`) is not reproduced; the VM
    returns a real future and the .r2 golden defines the result."""
    if policy == "R11:async-value-first-class":
        return legacy != vm and vm[2] == 0 and (
            legacy[2] == 1 or b"invalid async callable" in legacy[1])
    if policy == "R11:thread-async-runtime-error":
        return legacy != vm and legacy[2] == 0 and vm[2] == 1 and b"thread: invalid async callable" in vm[1]
    """D-009#5 through await (`future: `) or a thread's join (`thread: `):
    legacy reports a task's fatal error at the task's return statement with a
    `return: ` prefix after the task prefix; the VM at the failing expression
    without it. Same stdout and exit, one line."""
    if policy.startswith("correction:"):
        return correction_ok(policy, legacy, vm)
    prefix = POLICY_PREFIX.get(policy)
    if prefix is None:
        return False
    if legacy[0] != vm[0] or legacy[2] != vm[2] or legacy[2] != 1:
        return False
    shape = re.compile(r"^error: ([^\n]*):(\d+):(\d+): (" + re.escape(prefix) + r"[^\n]*)\n\Z")
    lm, vm_m = shape.match(legacy[1].decode()), shape.match(vm[1].decode())
    if not lm or not vm_m or lm.group(1) != vm_m.group(1):
        return False
    lmsg = lm.group(4)
    while prefix + "return: " in lmsg:
        lmsg = lmsg.replace(prefix + "return: ", prefix)
    # Same message once legacy's return: prefixes go; the VM's position is
    # the failing expression, on the same line, after legacy's `return`.
    return lmsg == vm_m.group(4) and lm.group(2) == vm_m.group(2) and int(vm_m.group(3)) > int(lm.group(3))


def check_refuse(nift, name, reason, env=None):
    want = golden(REFUSE, name)
    if want is None:
        return [f"missing golden for {name}"]
    result, st = run(nift, REFUSE, name, "1", extra=env, switches=env is None)
    bad = harness_problem(result, st, executed=False)
    if bad:
        return [bad]
    problems = []
    if st.get("outcome") != "fallback" or st.get("reason") != reason or st.get("vm_executions") != 0:
        problems.append(f"expected fallback:{reason}, got {st.get('outcome')}/{st.get('reason')} "
                        f"vm_executions={st.get('vm_executions')}")
    if result != want:
        problems.append(f"fallback output {result!r} != legacy {want!r}")
    return problems


def check_vm_only(nift, name):
    want = golden(VM_ONLY, name, ".vm")
    if want is None:
        return [f"missing .vm golden for {name}"]
    result, st = run(nift, VM_ONLY, name, "require")
    bad = harness_problem(result, st)
    if bad:
        return [bad]
    return [] if result == want else [f"VM {result!r} != {want!r}"]


def by_context(lines):
    contexts = {}
    for line in lines:
        entry = json.loads(line)
        ctx = entry.pop("ctx", "?")
        contexts.setdefault(ctx, []).append(json.dumps(entry, sort_keys=True))
    return contexts


def check_trace(nift, name):
    legacy_lines, vm_lines = [], []
    legacy, _ = run(nift, CASES, name, None, trace=legacy_lines)
    vm, st = run(nift, CASES, name, "require", trace=vm_lines)
    bad = harness_problem(vm, st)
    if bad:
        return [bad]
    problems = []
    if legacy != vm:
        problems.append(f"output differs: legacy {legacy!r} VM {vm!r}")
    lc, vc = by_context(legacy_lines), by_context(vm_lines)
    if not legacy_lines:
        problems.append("legacy wrote no trace (fixture or harness defect)")
    if lc != vc:
        problems.append(f"trace differs: legacy {lc} VM {vc}")
    return problems


def record(nift):
    for folder in (CASES, REFUSE):
        for path in sorted(folder.glob("*.f")):
            result, _ = run(nift, folder, path.name)
            if result[2] == "timeout":
                print(f"record: timeout {path.name}")
                return 1
            stem = folder / path.name[:-2]
            Path(str(stem) + ".stdout").write_bytes(result[0])
            Path(str(stem) + ".stderr").write_bytes(result[1])
            Path(str(stem) + ".exit").write_text(f"{result[2]}\n")
            print(f"recorded {folder.name}/{path.name}: exit {result[2]}")
    return 0


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def mutant(args):
    n = args.mutant
    label, witnesses = MUTANTS[n]
    info = json.loads(Path(args.mutant_info).read_text()) if args.mutant_info else {}
    if info.get("mutant") != n or info.get("sha256") != sha256(args.nift) or \
            info.get("normal_sha256") != sha256(args.oracle):
        print(f"FAIL coroutine mutant {n}: harness: provenance manifest does not match the binaries")
        return 1
    # Provenance by content: the mutant binary and at least one of its
    # CP22 objects differ from the normal build (an unmutated build is no kill).
    changed = sorted(o for o, (m, normal) in info.get("objects", {}).items() if m != normal)
    if info["sha256"] == info["normal_sha256"] or not changed:
        print(f"FAIL coroutine mutant {n}: harness: provenance: the mutant is identical to the normal build")
        return 1
    print(f"ok   mutant {n} provenance: changed objects {changed}")
    failures, detected = 0, []
    for key, sig in witnesses.items():
        env = None
        if "env" in sig:
            if sig["env"] not in WITNESS_ENV or not key.startswith("refuse/"):
                failures += 1
                print(f"FAIL mutant {n} {key}: harness: unknown or misplaced witness env {sig['env']!r}")
                continue
            env = WITNESS_ENV[sig["env"]]
        if key.startswith("refuse/"):  # a refusal witness: the mutant runs what the oracle refuses
            folder, name = REFUSE, key.split("/", 1)[1]
            reasons = {r[0]: r[1] for r in table(HERE / "REFUSE.tsv")}
            base = check_refuse(args.oracle, name, reasons.get(name, ""), env)
        else:
            folder, name = (VM_ONLY, key.split("/", 1)[1]) if key.startswith("vm-only/") else (CASES, key)
            base = check_vm_only(args.oracle, name) if folder is VM_ONLY else check_vm(args.oracle, name, None)
        if base:
            failures += 1
            print(f"FAIL mutant {n} {key}: oracle build fails its own gate: {base}")
            continue
        result, st = run(args.nift, folder, name, "require", extra=env, switches=env is None)
        bad = harness_problem(result, st)
        if bad:
            failures += 1
            print(f"FAIL mutant {n} {key}: {bad}")
            continue
        ok = result[2] == sig["exit"] and st.get("outcome") == sig["outcome"]
        if "stdout" in sig:
            ok = ok and result[0] == sig["stdout"]
        if "reason" in sig:
            ok = ok and st.get("reason") == sig["reason"]
        if "heap_live_min" in sig:
            ok = ok and int(st.get("heap_live", 0)) >= sig["heap_live_min"]
        if ok:
            detected.append(key)
            print(f"ok   mutant {n} ({label}) {key}: detected (outcome={st.get('outcome')}, "
                  f"reason={st.get('reason')!r}, heap_live={st.get('heap_live')})")
        else:
            print(f"miss mutant {n} ({label}) {key}: stdout={result[0]!r} exit={result[2]} "
                  f"outcome={st.get('outcome')} reason={st.get('reason')!r} heap_live={st.get('heap_live')}; "
                  f"expected {sig}")
    missed = sorted(set(witnesses) - set(detected))
    if failures or missed:
        print(f"FAIL coroutine mutant {n} ({label}): missed {missed}; {failures} harness failure(s)")
        return 1
    print(f"PASS coroutine mutant {n} ({label}): detected by {', '.join(detected)}")
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--mode", choices=["legacy", "vm", "refuse", "vm-only", "trace", "default"])
    ap.add_argument("--record", action="store_true")
    ap.add_argument("--mutant", type=int, choices=sorted(MUTANTS))
    ap.add_argument("--oracle")
    ap.add_argument("--mutant-info")
    ap.add_argument("--only")
    ap.add_argument("--cases", help="fixture directory override (negative controls only)")
    args = ap.parse_args()
    global CASES
    if args.cases:
        CASES = Path(args.cases).resolve()
    args.nift = os.path.abspath(args.nift)
    if args.record:
        return record(args.nift)
    if args.mutant:
        if not args.oracle:
            print("FAIL: --oracle is required with --mutant")
            return 1
        args.oracle = os.path.abspath(args.oracle)
        return mutant(args)
    expect = {row[0]: (row[1] if len(row) > 1 else "") for row in table(HERE / "EXPECT.tsv")}
    failures, count = 0, 0
    if args.mode == "legacy":
        for folder in (CASES, REFUSE):
            for path in sorted(folder.glob("*.f")):
                if args.only and args.only not in path.name:
                    continue
                count += 1
                result, _ = run(args.nift, folder, path.name)
                if result != golden(folder, path.name):
                    failures += 1
                    print(f"FAIL legacy {folder.name}/{path.name}: {result!r}")
    elif args.mode == "vm":
        for path in sorted(CASES.glob("*.f")):
            if args.only and args.only not in path.name:
                continue
            count += 1
            problems = check_vm(args.nift, path.name, expect.get(path.name, ""))
            if problems:
                failures += 1
                print(f"FAIL vm {path.name}: " + "; ".join(problems))
            else:
                print(f"ok   vm {path.name}")
    elif args.mode == "refuse":
        # CP23 reclassified part of this historical corpus
        # (tests/runtime2/cp23/CP22-CLASSIFICATION.tsv): a row it runs on the
        # VM may, under this lane's own conditions, either still fall back
        # exactly as CP22 recorded (reason and legacy output: check_refuse) or
        # run on the VM with legacy's output. A row with a qualified CP23 policy
        # that runs on the VM is checked by test-runtime2-cp23 and listed here.
        # Integration review addendum: rows are never skipped wholesale.
        cp23 = {r[0]: r for r in table(HERE.parent / "cp23" / "CP22-CLASSIFICATION.tsv")}
        for name, reason in ((r[0], r[1]) for r in table(HERE / "REFUSE.tsv")):
            count += 1
            row = cp23.get(name)
            if row is not None and row[2] in ("vm", "vm-error"):
                if row[1] != reason:
                    failures += 1
                    print(f"FAIL refuse {name}: CP23 classification records CP22 reason {row[1]!r}, REFUSE.tsv {reason!r}")
                    continue
                result, st = run(args.nift, REFUSE, name, "1")
                bad = harness_problem(result, st, executed=False)
                if bad:
                    failures += 1
                    print(f"FAIL refuse {name}: {bad} (exit {result[2]})")
                    continue
                if st.get("outcome") == "fallback":
                    problems = check_refuse(args.nift, name, reason)
                elif st.get("outcome") in ("vm", "vm-error") and st.get("legacy_executions") == 0:
                    if row[4] != "legacy-golden":
                        print(f"CP23 refuse {name}: VM ({row[4]}); checked by test-runtime2-cp23")
                        continue
                    want = golden(REFUSE, name)
                    problems = [] if result == want else [f"VM output {result!r} != legacy {want!r}"]
                else:
                    problems = [f"unexpected outcome {st.get('outcome')}/{st.get('reason')}"]
                if problems:
                    failures += 1
                    print(f"FAIL refuse {name}: " + "; ".join(problems))
                else:
                    print(f"ok   refuse {name} (CP23 {row[2]}: {st.get('outcome')})")
                continue
            problems = check_refuse(args.nift, name, reason)
            if problems:
                failures += 1
                print(f"FAIL refuse {name}: " + "; ".join(problems))
            else:
                print(f"ok   refuse {name} ({reason})")
        listed = {r[0] for r in table(HERE / "REFUSE.tsv")}
        unlisted = sorted(p.name for p in REFUSE.glob("*.f") if p.name not in listed)
        if unlisted:
            failures += 1
            print(f"FAIL refuse: fixtures without a REFUSE.tsv reason: {unlisted}")
    elif args.mode == "trace":
        for path in sorted(CASES.glob("tr_*.f")):
            count += 1
            problems = check_trace(args.nift, path.name)
            if problems:
                failures += 1
                print(f"FAIL trace {path.name}: " + "; ".join(problems))
            else:
                print(f"ok   trace {path.name}")
    elif args.mode == "default":
        admitted, refused = [], {}
        for path in sorted(CASES.glob("*.f")):
            count += 1
            problems, outcome = check_default(args.nift, path.name, expect.get(path.name, ""))
            if problems:
                failures += 1
                print(f"FAIL default {path.name}: " + "; ".join(problems))
                continue
            if outcome == "vm":
                admitted.append(path.name)
            else:
                refused.setdefault(outcome.split(":")[0] + (":" + outcome.split(":")[1] if ":" in outcome else ""),
                                   []).append(path.name)
            print(f"ok   default {path.name} ({outcome})")
        print(f"default: {len(admitted)} admitted on the VM: {' '.join(admitted)}")
        for reason, names in sorted(refused.items()):
            print(f"default: {len(names)} refused ({reason}): {' '.join(names)}")
    elif args.mode == "vm-only":
        for path in sorted(VM_ONLY.glob("*.f")):
            count += 1
            problems = check_vm_only(args.nift, path.name)
            if problems:
                failures += 1
                print(f"FAIL vm-only {path.name}: " + "; ".join(problems))
            else:
                print(f"ok   vm-only {path.name}")
    else:
        ap.error("--mode, --record or --mutant is required")
    print(f"{'PASS' if failures == 0 and count else 'FAIL'} cp22 {args.mode}: {count} case(s), {failures} failure(s)")
    return 0 if failures == 0 and count else 1


if __name__ == "__main__":
    sys.exit(main())
