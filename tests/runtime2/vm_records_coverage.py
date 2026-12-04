#!/usr/bin/env python3
"""records20k coverage (integration stage 4, coordinator ruling): the two
CP12 refusals lifted with their safety conditions, as differential suites.

  SUPPORTED   shapes now compiled, each run under NIFT_VM=require and compared
              with legacy byte for byte (stdout, stderr, exit status):
              * a loop call to a function legacy cannot prepare (bare
                `return`; `?:`/`??` in a `return` or `while` condition) whose
                arguments are literals or name reads:
                legacy evaluates them twice (M2) but that cannot be observed,
                and the body runs once on its canonical path;
              * `a.push(v)` of a fresh aggregate (call result, object/array
                literal, `?:` of literals) at top level, in loops and in
                functions called from loops; mutation after the push.
  REFUSED     the shapes whose difference is observable stay refused before
              execution with the reason: a pushed aggregate taken from a place
              (aliasing: legacy pushes a location reference) and the other
              genuinely unsupported forms below. The former prepared-decl-type,
              prepared-fn-unprepared and parameter-copy proofs moved to
              vm_r3_declarations.py: ordinary declarations are lexical and
              evaluate their initializer normally now (R3).

  vm_records_coverage.py --nift ./nift
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

SUPPORTED = [
    ('push_call_loop', 'fn(mk(i)) { return {"id": i, "t": [i]} }\na := []\ni := 0\nwhile (i < 3) { a.push(mk(i)); i += 1 }\nprint(a.stringify())\nprint(a[2].t[0] + a[1].id)\n'),
    ('push_call_top', 'fn(mk(i)) { return {"id": i, "t": [i]} }\na := []\na.push(mk(1))\na.push(mk(2))\nprint(a.stringify())\n'),
    ('push_objlit_loop', 'a := []\ni := 0\nwhile (i < 3) { a.push({"k": i, "s": "v" + i, "l": [i, i]}); i += 1 }\nprint(a.stringify())\n'),
    ('push_records_shape', 'fn(make_record(i)) {\n  return {"id": i, "name": "item" + i, "score": (i * 37) % 101, "tags": [i % 3, i % 5]}\n}\nrecords := []\ni := 0\nwhile (i < 4) {\n  records.push(make_record(i))\n  i += 1\n}\nprint(records.stringify())\nprint(records[3].tags[1] + records[2].score)\n'),
    ('push_ternary_lit', 'a := []\ni := 0\nwhile (i < 2) { a.push((i > 0 ? [1] : [2])); i += 1 }\nprint(a.stringify())\n'),
    ('push_then_mutate', 'fn(mk(i)) { return [i] }\na := []\nv := mk(5)\na.push(mk(1))\ni := 0\nwhile (i < 1) { a.push(mk(2)); i += 1 }\na.push(mk(3))\nn := a.length()\nprint(n)\nprint(a.stringify())\n'),
    # No `if` shape here (stage4e review): every `if` condition legacy's
    # prepared parser rejects is either refused (a comparison chain:
    # chain-if-condition below) or not compiled at all (`?:`, `??` and
    # literals in an `if` header are opaque:irregular-legacy-parse); the
    # conditions the VM compiles (`!(p < 2)`, `p % 2 == 1`) are preparable.
    ('up_bare_return', 'fn(f(p)) { if (p > 0) { print("pos")\nreturn }\nprint("zero") }\ni := 0\nwhile (i < 2) { f(i); i += 1 }\n'),
    ('up_coalesce', 'fn(f(p)) { return (p ?? 1) }\ni := 0\nwhile (i < 2) { print(f(i)); i += 1 }\n'),
    ('up_fn_from_loop_fn', 'fn(f(p)) { return (true ? p * 2 : 0) }\nfn(g(q)) { return f(q) + 1 }\ni := 0\nwhile (i < 2) { print(g(i)); i += 1 }\n'),
    ('up_neg_lit', 'fn(f(p)) { return (true ? p : 0) }\ni := 0\nwhile (i < 1) { print(f(-3)); i += 1 }\n'),
    ('up_object_str', 'fn(mk(i)) { return {"id": i, "name": "item" + i} }\ni := 0\ns := ""\nwhile (i < 3) { o := mk(i); s += o.name; i += 1 }\nprint(s)\n'),
    ('up_string_lit', 'fn(f(p)) { return (true ? p : "z") }\ni := 0\nwhile (i < 1) { print(f("ab")); i += 1 }\n'),
    ('up_ternary_lit', 'fn(f(p)) { print("body " + p)\nreturn (true ? p : 0) }\ni := 0\nwhile (i < 2) { x := f(1); print(x); i += 1 }\n'),
    ('up_ternary_local', 'fn(f(p)) { print("body " + p)\nreturn (true ? p : 0) }\ni := 0\nwhile (i < 2) { x := f(i); print(x); i += 1 }\n'),
    ('up_while_cond', 'fn(f(p)) { return (p > 0 ? 1 : 0) }\ni := 0\nwhile (i < 3 && f(i) < 5) { print(i); i += 1 }\n'),
]

# A member or index path as a user-call argument (coordinator ruling, VM
# subset): admitted when inference proves its kinds certainly scalar. Reads
# (the records shape, rooted at a parameter, through another call's
# arguments), evaluation once and in order, the binding type of a copy, then
# failures in legacy's location wording (the whole argument text at its
# start) at top level, in loops and in a function; the existing wording
# elsewhere (`print(o.zz)`, a declaration in a loop) is unchanged. Run under
# NIFT_VM=require, identical to legacy byte for byte.
PATH_ARGUMENTS = [
    ('pa_records_shape', 'fn(make_record(i)) {\n  return {"id": i, "name": "item" + i, "score": (i * 37) % 101}\n'
     '}\nfn(pad(s, width)) {\n  out := s\n  while (out.length() < width) {\n    out += "."\n  }\n  return out\n}\n'
     'records := []\ni := 0\nwhile (i < 4) {\n  records.push(make_record(i))\n  i += 1\n}\nreport := ""\nk := 0\n'
     'while (k < 4) {\n  report += pad(records[k].name, 7) + ";"\n  k += 1\n}\nprint(report)\n'
     'print(pad(records[0].name, 2))\n'),
    ('pa_param_root_loop', 'fn(f(s)) {\n  return s + "!"\n}\nfn(g(o)) {\n  return f(o.k)\n}\nr := {"k": "a"}\n'
     'i := 0\nwhile (i < 2) {\n  print(g(r))\n  i += 1\n}\n'),
    ('pa_nested', 'fn(f(s)) {\n  return s + "!"\n}\nfn(g(t)) {\n  return "<" + t + ">"\n}\no := {"k": "a"}\n'
     'i := 0\nwhile (i < 2) {\n  print(f(g(o.k)))\n  i += 1\n}\nprint(f(g(o.k)))\n'),
    ('pa_once_order', 'fn(g()) {\n  print("g")\n  return 1\n}\nfn(h()) {\n  print("h")\n  return 2\n}\n'
     'fn(f(s, t)) {\n  return s + t\n}\na := [5, 7]\nprint(f(a[g()], h()))\nprint(f(h(), a[g()]))\ni := 0\n'
     'while (i < 1) {\n  print(f(a[g()], a[0]))\n  i += 1\n}\n'),
    ('pa_type_register', 'fn(f(s)) {\n  out := s\n  print(out)\n  out = "x"\n  print(out)\n  return 0\n}\n'
     'o := {"k": "a", "n": 1}\nf(o.k)\nf(o.n)\n'),
    ('pa_double_member', 'fn(f(s)) {\n  return s * 2\n}\no := {"x": 1.25}\na := [0.5, 2.5]\nprint(f(o.x))\ni := 0\n'
     'while (i < 2) {\n  print(f(a[i]))\n  i += 1\n}\n'),
    ('pe_missing_top', 'fn(f(s)) {\n  return s\n}\na := [{"k": 1}, {"j": 2}]\nj := 1\nprint(f(a[0].k))\n'
     'print(f(a[j].k))\n'),
    ('pe_missing_loop', 'fn(f(s)) {\n  return s\n}\na := [{"k": 1}, {"j": 2}]\ni := 0\nwhile (i < 2) {\n'
     '  print(f(a[i].k))\n  i += 1\n}\n'),
    ('pe_missing_mid_loop', 'fn(f(s)) {\n  return s\n}\na := [{"k": {"b": 1}}, {"j": 2}]\ni := 0\nwhile (i < 2) {\n'
     '  print(f(a[i].k.b))\n  i += 1\n}\n'),
    ('pe_missing_fn', 'fn(f(s)) {\n  return s\n}\nfn(mk(i)) {\n  if (i == 0) {\n    return {"k": 1}\n  }\n'
     '  return {"j": 2}\n}\nfn(g(r)) {\n  v := f(r.k)\n  return v\n}\ni := 0\nwhile (i < 2) {\n  print(g(mk(i)))\n'
     '  i += 1\n}\n'),
    ('pe_oob_mid_loop', 'fn(f(s)) {\n  return s\n}\na := [{"y": 1}]\ni := 0\nwhile (i < 3) {\n'
     '  print(f(a[i * 5].y))\n  i += 1\n}\n'),
    ('pe_oob_top', 'fn(f(s)) {\n  return s\n}\na := [{"y": 1}]\nj := 5\nprint(f(a[j].y))\n'),
    ('pe_missing_key', 'fn(f(s)) {\n  return s\n}\no := {"k": 1}\nk := "zz"\nprint(f(o[k]))\n'),
    ('pe_spaces_ok', 'fn(f(s)) {\n  return s\n}\na := [{"k": 1}, {"j": 2}]\nj := 1\nprint(f( a[j].k ))\n'),
    ('pe_second_arg', 'fn(f(s, t)) {\n  return t\n}\na := [{"k": 1}, {"j": 2}]\nj := 1\nprint(f(1, a[j].k))\n'),
    ('pe_unchanged_print', 'o := {"k": "a"}\nprint(o.zz)\n'),
    ('pe_unchanged_decl_loop', 'a := [{"k": 1}, {"j": 2}]\ni := 0\nwhile (i < 2) {\n  v := a[i].k\n  print(v)\n'
     '  i += 1\n}\n'),
]

# The same failure where legacy reports a `return` statement: the approved
# D-018c difference (legacy's `return: ` prefix and the statement's position);
# stdout, exit status and the message must otherwise be identical.
PATH_ARGUMENTS_D018C = [
    ('pe_missing_fn_return', 'fn(f(s)) {\n  return s\n}\nfn(mk(i)) {\n  if (i == 0) {\n    return {"k": 1}\n  }\n'
     '  return {"j": 2}\n}\nfn(g(r)) {\n  return f(r.k)\n}\nprint(g(mk(0)))\nprint(g(mk(1)))\n'),
]

REFUSED = [
    # Integration review (stage4d): `p < 2 == true` is a comparison chain (CP12 F2: legacy splits
    # chains differently), refused. (B5 fix-up 2: the pushed-member and declaration-from-element
    # programs listed here as `aliasing` are admitted since B5 and legacy-equal: SUPPORTED below.)
    ("chain-if-condition", 'fn(f(p)) { if (p < 2 == true) { print("lt") }\nreturn p }\ni := 0\nwhile (i < 3) { print(f(i)); i += 1 }\n', "comparison-chain"),
    # Path arguments that stay refused (coordinator ruling): an aggregate is
    # shared with the caller in legacy (the callee pushes, a returned copy is
    # pushed, a local copy is pushed; a written scalar parameter is refused as
    # before, alias-argument); a kind that is not certainly scalar: varying
    # across iterations, the root reassigned, mixed pushes, a member present
    # only in one branch, Unknown (every source of Unknown is itself refused,
    # here bytes); an atomic handle stored in a member; a path wrapped in
    # parentheses or inside an expression (legacy's text differs); member on
    # a non-object and index on a string (the path's kinds are empty). A unit
    # with import or export is refused as a whole, which the admission relies
    # on (no write outside the unit changes a kind).
    ('path-push-callee', 'fn(f(s)) {\n  s.push(9)\n  return 0\n}\no := {"k": [1]}\nf(o.k)\n'
     'print(o.k.stringify())\n', 'alias-argument'),
    ('path-return-push', 'fn(f(s)) {\n  return s\n}\no := {"k": [1]}\nr := f(o.k)\nr.push(2)\n'
     'print(o.k.stringify())\n', 'path-in-call-argument'),
    ('path-copy-push', 'fn(f(s)) {\n  t := s\n  t.push(2)\n  return 0\n}\no := {"k": [1]}\nf(o.k)\n'
     'print(o.k.stringify())\n', 'path-in-call-argument'),
    ('path-unknown-kind', 'fn(f(s)) {\n  return 0\n}\no := {"k": "A".encode("utf-8")}\nf(o.k)\n', 'builtin-bytes:encode'),
    ('path-mixed-iter', 'fn(f(s)) {\n  return 0\n}\na := [1, [2]]\ni := 0\nwhile (i < 2) {\n  f(a[i])\n  i += 1\n}\n',
     'path-in-call-argument'),
    ('path-root-reassigned', 'fn(f(s)) {\n  return 0\n}\no := {"k": 1}\nf(o.k)\no = {"k": [1]}\nf(o.k)\n',
     'path-in-call-argument'),
    ('path-mixed-push', 'fn(f(s)) {\n  return 0\n}\na := []\na.push(1)\na.push([2])\ni := 0\nwhile (i < 2) {\n'
     '  f(a[i])\n  i += 1\n}\n', 'path-in-call-argument'),
    ('path-member-branch', 'fn(f(s)) {\n  return 0\n}\no := {"j": 1}\ni := 0\nwhile (i < 2) {\n  if (i > 0) {\n'
     '    o = {"k": [1]}\n  }\n  f(o.k)\n  i += 1\n}\n', 'path-in-call-argument'),
    # CP23 admits atomic<int> (CP22: callable:atomic<int>); the first refusal is
    # now the mutating place argument (test corrected in CP25-R, 2026-10-30).
    ('path-handle', 'fn(f(s)) {\n  s += 1\n  return 0\n}\nc := atomic<int>(5)\no := {"h": c}\nf(o.h)\nprint(c)\n',
     'alias-argument'),
    # CP12b modules: the unit compiles linked, here refused for its missing module
    # (a path rooted at an imported binding: vm_modules.py path-arg-imported).
    ('path-import', 'fn(f(s)) {\n  return s\n}\nimport("nope.f")\no := {"k": 1}\nprint(f(o.k))\n', 'import-error:missing'),
    ('path-export', 'fn(f(s)) {\n  return s\n}\no := {"k": 1}\nprint(f(o.k))\nexport(o)\n', 'statement:Export'),
    ('path-member-on-int', 'fn(f(s)) {\n  return s\n}\no := {"a": 1}\nprint(f(o.a.b))\n', 'path-in-call-argument'),
    ('path-index-on-string', 'fn(f(s)) {\n  return s\n}\ns := "abc"\nprint(f(s[1]))\n', 'path-in-call-argument'),
    ('path-paren', 'fn(f(s)) {\n  return s\n}\na := [{"k": 1}, {"j": 2}]\nj := 1\nprint(f((a[j].k)))\n',
     'path-in-call-argument'),
    ('path-expression', 'fn(f(s)) {\n  return s\n}\na := [{"k": 1}, {"j": 2}]\nj := 1\nprint(f(a[j].k + 1))\n',
     'path-in-call-argument'),
    ('path-write-scalar', 'fn(f(s)) {\n  s = 9\n  return s\n}\no := {"k": 1}\nprint(f(o.k))\nprint(o.k)\n',
     'alias-argument'),
]


# B5 fix-up 2 (docs/runtime-2/checkpoints/b5-refsem.md 12.3): formerly REFUSED with `aliasing` (the
# Phase A reference guard, deleted by B5; owner 2026-11-02: shared references, no replacement static
# guard). Each was run on legacy, 17f7964c and B5: refused at 17f7964c, legacy-equal on B5, so they are
# ordinary supported shapes now (originals: docs/runtime-2/evidence/b5/rt-vm-originals.json).
SUPPORTED += [
    ("push-member-after-call", 'fn(mk(i)) { return {"id": i, "t": [i]} }\na := []\na.push(mk(1))\nb := mk(2)\na.push(b.t)\nprint(a.stringify())\n'),
    ("decl-from-pushed-element", 'fn(mk(i)) { return [i] }\na := []\nv := mk(5)\na.push(mk(1))\ni := 0\nwhile (i < 1) { a.push(mk(2)); i += 1 }\nx := a[0]\nprint(a.stringify())\n'),
    ("push-binding", 'o := {"k": 1}\na := []\na.push(o)\nprint(a.stringify())\n'),
    ("push-member", 'o := {"k": [1]}\na := []\na.push(o.k)\nprint(a.stringify())\n'),
    ("push-index-loop", 'a := [[1]]\nb := []\ni := 0\nwhile (i < 1) { b.push(a[0]); i += 1 }\nprint(b.stringify())\n'),
]
# B5 fix-up 2: approved differences from legacy, each pinned with its rule. Formerly REFUSED
# `reference-guard:argument` (Phase A). push_arrlit_fnloop: add() pushes into its parameter, which is
# the caller's array (owner 2026-11-01: assignment, arguments and returns share identity;
# compatibility.md "Arrays and objects are shared references": `fn(f(x)){x.push(4)}; f(a)`); legacy
# copies the argument and prints `[]`.
B5_APPROVED = [
    ('push_arrlit_fnloop', 'fn(add(a, i)) { a.push([i, i + 1]) \nreturn a.length() }\na := []\ni := 0\nwhile (i < 2) { add(a, i); i += 1 }\nprint(a.stringify())\n',
     b"[[0,1],[1,2]]\n", "shared-reference arguments (owner 2026-11-01)"),
]


# Refused programs whose legacy result is pinned (the fallback must keep it).
LEGACY_RESULT = {"path-handle": (b"6\n", b"", 0)}


def run(nift, d, mode, timeout):
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C", "LC_ALL": "C", "TZ": "UTC", "HOME": d,
           "TMPDIR": d, **{k: os.environ[k] for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS") if k in os.environ}}
    stats = os.path.join(d, ".stats")
    if os.path.exists(stats):
        os.unlink(stats)
    if mode:
        env.update({"NIFT_VM": mode, "NIFT_VM_STATS": stats})
    else:
        env["NIFT_VM"] = "0"  # explicit legacy engine (VM-default policy)
    p = subprocess.run([nift, "p.f"], cwd=d, env=env, capture_output=True, stdin=subprocess.DEVNULL, timeout=timeout)
    st = None
    if mode and os.path.exists(stats):
        lines = open(stats).read().splitlines()
        st = json.loads(lines[-1]) if lines else None
    return (p.stdout, p.stderr, p.returncode), st


def d018c_equal(legacy, vm):
    """D-018c: one diagnostic each; equal once legacy's `return: ` prefix and
    both positions are removed (the VM reports the failing expression)."""
    def strip(err):
        lines = err.decode("utf-8", "replace").splitlines()
        return [re.sub(r"^error: .*?:\d+:\d+: (return: )?", "error: ", line) for line in lines]
    return (legacy[0] == vm[0] and legacy[2] == vm[2] != 0 and len(strip(legacy[1])) == 1
            and strip(legacy[1]) == strip(vm[1]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--timeout", type=float, default=60)
    a = ap.parse_args()
    nift = os.path.abspath(a.nift)
    failures = []
    work = tempfile.mkdtemp(prefix="nift-vm-records-")
    try:
        supported = [(n, s, None) for n, s in SUPPORTED + PATH_ARGUMENTS]
        d018c = [(n, s, "d018c") for n, s in PATH_ARGUMENTS_D018C]
        for kind, cases in (("supported", supported + d018c), ("refused", REFUSED)):
            for name, source, reason in cases:
                d = tempfile.mkdtemp(dir=work)
                with open(os.path.join(d, "p.f"), "w") as f:
                    f.write(source)
                legacy, _ = run(nift, d, None, a.timeout)
                if kind == "supported":
                    vm, st = run(nift, d, "require", a.timeout)
                    if not st or st["outcome"] not in ("vm", "vm-error"):
                        failures.append(f"{name}: not on the VM ({st and (st['outcome'], st['reason'])})")
                    elif reason == "d018c" and not d018c_equal(legacy, vm):
                        failures.append(f"{name}: differs beyond D-018c\n  legacy {legacy}\n  vm     {vm}")
                    elif reason != "d018c" and vm != legacy:
                        failures.append(f"{name}: output differs\n  legacy {legacy}\n  vm     {vm}")
                else:
                    _, cst = run(nift, d, "classify", a.timeout)
                    # A program error (D-NEXT-packages, e.g. import-error:*) is classified as such.
                    want = "program-error" if reason.startswith(("import-error:", "module-error:")) else "fallback"
                    if not cst or cst["outcome"] != want or cst["reason"] != reason:
                        failures.append(f"{name}: expected refused ({reason}), got {cst and (cst['outcome'], cst['reason'])}")
                    else:
                        vm, st = run(nift, d, "1", a.timeout)
                        if vm != legacy or not st or st.get("vm_executions", 0) != 0:
                            failures.append(f"{name}: not refused before execution or output differs")
                        elif name in LEGACY_RESULT and legacy != LEGACY_RESULT[name]:
                            failures.append(f"{name}: legacy result {legacy} != {LEGACY_RESULT[name]}")
                shutil.rmtree(d, ignore_errors=True)
        for name, source, stdout, rule in B5_APPROVED:
            d = tempfile.mkdtemp(dir=work)
            with open(os.path.join(d, "p.f"), "w") as f:
                f.write(source)
            legacy, _ = run(nift, d, None, a.timeout)
            for mode in ("require", "1"):
                vm, st = run(nift, d, mode, a.timeout)
                if not st or st["outcome"] != "vm" or vm != (stdout, b"", 0):
                    failures.append(f"{name}: NIFT_VM={mode} is not the pinned B5 result ({rule}): {vm} {st and st['outcome']}")
            if legacy == (stdout, b"", 0):
                failures.append(f"{name}: pinned as a B5 difference ({rule}) but legacy now agrees: stale pin")
            shutil.rmtree(d, ignore_errors=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    for f in failures:
        print("FAIL " + f)
    print(("PASS" if not failures else "FAIL") + f" vm records coverage: {len(SUPPORTED)} supported shapes and "
          f"{len(PATH_ARGUMENTS) + len(PATH_ARGUMENTS_D018C)} path-argument programs on the VM (identical to "
          f"legacy, D-018c for {len(PATH_ARGUMENTS_D018C)}), {len(REFUSED)} refused; {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
