#!/usr/bin/env python3
"""Runtime 2.0 CP11: differential parity of the VM against the legacy engine.

  vm_parity.py --nift ./nift [--gen N] [--seed S] [--rt-diff] [--timeout T]

1. VM corpus (tests/runtime2/vm-corpus/cp11): every script runs on legacy and
   with NIFT_VM=1; stdout, stderr and exit status must be identical, and the
   VM outcome (vm / vm-error / fallback, with reason) must match the EXPECT
   manifest. Scripts expected to run on the VM must also produce the same
   output under NIFT_VM=require (genuine VM execution, no legacy at all).
2. Generated programs (vm_gen.py, the general-language generator: original
   distribution, representative Nift including unsupported constructs) and
   mutated near-miss programs: legacy vs NIFT_VM=1, all three channels
   identical. The VM-execution and fallback shares (by reason) are reported
   as the coverage metric; there is no coverage threshold (D-016). CP12: a
   `replayed` outcome cannot occur any more and fails the run; every unit
   must have executed exactly once (vm_executions + legacy_executions = 1).
3. --rt-diff: tools/rt-diff over the shared corpora with the CP11 and CP12
   policy files (D-001#4 recursion budget; D-018 class rules); per-script
   outcomes are collected through tools/rt-vm/nift-vm, and every class
   approval must be confirmed by the evidence in the VM statistics.

A difference is approved only through a named policy of vm_policies.py
(D-001#4 recursion budget; D-018c diagnostics checked against the program; no D-018a numbers policy, review round 2). Exit 1 on any
other difference or expectation mismatch.
"""
import argparse, collections, json, os, re, resource, shutil, subprocess, sys, tempfile
from child_address_limit import address_limited

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
# B07: the sharing oracle parses programs with the CP10 parse dump (make .build/rt-parse-dump).
PARSE_DUMP = os.environ.get("VM_PARSE_DUMP", os.path.join(REPO, ".build", "rt-parse-dump"))
sys.path.insert(0, HERE)
import vm_gen  # noqa: E402
import d040_witnesses  # noqa: E402
import vm_policies  # noqa: E402

CORPUS = os.path.join(HERE, "vm-corpus", "cp11")


def run(nift, script, cwd, mode, stats, timeout):
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C", "LC_ALL": "C", "TZ": "UTC",
           "HOME": cwd, "TMPDIR": cwd}
    for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
        if k in os.environ:
            env[k] = os.environ[k]
    if mode:
        env["NIFT_VM"] = mode
        env["NIFT_VM_STATS"] = stats
    else:
        env["NIFT_VM"] = "0"  # explicit legacy engine (VM-default policy)
    try:
        out_path, err_path = os.path.join(cwd, ".stdout"), os.path.join(cwd, ".stderr")
        with open(out_path, "wb") as out, open(err_path, "wb") as err:
            command = [nift, script] if "ASAN_OPTIONS" in os.environ else address_limited([nift, script], 2 << 30)
            p = subprocess.run(command, cwd=cwd, env=env, stdout=out, stderr=err, stdin=subprocess.DEVNULL,
                               timeout=timeout, preexec_fn=limit_child)
        # Compare whole outputs by size and hash, keep a prefix for reports.
        out, err = capped(out_path), capped(err_path)
        if sys.platform == "darwin" and p.returncode == 125 and err.startswith(b"Darwin address-limit launcher:"):
            raise RuntimeError(err.decode(errors="replace"))
        return out, err, p.returncode
    except subprocess.TimeoutExpired:
        return b"", b"timeout", "timeout"


def limit_child():
    """Generated programs can grow strings exponentially; bound both engines."""
    if sys.platform != "darwin" and "ASAN_OPTIONS" not in os.environ:  # ASan reserves terabytes
        resource.setrlimit(resource.RLIMIT_AS, (2 << 30, 2 << 30))
    resource.setrlimit(resource.RLIMIT_FSIZE, (256 << 20, 256 << 20))


def capped(path):
    import hashlib
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        if size <= 1 << 20:
            data = f.read()
            os.unlink(path)
            return data
        head = f.read(4096)
    digest = hashlib.sha256(open(path, "rb").read()).hexdigest()
    os.unlink(path)
    return head + f"...[{size} bytes, sha256 {digest}]".encode()


def last_stats(path):
    try:
        lines = open(path).read().splitlines()
    except FileNotFoundError:
        return None
    return json.loads(lines[-1]) if lines else None


def compare(nift, text, name, work, timeout, require=False):
    """Returns (same, legacy result, vm result, vm stats)."""
    d = tempfile.mkdtemp(dir=work)
    path = os.path.join(d, name)
    with open(path, "w") as f:
        f.write(text)
    stats = os.path.join(work, "stats.jsonl")
    if os.path.exists(stats):
        os.unlink(stats)
    a = run(nift, name, d, None, stats, timeout)
    b = run(nift, name, d, "1", stats, timeout)
    st = last_stats(stats)
    if st is not None:
        st["_source"] = text  # for the D-018c site checks (vm_policies.classify)
    c = run(nift, name, d, "require", stats, timeout) if require else None
    shutil.rmtree(d, ignore_errors=True)
    return a == b, a, b, st, c


LIMIT_EXITS = ("timeout", -25, -9)  # timeout, SIGXFSZ (output limit), SIGKILL


def nonterminating(a, b):
    """Both runs hit the time or output limit: an endless program (seen with
    mutants such as `c += 1` -> `c -= 1`); its output prefix depends on speed."""
    return a[2] in LIMIT_EXITS and b[2] in LIMIT_EXITS


def outcome_key(st):
    if not st:
        return "no-stats"
    if st["outcome"] in ("vm", "vm-error"):
        return st["outcome"]
    return f"{st['outcome']}:{st['reason']}"


def single_execution(st):
    """CP12 invariants A-C: one engine, once, chosen before execution."""
    return st is not None and st["outcome"] != "replayed" and \
        st.get("vm_executions", 0) + st.get("legacy_executions", 0) == 1


def classify_difference(a, b, st):
    v, policy = vm_policies.classify(a, b, st)
    return f"approved {policy}" if v == "approved" else v


def verdict(same, a, b, st):
    """'same', 'approved <policy>' (vm_policies.py), 'endless' or 'diff'."""
    if st is not None and not single_execution(st):
        return "diff"
    if same:
        return "same"
    if nonterminating(a, b):
        return "endless"
    return classify_difference(a, b, st)


def show(label, a, b):
    print(f"FAIL {label}")
    for i, ch in enumerate(("stdout", "stderr", "exit")):
        if a[i] != b[i]:
            print(f"  {ch}: legacy={a[i]!r:.300} vm={b[i]!r:.300}")


def copy_fixture_matches(text, legacy, vm, st):
    """Exact D-040 witness (d040_witnesses.py), not a general alias-difference policy."""
    return d040_witnesses.match(text, legacy, vm, st) == "vm-corpus/cp11/replay_alias.f"


def r2_golden(name):
    """B5 (D-NEXT-refsem-b): the Runtime 2.0 golden of an approved difference."""
    stem = os.path.join(CORPUS, name[:-2]) + ".r2"
    return (open(stem + ".stdout", "rb").read(), open(stem + ".stderr", "rb").read(),
            int(open(stem + ".exit").read().strip()))


def r3_golden(name):
    """R3: the pinned Runtime 2.0 result of an approved lexical-declaration
    difference (legacy's prepared `cannot change binding type` vs the VM's
    lexical declaration/parameter type)."""
    stem = os.path.join(CORPUS, name[:-2]) + ".r3"
    return (open(stem + ".stdout", "rb").read(), open(stem + ".stderr", "rb").read(),
            int(open(stem + ".exit").read().strip()))


def legacy_golden(name):
    stem = os.path.join(CORPUS, name[:-2])
    return (open(stem + ".stdout", "rb").read(), open(stem + ".stderr", "rb").read(),
            int(open(stem + ".exit").read().strip()))


def legacy_golden_matches(name, result):
    """Corpus legacy goldens spell the fixture root `$ROOT`; normalize the
    temp path of this run before comparing an approved R6 difference."""
    want = legacy_golden(name)
    pattern = re.compile(rb"(?m)^error: .*/" + re.escape(name.encode()) + rb":")
    stderr = pattern.sub(b"error: $ROOT/" + name.encode() + b":", result[1])
    return (result[0], stderr, result[2]) == want


def corpus(args, work):
    expect, approved = {}, {}
    for line in open(os.path.join(CORPUS, "EXPECT")):
        line = line.split("#")[0].strip()
        if line:
            parts = line.split()
            # B5: `approved=<rule>` (an approved shared-reference difference; the VM gives the
            # .r2 golden exactly, which differs from legacy's): plan section 8 Q3.
            for p in parts[2:]:
                if p.startswith("approved="):
                    approved[parts[0]] = p.split("=", 1)[1]
            parts = [p for p in parts if not p.startswith("approved=")]
            expect[parts[0]] = (parts[1], parts[2] if len(parts) > 2 else "")
    names = sorted(f for f in os.listdir(CORPUS) if f.endswith(".f"))
    failures = 0
    tally = collections.Counter()
    for name in names:
        want = expect.get(name)
        text = open(os.path.join(CORPUS, name)).read()
        same, a, b, st, c = compare(args.nift, text, name, work, args.timeout,
                                    require=bool(want and want[0] in ("vm", "vm-error")))
        got = outcome_key(st)
        tally[got] += 1
        if name in approved:
            if approved[name] == "R3":
                golden = r3_golden(name)
                ok = (single_execution(st) and b == golden and (c is None or c == golden)
                      and legacy_golden_matches(name, a) and golden != a)
                label = "R3"
            else:
                golden = r2_golden(name)
                ok = (single_execution(st) and b == golden and (c is None or c == golden)
                      and legacy_golden_matches(name, a) and golden != a and approved[name] in ("Q3", "R6"))
                label = f"B5 {approved[name]}"
            v = f"approved {label}" if ok else "diff"
            if not ok:
                print(f"FAIL corpus {name}: approved {approved[name]}: VM {b!r:.200} != golden {golden!r:.200}")
        else:
            v = ("approved D-040 independent copy" if single_execution(st) and copy_fixture_matches(text, a, b, st)
                 else verdict(same, a, b, st))
        if v.startswith("approved"):
            tally[v] += 1
        elif v != "same":
            show(f"corpus {name}", a, b)
            failures += 1
        if not want:
            print(f"FAIL corpus {name}: no EXPECT entry (outcome {got})")
            failures += 1
        elif want[0] == "prevalidated":
            # CP13 (D-022 #3): rejected by prevalidation before engine
            # selection, so no VM statistics; the output must still be legacy's.
            if st is not None:
                print(f"FAIL corpus {name}: expected prevalidated (no engine selected), got {got}")
                failures += 1
        elif st is None or st["outcome"] != want[0] or not st["reason"].startswith(want[1]):
            print(f"FAIL corpus {name}: expected {want[0]} {want[1]}, got {got}")
            failures += 1
        elif c is not None and c != a and name not in approved and not copy_fixture_matches(text, a, c, st) and not classify_difference(a, c, st).startswith("approved"):
            show(f"corpus {name} (NIFT_VM=require)", a, c)
            failures += 1
    print(f"vm corpus: {len(names)} scripts, {failures} failures; outcomes {dict(sorted(tally.items()))}")
    return failures


def generated(args, work):
    failures = 0
    tally, mtally = collections.Counter(), collections.Counter()
    for i in range(args.gen):
        text = vm_gen.program(args.seed, i)
        same, a, b, st, _ = compare(args.nift, text, "gen.f", work, args.timeout)
        v = verdict(same, a, b, st)
        tally["nonterminating" if v == "endless" else v if v.startswith("approved") else outcome_key(st)] += 1
        if v == "diff":
            show(f"generated seed {args.seed} index {i}", a, b)
            failures += 1
            if failures > 20:
                break
        mtext, kind = vm_gen.mutate(text, args.seed, i)
        same, a, b, st, _ = compare(args.nift, mtext, "mut.f", work, args.timeout)
        v = verdict(same, a, b, st)
        mtally["nonterminating" if v == "endless" else v if v.startswith("approved") else outcome_key(st)] += 1
        if v == "diff":
            show(f"mutant ({kind}) seed {args.seed} index {i}", a, b)
            print("  program:\n" + "\n".join("    " + l for l in mtext.splitlines()))
            failures += 1
    print(f"generated: {args.gen} programs; outcomes {dict(tally.most_common())}")
    print(f"mutants: {args.gen} programs; outcomes {dict(mtally.most_common())}")
    # Coverage of the general generator is a measured outcome, never a
    # threshold (D-016): report the shares, fail only on differences.
    share = coverage_shares(tally, args.gen)
    print(f"general generator coverage (seed {args.seed}): ran on the VM {share['vm']} of {args.gen} "
          f"({share['vm_pct']:.1f} %; {share['vm_error']} of them ending in a program error), "
          f"fell back {share['fallback']} ({share['fallback_pct']:.1f} %)")
    print(f"  fallback reasons: {share['fallback_reasons']}")
    if args.gen_report:
        with open(args.gen_report, "w") as f:
            json.dump({"seed": args.seed, "count": args.gen, "generated": share,
                       "mutants": coverage_shares(mtally, args.gen)}, f, indent=1, sort_keys=True)
    return failures


def coverage_shares(tally, total):
    fallback = collections.Counter({k.split(":", 1)[1]: n for k, n in tally.items() if k.startswith("fallback:")})
    vm = tally.get("vm", 0) + tally.get("vm-error", 0)
    pct = lambda n: 100.0 * n / max(1, total)  # noqa: E731
    return {"vm": vm, "vm_pct": pct(vm), "vm_error": tally.get("vm-error", 0),
            "fallback": sum(fallback.values()), "fallback_pct": pct(sum(fallback.values())),
            "fallback_reasons": dict(fallback.most_common()),
            "other": {k: n for k, n in tally.items() if k not in ("vm", "vm-error") and not k.startswith("fallback:")}}


def rt_diff(args, work):
    # Each entry's VM statistics come from rt-diff itself (--b-vm-stats, per
    # entry and run). The shared .build/rt-vm/stats-path file is not used: two
    # concurrent runs (test-rt-vm and test-rt-vm-mutants under certify) wrote
    # and removed the same file, and the second removal failed after rt-diff
    # had passed (CP12 round-2 certify: FLAKY test-rt-vm-mutants).
    corpora = ["tests/runtime2/vm-corpus", "tests/runtime2/semantics", "tests/runtime2/rt-diff-corpus",
               "tests/conformance/cases", "docs/evidence/cp410-competitiveness/probes"]
    # The A side is the legacy oracle. rt-diff passes a minimal environment and
    # an unset NIFT_VM requires the VM (VM-default policy), so select legacy
    # explicitly with a wrapper around the same binary.
    legacy = os.path.join(work, "nift-legacy")
    with open(legacy, "w") as f:
        f.write("#!/bin/sh\nNIFT_VM=0\nexport NIFT_VM\nexec '%s' \"$@\"\n" % args.nift.replace("'", "'\\''"))
    os.chmod(legacy, 0o755)
    # The B side the same way (review of 4ec1aa80, F1): rt-diff's minimal environment drops
    # NIFT_VM_BIN, so tools/rt-vm/nift-vm always ran the checkout's ./nift, whatever --nift named.
    vm = os.path.join(work, "nift-vm")
    with open(vm, "w") as f:
        f.write("#!/bin/sh\nNIFT_VM=${NIFT_VM_WRAPPER_MODE:-1}\nexport NIFT_VM\nexec '%s' \"$@\"\n" % args.nift.replace("'", "'\\''"))
    os.chmod(vm, 0o755)
    cmd = [sys.executable, "tools/rt-diff/rt-diff", "--a", legacy, "--b", vm,
           "--ignore", "tools/rt-diff/ignore.txt", "--policy", "tools/rt-diff/policies/cp11-vm.json",
           "--policy", "tools/rt-diff/policies/cp12-vm.json",
           # d040-vm.json is retired by D-NEXT-refsem #9 (its witnesses are refused before execution
           # now; an unused policy fails rt-diff). The file stays as the historical record.
           "--policy", "tools/rt-diff/policies/d009-const-vm.json",
           "--policy", "tools/rt-diff/policies/cp23-vm.json",
           # B5 (owner 2026-11-08 06:46): the 30 approved shared-reference differences
           # (combined-b3-b5.md section 23.1), exact rules; approved changes, not legacy parity.
           "--policy", "tools/rt-diff/policies/b5-refsem-vm.json",
           # R6 (owner Phase III): registered built-in names are shadowed by
           # lexical user definitions; R11's thread-async correction is pinned too.
           "--policy", "tools/rt-diff/policies/r6-shadowing-vm.json",
           # R3: lexical declarations/parameters/exactly-once argument evaluation.
           "--policy", "tools/rt-diff/policies/r3-declarations-vm.json",
           # B07 option 2 (owner 2026-11-10, combined-b3-b5.md section 60): the sharing oracle
           # classifies the remaining B5 shared-reference differences of generated and corpus
           # scripts (attribution, not correctness; fail closed). The 28 seed-1 exact rules it
           # cannot replace are scoped to --seed 1 (gen_seed) in b5-refsem-vm.json.
           "--sharing-oracle", PARSE_DUMP,
           "--extract-smoke", "tests", "--gen", str(args.rt_diff_gen), "--seed", str(args.seed), "--quiet",
           "--timeout", str(max(60, args.timeout)),
           "--b-vm-stats",
           "--report", os.path.join(work, "rt-diff-report.json")]
    for c in corpora:
        cmd += ["--corpus", c]
    env = dict(os.environ, NIFT_VM_BIN=args.nift)
    p = subprocess.run(cmd, cwd=REPO, env=env)
    tally = collections.Counter()
    seen = {}
    report = json.load(open(os.path.join(work, "rt-diff-report.json")))
    # Outcomes from each entry's own main runs (rt-diff --b-vm-stats); the
    # wrapper's shared stats file only receives the combined-channel runs.
    for r in report["results"]:
        for st in r.get("vm_stats") or []:
            seen[r["id"] + "|" + os.path.relpath(st["path"], os.path.dirname(st["path"]))] = outcome_key(st)
    tally.update(seen.values())
    print(f"rt-diff VM outcomes over {len(seen)} distinct scripts: {dict(tally.most_common())}")
    # The class rules classify with the entry's own statistics; confirm each approval here too.
    bad_class = 0
    evidence = {
        "cp11-recursion-budget-class": lambda v: v.get("beyond_legacy_depth"),
        "cp12-d018-diagnostics": lambda v: v["outcome"] == "vm-error",
        "cp23-thread-host-context": lambda v: v["outcome"] == "vm-error",
    }
    approvals = collections.Counter()
    for r in report["results"]:
        for policy in sorted({d["policy"] for d in r["approved"] if d["policy"] in evidence}):
            approvals[policy] += 1
            # The entry's own VM statistics (rt-diff --b-vm-stats), never
            # matched by file name: 12 corpus scripts are called main.f
            # (review CP12 round 1, R2).
            own = r.get("vm_stats") or []
            if len(own) != 1 or not (own[0]["outcome"] in ("vm", "vm-error") and evidence[policy](own[0])):
                print(f"FAIL rt-diff class approval {policy} for {r['id']} not confirmed by VM statistics")
                bad_class += 1
    # D-040 exact rules (tools/rt-diff/policies/d040-vm.json) approve output
    # text only; confirm each entry against its pinned witness (exact source,
    # exact triples) and its own VM statistics: one VM execution, no legacy.
    d040_ids = {rule["id"] for rule in json.load(open(os.path.join(REPO, "tools/rt-diff/policies/d040-vm.json")))}
    for r in report["results"]:
        if not any(d["policy"] in d040_ids for d in r["approved"]):
            continue
        approvals["d040-exact"] += 1
        own = r.get("vm_stats") or []
        wid = None
        if len(own) == 1 and d040_witnesses.ran_once_on_vm(own[0]):
            text = open(r["path"]).read()
            _same, legacy, vm, st, _req = compare(args.nift, text, os.path.basename(r["path"]), work, args.timeout)
            wid = d040_witnesses.match(text, legacy, vm, st)
        if wid != r["id"]:
            print(f"FAIL rt-diff D-040 approval for {r['id']} not confirmed by its exact witness and VM statistics")
            bad_class += 1
    # CP25-R D-009 #2 (const immutable in loop code, tools/rt-diff/policies/
    # d009-const-vm.json): the approved text must come from one VM execution
    # that raised the error, with no legacy execution.
    d009_ids = {rule["id"] for rule in json.load(open(os.path.join(REPO, "tools/rt-diff/policies/d009-const-vm.json")))}
    for r in report["results"]:
        if not any(d["policy"] in d009_ids for d in r["approved"]):
            continue
        approvals["d009-const"] += 1
        own = r.get("vm_stats") or []
        if len(own) != 1 or own[0].get("outcome") != "vm-error" or own[0].get("legacy_executions", 0) != 0:
            print(f"FAIL rt-diff D-009 #2 approval for {r['id']} not confirmed by VM statistics")
            bad_class += 1
    # B5 approvals (tools/rt-diff/policies/b5-refsem-vm.json): the approved text must come from one
    # VM execution (the program ran on the VM, possibly ending in its error), with no legacy execution.
    b5_ids = {rule["id"] for rule in json.load(open(os.path.join(REPO, "tools/rt-diff/policies/b5-refsem-vm.json")))}
    for r in report["results"]:
        if not any(d["policy"] in b5_ids for d in r["approved"]):
            continue
        approvals["b5-refsem"] += 1
        own = r.get("vm_stats") or []
        if (len(own) != 1 or own[0].get("outcome") not in ("vm", "vm-error")
                or own[0].get("legacy_executions", 0) != 0):
            print(f"FAIL rt-diff B5 approval for {r['id']} not confirmed by VM statistics")
            bad_class += 1
    # B07: each sharing-oracle approval must carry its passed checks (five checks, evidence) and
    # come from one VM execution of P with no legacy execution, like the exact B5 rules.
    for r in report["results"]:
        if not any(d["policy"] == "b5-sharing-oracle" for d in r["approved"]):
            continue
        approvals["b5-sharing-oracle"] += 1
        own = r.get("vm_stats") or []
        oracle = r.get("sharing_oracle") or {}
        if (oracle.get("status") != "approved" or not (oracle.get("evidence") or {}).get("vm_vs_vm_t")
                or len(own) != 1 or own[0].get("outcome") not in ("vm", "vm-error")
                or own[0].get("legacy_executions", 0) != 0):
            print(f"FAIL rt-diff sharing-oracle approval for {r['id']} not confirmed by its checks and VM statistics")
            bad_class += 1
    oracle_summary = report["summary"].get("sharing_oracle", {})
    print(f"rt-diff sharing oracle: {oracle_summary.get('approved', 0)} approved, "
          f"{oracle_summary.get('unclassified', 0)} unclassified (each unclassified row stays a difference); "
          f"{len(report['summary'].get('out_of_scope_policies', []))} seed-scoped policies out of scope")
    print(f"rt-diff class approvals (confirmed by VM statistics): {dict(sorted(approvals.items()))}")
    if bad_class:
        return 1
    if args.outcomes:
        with open(args.outcomes, "w") as f:
            json.dump({"by_script": seen, "tally": dict(tally)}, f, indent=1, sort_keys=True)
    return 0 if p.returncode == 0 else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--gen", type=int, default=300)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=30)
    ap.add_argument("--rt-diff", action="store_true")
    ap.add_argument("--rt-diff-gen", type=int, default=200)
    ap.add_argument("--outcomes", help="write rt-diff per-script VM outcomes (JSON)")
    ap.add_argument("--gen-report", help="write the general generator's coverage shares (JSON)")
    args = ap.parse_args()
    args.nift = os.path.abspath(args.nift)
    work = tempfile.mkdtemp(prefix="nift-vm-parity-")
    try:
        failures = corpus(args, work) + generated(args, work)
        if args.rt_diff:
            failures += rt_diff(args, work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("PASS vm parity" if failures == 0 else f"FAIL vm parity: {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
