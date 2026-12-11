#!/usr/bin/env python3
"""Wrong-arity user calls must be diagnosed, never crash the VM.

  vm_arity_safety.py --nift ./nift

The compiler's textual-type analysis runs before arity admission. It used to
index a callee's parameter list with every operand of a call, so a wrong-arity
call inside a function body walked past an empty `observable_` vector: the
production build faulted (SIGSEGV) and the sanitizer build reported a null
`_Bit_type` load in UnitCompiler's constructor.

Every case below is invalid or exercises a nearby callable shape: the
original struct-returning repro, top/if/loop/function/lambda/try contexts,
nested calls, return values, struct constructors and methods, callable values
and imported functions. A case either raises the legacy arity error (and must
match legacy byte-for-byte) or is refused cleanly before execution. Signals,
timeouts, sanitizer reports and silently successful invalid programs fail.
"""
import argparse
import json
import os
import subprocess
import tempfile

VARIADIC_MODULE = (
    'struct(Combiner) {\n'
    '  base := 0\n'
    '  fn(combine(a, ...rest)) {\n'
    '    total := a\n'
    '    for(x : rest) { total += x }\n'
    '    return total\n'
    '  }\n'
    '  fn(use()) { return this.combine(10, 20, 30) }\n'
    '  fn(fixed(a, b)) { return a + b }\n'
    '}\n'
    'export(Combiner)\n'
)

CASES = [
    # name, files, expected: "runtime" (legacy-identical error), "refusal"
    # (clean VM refusal before execution), or "ok" (legacy-identical success).
    ("repro-struct-return-in-function", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'fn(w()) { print(f(c)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("struct-return-top", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'print(f(c))\n'}, "runtime"),
    ("if-in-function", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'fn(w()) { if(true) { print(f(c)) } return 0 }\n'
                  'print(w())\n'}, "runtime"),
    ("if-at-top", {
        "main.f": 'fn(f()) { return 1 }\n'
                  'if(true) { print(f(1)) }\n'}, "runtime"),
    ("loop-at-top", {
        "main.f": 'fn(f()) { return 1 }\n'
                  'i := 0\n'
                  'while(i < 1) { print(f(1)); i += 1 }\n'}, "refusal"),
    ("loop-in-function", {
        "main.f": 'fn(f()) { return 1 }\n'
                  'fn(w()) { i := 0; while(i < 1) { print(f(1)); i += 1 } return 0 }\n'
                  'print(w())\n'}, "refusal"),
    ("lambda-body", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'g := () => f(c)\n'
                  'print(g())\n'}, "runtime"),
    ("lambda-in-return", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'fn(w()) { g := () => f(c); return g() }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("try-unwind-in-function", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'fn(w()) { try { print(f(c)) } catch(e) { print("caught " + e.message) } return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("argument-error-before-arity", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'fn(f()) { return S() }\n'
                  'fn(bad()) { throw error("argument failed") }\n'
                  'fn(w()) { print(f(bad())); return 0 }\n'
                  'print(w())\n'}, "runtime"),
    ("nested-as-statement", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'fn(h(x)) { return x }\n'
                  'fn(w()) { h(f(c)); return 0 }\n'
                  'print(w())\n'}, "runtime"),
    ("nested-in-return", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'fn(h(x)) { return x }\n'
                  'fn(w()) { return h(f(c)) }\n'
                  'print(w())\n'}, "refusal"),
    ("return-expression", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'fn(w()) { return f(c) }\n'
                  'print(w())\n'}, "refusal"),
    ("callable-value-arity", {
        "main.f": 'c := 1\n'
                  'f := (x) => x\n'
                  'fn(w()) { print(f()); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("callable-value-struct-return", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'f := (x) => S()\n'
                  'fn(w()) { print(f()); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("struct-constructor-arity", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'fn(w()) { print(S(1, 2)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("struct-method-arity", {
        "main.f": 'struct(S) {\n'
                  '  a := 1\n'
                  '  fn(m()) { return a }\n'
                  '}\n'
                  'fn(w()) { s := S(); print(s.m(1)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "refusal"),
    ("this-method-arity", {
        "main.f": 'struct(S) {\n'
                  '  a := 1\n'
                  '  fn(m()) { return a }\n'
                  '  fn(w()) { return this.m(1) }\n'
                  '}\n'
                  's := S()\n'
                  'print("before")\n'
                  'print(s.w())\n'}, "refusal"),
    ("struct-return-receiver", {
        "main.f": 'struct(S) { a := 1 }\n'
                  'c := S()\n'
                  'fn(f()) { return S() }\n'
                  'print(f(c).a)\n'}, "refusal"),
    ("imported-struct-return-in-function", {
        "m.nft": 'struct(S) { a := 1 }\n'
                 'fn(f()) { return S() }\n'
                 'export(f)\n',
        "main.f": 'import("m.nft")\n'
                  'c := 1\n'
                  'fn(w()) { print(f(c)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("imported-scalar-return-in-function", {
        "m.nft": 'fn(f()) { return 7 }\n'
                 'export(f)\n',
        "main.f": 'import("m.nft")\n'
                  'c := 1\n'
                  'fn(w()) { print(f(c)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("imported-variadic-method-valid", {
        "api.nft": VARIADIC_MODULE,
        "main.f": 'import("api.nft")\n'
                  'a := Combiner()\n'
                  'print(a.combine(10, 20, 30))\n'
                  'print(a.combine(1, 2, 3, 4))\n'
                  'print(a.use())\n'
                  'print(a.fixed(1, 2))\n'}, "ok"),
    ("imported-variadic-method-too-few", {
        "api.nft": VARIADIC_MODULE,
        "main.f": 'import("api.nft")\n'
                  'a := Combiner()\n'
                  'print(a.combine())\n'}, "refusal"),
    ("imported-fixed-method-too-many", {
        "api.nft": VARIADIC_MODULE,
        "main.f": 'import("api.nft")\n'
                  'a := Combiner()\n'
                  'print(a.fixed(1, 2, 3))\n'}, "refusal"),
    ("imported-fixed-method-too-few", {
        "api.nft": VARIADIC_MODULE,
        "main.f": 'import("api.nft")\n'
                  'a := Combiner()\n'
                  'print(a.fixed(1))\n'}, "refusal"),
    ("too-few-args-in-function", {
        "main.f": 'fn(two(a, b)) { return a + b }\n'
                  'fn(w()) { print(two(1)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("too-many-args-in-function", {
        "main.f": 'fn(one(a)) { return a }\n'
                  'fn(w()) { print(one(1, 2)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("zero-param-callee-in-function", {
        "main.f": 'fn(zero()) { return 0 }\n'
                  'fn(w()) { print(zero(1)); return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "runtime"),
    ("too-few-args-in-loop", {
        "main.f": 'fn(two(a, b)) { return a + b }\n'
                  'fn(w()) { i := 0; while(i < 1) { print(two(1)); i += 1 } return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "refusal"),
    ("too-many-args-in-loop", {
        "main.f": 'fn(one(a)) { return a }\n'
                  'fn(w()) { i := 0; while(i < 1) { print(one(1, 2)); i += 1 } return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "refusal"),
    ("zero-param-callee-in-loop", {
        "main.f": 'fn(zero()) { return 0 }\n'
                  'fn(w()) { i := 0; while(i < 1) { print(zero(1)); i += 1 } return 0 }\n'
                  'print("before")\n'
                  'print(w())\n'}, "refusal"),
    ("too-few-args-in-lambda", {
        "main.f": 'fn(two(a, b)) { return a + b }\n'
                  'g := () => two(1)\n'
                  'print("before")\n'
                  'print(g())\n'}, "runtime"),
    ("too-many-args-in-lambda", {
        "main.f": 'fn(one(a)) { return a }\n'
                  'g := () => one(1, 2)\n'
                  'print("before")\n'
                  'print(g())\n'}, "runtime"),
    ("zero-param-callee-in-lambda", {
        "main.f": 'fn(zero()) { return 0 }\n'
                  'g := () => zero(1)\n'
                  'print("before")\n'
                  'print(g())\n'}, "runtime"),
]


def run(nift, work, mode):
    stats = os.path.join(work, ".stats.jsonl")
    if os.path.exists(stats):
        os.remove(stats)
    env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    env.update({"NIFT_VM": mode, "HOME": work, "LANG": "C", "LC_ALL": "C", "TZ": "UTC"})
    if mode != "0":
        env["NIFT_VM_STATS"] = stats
    proc = subprocess.run([nift, "main.f"], cwd=work, env=env, capture_output=True,
                          stdin=subprocess.DEVNULL, timeout=60)
    record = None
    if mode != "0" and os.path.exists(stats):
        lines = open(stats).read().splitlines()
        if lines:
            record = json.loads(lines[-1])
    return proc.returncode, proc.stdout, proc.stderr, record


def crashed(result):
    rc, out, err, _ = result
    text = (out + err).decode("utf-8", "replace")
    markers = ("AddressSanitizer", "UndefinedBehaviorSanitizer", "LeakSanitizer",
               "runtime error:", "SIGSEGV", "Segmentation fault")
    return rc < 0 or rc >= 128 or any(marker in text for marker in markers)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", default="./nift")
    args = parser.parse_args()
    nift = os.path.abspath(args.nift)
    failures = []
    execs = 0
    with tempfile.TemporaryDirectory(prefix="nift-vm-arity-safety-") as root:
        for name, files, expected in CASES:
            work = os.path.join(root, name)
            os.makedirs(work)
            for filename, text in files.items():
                with open(os.path.join(work, filename), "w") as handle:
                    handle.write(text)
            legacy = run(nift, work, "0")
            vm = run(nift, work, "require")
            auto = run(nift, work, "1")
            execs += 3
            for label, result in (("legacy", legacy), ("require", vm), ("auto", auto)):
                if crashed(result):
                    failures.append(f"{name}/{label}: crashed or sanitizer report: rc={result[0]!r} "
                                    f"err={result[2][:500]!r}")
            if failures and failures[-1].startswith(name + "/"):
                continue
            outcome = (vm[3] or {}).get("outcome")
            if expected == "refusal":
                if outcome != "require-error" or vm[0] != 1 or vm[1] or not vm[2]:
                    failures.append(f"{name}: expected a clean refusal, got outcome={outcome!r} "
                                    f"rc={vm[0]} out={vm[1][:200]!r} err={vm[2][:300]!r}")
                elif b"not compiled for the VM" not in vm[2]:
                    failures.append(f"{name}: refusal lacks the VM refusal wording: {vm[2][:300]!r}")
                elif (vm[3] or {}).get("vm_executions", 0) != 0:
                    failures.append(f"{name}: refused after execution: {vm[3]!r}")
            elif expected in ("runtime", "ok"):
                want_rc = 1 if expected == "runtime" else 0
                wrong_err = not vm[2] if expected == "runtime" else bool(vm[2])
                if outcome not in ("vm", "vm-error") or vm[0] != want_rc or wrong_err:
                    failures.append(f"{name}: expected {expected} execution, got outcome={outcome!r} "
                                    f"rc={vm[0]} err={vm[2][:300]!r}")
                if (vm[0], vm[1], vm[2]) != (legacy[0], legacy[1], legacy[2]):
                    failures.append(f"{name}: VM differs from legacy: vm={(vm[0], vm[1], vm[2])!r} "
                                    f"legacy={(legacy[0], legacy[1], legacy[2])!r}")
                if (auto[0], auto[1], auto[2]) != (legacy[0], legacy[1], legacy[2]):
                    failures.append(f"{name}: NIFT_VM=1 differs from legacy: "
                                    f"auto={(auto[0], auto[1], auto[2])!r} legacy={(legacy[0], legacy[1], legacy[2])!r}")
            else:
                failures.append(f"{name}: unknown expectation {expected!r}")
    for failure in failures:
        print("FAIL " + failure)
    print(("PASS" if not failures else "FAIL") +
          f" vm arity safety: {len(CASES)} cases, {execs} executions, {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
