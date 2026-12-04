#!/usr/bin/env python3
"""R3: general lexical declarations inside functions and loops.

Every case runs on the VM only (NIFT_VM=require) unless it is marked
`parity`, in which case legacy must produce the same stdout/stderr/exit. The
intentional R3 differences (legacy's prepared evaluator either captures the
caller's scope, value-types a declaration, or evaluates call arguments twice)
are marked `forward`: stdout/exit are pinned here, the VM must not execute
legacy at all, and no fallback is allowed.

The cases cover ordinary loop declarations, computed initializers, parameter
and local references, nested scopes, loop-local aggregates and callables,
numeric spellings, valid/invalid re-assignment, exactly-once evaluation,
string arguments, modules and sessions.

  vm_r3_declarations.py --nift ./nift
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def env_for(d):
    return {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C", "LC_ALL": "C", "TZ": "UTC",
            "HOME": d, "TMPDIR": d, **{k: os.environ[k] for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS")
                                      if k in os.environ}}


def run_file(nift, d, mode, name="p.f", timeout=60):
    env = env_for(d)
    stats = os.path.join(d, ".stats")
    if os.path.exists(stats):
        os.unlink(stats)
    env.update({"NIFT_VM": mode, "NIFT_VM_STATS": stats})
    p = subprocess.run([nift, name], cwd=d, env=env, capture_output=True, stdin=subprocess.DEVNULL, timeout=timeout)
    st = None
    if os.path.exists(stats):
        lines = open(stats).read().splitlines()
        st = json.loads(lines[-1]) if lines else None
    return (p.stdout, p.stderr, p.returncode), st


def run_session(nift, d, source, timeout=60):
    env = env_for(d)
    stats = os.path.join(d, ".stats")
    if os.path.exists(stats):
        os.unlink(stats)
    env.update({"NIFT_VM": "require", "NIFT_VM_STATS": stats})
    p = subprocess.run([nift, "-i"], cwd=d, env=env, input=source, text=True, capture_output=True,
                       timeout=timeout)
    rows = []
    if os.path.exists(stats):
        rows = [json.loads(x) for x in open(stats).read().splitlines() if x.strip()]
    return (p.stdout.encode(), p.stderr.encode(), p.returncode), rows


# (name, source, kind, expected stdout, expected exit, stderr substring)
CASES = [
    ("ordinary-loop", "i := 0\nwhile (i < 3) {\n  i += 1\n  x := i * 2\n  y := x + i\n  print(y)\n}\n",
     "parity", b"3\n6\n9\n", 0, b""),
    ("computed-param-fnloop",
     "fn(f(a)) {\n  x := a * 2\n  y := x + 1\n  return y\n}\ni := 0\nwhile (i < 3) {\n  print(f(i))\n  i += 1\n}\n",
     "parity", b"1\n3\n5\n", 0, b""),
    ("nested-scopes",
     "x := 10\ni := 0\nwhile (i < 2) {\n  i += 1\n  x := i * 2\n  if (true) {\n    x := x + 1\n    print(x)\n  }\n"
     "  print(x)\n}\nprint(x)\n",
     "parity", b"3\n2\n5\n4\n10\n", 0, b""),
    ("loop-aggregate-identity",
     "i := 0\nwhile (i < 2) {\n  i += 1\n  a := [i]\n  b := a\n  b.push(9)\n  print(a.length())\n}\n",
     "parity", b"2\n2\n", 0, b""),
    ("callable-local",
     "fn(mk(k)) {\n  f := (x) => x + k\n  return f(3)\n}\ni := 0\nwhile (i < 3) {\n  print(mk(i))\n  i += 1\n}\n",
     "parity", b"3\n4\n5\n", 0, b""),
    ("valid-reassignment",
     "i := 0\nwhile (i < 1) {\n  i += 1\n  a := 1 + 1\n  a = 4\n  print(a)\n}\n",
     "parity", b"4\n", 0, b""),
    ("invalid-reassignment",
     "i := 0\nwhile (i < 1) {\n  i += 1\n  a := 1 + 1\n  a = 2.5\n  print(a)\n}\n",
     "forward", b"", 1, b"binding"),
    ("loop-assignment-uses-declared-type",
     "i := 0\nwhile (i < 1) {\n  i += 1\n  a := 2.0\n  b := a\n  c := 1 + 1\n  c = b\n  print(c)\n}\n",
     "forward", b"", 1, b"cannot change binding type: c"),
    ("top-assignment-uses-declared-type",
     "a := 2.0\nb := a\nc := 1 + 1\nc = b\nprint(c)\n",
     "forward", b"", 1, b"cannot assign double to int binding 'c'"),
    ("parameter-lexical-double",
     "fn(f(x)) { x = 1.5\nprint(x) }\ni := 0\nwhile (i < 1) { f(2.0); i += 1 }\n",
     "forward", b"1.5\n", 0, b""),
    ("parameter-lexical-int-error",
     "fn(f(x)) { x = 1.5\nprint(x) }\ni := 0\nwhile (i < 1) { f(2); i += 1 }\n",
     "forward", b"", 1, b"cannot assign double to int binding 'x'"),
    ("parameter-lexical-string-error",
     'fn(f(x)) { x = 1.5\nprint(x) }\ni := 0\nwhile (i < 1) { f("s"); i += 1 }\n',
     "forward", b"", 1, b"cannot assign double to string binding 'x'"),
    ("numeric-spelling-lexical",
     "i := 0\nwhile (i < 1) {\n  i += 1\n  a := 2.0\n  b := a\n  b = 2.5\n  print(b)\n}\n",
     "forward", b"2.5\n", 0, b""),
    ("caller-scope-shadow",
     'a := "s"\ni := 0\nwhile (i < 1) {\n  i += 1\n  a := 2.5\n  b := a\n  b = 1.5\n  print(b)\n}\n',
     "forward", b"1.5\n", 0, b""),
    ("param-copy-fractional",
     "fn(f(s)) {\n  out := s\n  print(out)\n  out = 1.5\n  print(out)\n  return 0\n}\n"
     "i := 0\nwhile (i < 1) { f(2.5); i += 1 }\n",
     "parity", b"2.5\n1.5\n", 0, b""),
    ("exactly-once-argument",
     'fn(g(x)) { print("g " + x)\nreturn x }\nfn(f(p)) { return (true ? p : 0) }\n'
     "i := 0\nwhile (i < 1) { print(f(g(1))); i += 1 }\n",
     "forward", b"g 1\n1\n", 0, b""),
    ("exactly-once-bare-return",
     'fn(g(x)) { print("g")\nreturn x }\nfn(f(p)) { if (p > 0) { return }\nreturn 1 }\n'
     "i := 0\nwhile (i < 1) { i += 1\nprint(f(g(1))) }\n",
     "forward", b"g\nnull\n", 0, b""),
    ("string-argument-value",
     'fn(f(s)) {\n  s = s + "!"\n  return s\n}\nprint(f("q"))\n',
     "parity", b"q!\n", 0, b""),
    ("string-argument-quirk-gone",
     'fn(f(s)) {\n  s = "x"\n  return s\n}\nq := null\nprint(f("q"))\n',
     "forward", b"x\n", 0, b""),
    ("module-lexical-declaration", None, "parity", b"5\n5\n", 0, b""),
    ("session-loop-declaration", None, "session", b"4\n7\n", 0, b""),
]

MODULE = {
    "m.f": 'fn(count(n)) {\n  total := n\n  i := 0\n  while (i < 2) {\n    i += 1\n    total := total + i\n  }\n'
           '  return total\n}\nexport(count)\n',
    "main.f": 'import("m.f")\ni := 0\nwhile (i < 2) { print(count(5)); i += 1 }\n',
}
SESSION = ("i := 0\nwhile (i < 2) {\n  i += 1\n  x := i * 3\n  y := x + 1\n  print(y)\n}\nexit\n")


def check(nift, work, name, source, kind, stdout, exit_code, needle):
    d = tempfile.mkdtemp(dir=work)
    try:
        if kind == "session":
            vm, rows = run_session(nift, d, SESSION)
            if not rows or any(r.get("outcome") not in ("compiled", "vm", "vm-error") for r in rows):
                return f"{name}: a session statement did not run on the VM ({rows})"
            if any(r.get("legacy_executions", 0) not in (0, None) for r in rows):
                return f"{name}: the session executed legacy code"
        elif name == "module-lexical-declaration":
            for filename, text in MODULE.items():
                with open(os.path.join(d, filename), "w") as f:
                    f.write(text)
            vm, st = run_file(nift, d, "require", "main.f")
            if not st or st["outcome"] not in ("vm", "vm-error"):
                return f"{name}: not on the VM ({st and (st['outcome'], st.get('reason'))})"
            if st.get("legacy_executions", 0) != 0:
                return f"{name}: the VM executed legacy code"
        else:
            with open(os.path.join(d, "p.f"), "w") as f:
                f.write(source)
            vm, st = run_file(nift, d, "require")
            if not st or st["outcome"] not in ("vm", "vm-error"):
                return f"{name}: not on the VM ({st and (st['outcome'], st.get('reason'))})"
            if st.get("legacy_executions", 0) != 0:
                return f"{name}: the VM executed legacy code"
            if kind == "parity":
                legacy, _ = run_file(nift, d, "0")
                if vm != legacy:
                    return f"{name}: differs from legacy\n  legacy {legacy}\n  vm     {vm}"
        if vm[0] != stdout or vm[2] != exit_code or needle not in vm[1]:
            return f"{name}: got {vm}, want stdout={stdout!r} exit={exit_code} stderr~{needle!r}"
        return None
    finally:
        shutil.rmtree(d, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    a = ap.parse_args()
    nift = os.path.abspath(a.nift)
    work = tempfile.mkdtemp(prefix="nift-r3-declarations-")
    failures = []
    try:
        for name, source, kind, stdout, exit_code, needle in CASES:
            failure = check(nift, work, name, source, kind, stdout, exit_code, needle)
            if failure:
                failures.append(failure)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    for f in failures:
        print("FAIL " + f)
    print(("PASS" if not failures else "FAIL") + f" R3 declarations: {len(CASES)} cases; {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
