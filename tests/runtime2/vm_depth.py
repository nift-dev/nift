#!/usr/bin/env python3
"""Runtime 2.0 R9: expression-depth boundaries and low-stack behaviour.

  vm_depth.py --nift ./nift

The parser/compiler keep explicit resource guards (unit tree 256, expression
depth 96, block depth 256) but no longer impose accidental shallower caps.
This suite pins the admitted/refused boundaries and checks that deep inputs
are refused cleanly (a stats fallback reason, exit below 128, no timeout)
even when the child runs with a 1 MiB stack.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

try:
    import resource
except ImportError:  # Windows: no RLIMIT_STACK; the deep checks still run on the default stack.
    resource = None

STACK = 1024 * 1024
LIMIT_REASONS = ("nesting-limit", "opaque:nesting-limit")


def invoke(nift, source, mode="classify", stack=None, timeout=30):
    with tempfile.TemporaryDirectory() as work:
        with open(os.path.join(work, "p.f"), "w") as handle:
            handle.write(source)
        stats = os.path.join(work, ".stats.jsonl")
        env = dict(os.environ, NIFT_VM=mode, NIFT_VM_STATS=stats)
        env.setdefault("LANG", "C")
        env.setdefault("LC_ALL", "C")
        preexec = None
        if stack is not None and resource is not None:
            def preexec():
                try:
                    resource.setrlimit(resource.RLIMIT_STACK, (stack, stack))
                except (OSError, ValueError):
                    pass

        try:
            proc = subprocess.run([nift, "p.f"], cwd=work, env=env, capture_output=True,
                                  stdin=subprocess.DEVNULL, timeout=timeout, preexec_fn=preexec)
        except subprocess.TimeoutExpired:
            return {"timeout": True}
        record = None
        if os.path.exists(stats):
            lines = open(stats).read().splitlines()
            if lines:
                record = json.loads(lines[-1])
        return {"timeout": False, "rc": proc.returncode, "out": proc.stdout.decode("utf-8", "replace"),
                "err": proc.stderr.decode("utf-8", "replace"), "stats": record}


def flat(terms):
    return "x := 1" + " + 1" * (terms - 1) + "\nprint(x)\n"


def arrays(n):
    return "x := " + "[" * n + "1" + "]" * n + "\nprint(x)\n"


def unary(n):
    return "x := " + "!" * n + "true\nprint(x)\n"


def calls(n):
    return "fn(id(x)) { return x }\nprint(" + "id(" * n + "1" + ")" * n + ")\n"


def id_calls(n):
    return "id(" * n + "1" + ")" * n


def method(n):
    return "s := \"a\"\nprint(s" + ".to_string()" * n + ")\n"


def members(n):
    return "o := {\"a\": 1}\nprint(o" + ".a" * n + ")\n"


def safe_members(n):
    return "o := {\"a\": 1}\nprint(o" + "?.a" * n + ")\n"


def mixed(depth):
    n = depth - 3
    return "fn(id(x)) { return x }\nx := id(" + "[" * n + "-1" + "]" * n + ")\nprint(1)\n"


def grouped_target(n, target, op):
    return "x := 1\na := [0]\no := {\"k\": 1}\n" + "(" * n + target + ")" * n + op + "\n"


def grouped(n):
    return "print(" + "(" * n + "1" + ")" * n + ")\n"


def outcome(result):
    if result.get("timeout"):
        return ("timeout", None)
    stats = result.get("stats") or {}
    return (stats.get("outcome"), stats.get("reason"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", default="./nift")
    parser.add_argument("--timeout", type=int, default=60)
    args = parser.parse_args()
    nift = os.path.abspath(args.nift)
    failures = []

    def check(name, result, want_outcome, want_reason=None):
        got = outcome(result)
        ok = got[0] == want_outcome and (want_reason is None or got[1] == want_reason)
        if not ok:
            failures.append("%s: got %r, want (%r, %r)" % (name, got, want_outcome, want_reason))

    # Flat left-nested chains are bounded by the 256-node unit tree.
    for n in (47, 48, 49, 254):
        check("flat-%d" % n, invoke(nift, flat(n), timeout=args.timeout), "compiled")
    for n in (255, 256, 257):
        check("flat-%d" % n, invoke(nift, flat(n), timeout=args.timeout), "fallback", "nesting-limit")

    # Arrays and prefix operators consume one parse level each; a call link is
    # charged through its argument, not twice, and a signed numeric literal is
    # part of the literal. These match legacy's admitted boundaries.
    for n in (94, 95):
        check("array-%d" % n, invoke(nift, arrays(n), timeout=args.timeout), "compiled")
    for n in (96, 97):
        check("array-%d" % n, invoke(nift, arrays(n), timeout=args.timeout), "fallback",
              "opaque:nesting-limit")
    for n in (94, 95):
        check("unary-%d" % n, invoke(nift, unary(n), timeout=args.timeout), "compiled")
    for n in (96, 97):
        check("unary-%d" % n, invoke(nift, unary(n), timeout=args.timeout), "fallback",
              "opaque:nesting-limit")
    for n in (94, 95):
        check("call-%d" % n, invoke(nift, calls(n), timeout=args.timeout), "compiled")
    for n in (96, 97):
        check("call-%d" % n, invoke(nift, calls(n), timeout=args.timeout), "fallback",
              "opaque:nesting-limit")
    for n in (94, 95):
        check("method-%d" % n, invoke(nift, method(n), timeout=args.timeout), "compiled")
    for n in (96, 97):
        check("method-%d" % n, invoke(nift, method(n), timeout=args.timeout), "fallback",
              "opaque:nesting-limit")

    # R9: deep member and safe-link chains at admitted depth are not a hang.
    # Each link used to infer its receiver twice, doubling per link. The check
    # is a process timeout (a broken inference is exponential, not slow); the
    # plain chain is a stable type refusal at the second member, the safe one
    # compiles with a null-propagating type.
    deep_timeout = min(args.timeout, 15)
    for n in (30, 60, 94):
        result = invoke(nift, members(n), timeout=deep_timeout)
        if result.get("timeout"):
            failures.append("member-%d: timed out after %ss" % (n, deep_timeout))
        else:
            check("member-%d" % n, result, "fallback", "type:member")
        result = invoke(nift, safe_members(n), timeout=deep_timeout)
        if result.get("timeout"):
            failures.append("safe-member-%d: timed out after %ss" % (n, deep_timeout))
        else:
            check("safe-member-%d" % n, result, "compiled")

    for depth in (96, 97):
        check("mixed-%d" % depth, invoke(nift, mixed(depth), timeout=args.timeout), "compiled")
    check("mixed-98", invoke(nift, mixed(98), timeout=args.timeout), "fallback", "opaque:nesting-limit")

    # Legacy strips enclosing plain grouping parentheses before evaluation, so
    # a run of them costs one parse level, not one per pair.
    def check_grouping(name, n, stack):
        result = invoke(nift, grouped(n), mode="require", stack=stack, timeout=args.timeout)
        stats = result.get("stats") or {}
        if (result.get("timeout") or result.get("rc") != 0 or result.get("out") != "1\n" or
                stats.get("outcome") != "vm" or stats.get("vm_executions", 0) < 1 or
                stats.get("legacy_executions", 0) != 0):
            failures.append("%s: %r" % (name, {
                "timeout": result.get("timeout"), "rc": result.get("rc"), "out": result.get("out"),
                "err": result.get("err"), "outcome": stats.get("outcome"),
                "vm_executions": stats.get("vm_executions"),
                "legacy_executions": stats.get("legacy_executions")}))
    low_stack = STACK if resource is not None else None
    # The output baseline is only for a whole top-level output call; nested
    # output calls are charged normally and must not run.
    top = invoke(nift, calls(95), mode="require", stack=low_stack, timeout=args.timeout)
    stats = top.get("stats") or {}
    if (top.get("timeout") or top.get("rc") != 0 or top.get("out") != "1\n" or
            stats.get("outcome") != "vm" or stats.get("vm_executions", 0) < 1 or
            stats.get("legacy_executions", 0) != 0):
        failures.append("top-level-output-95: %r" % {
            "timeout": top.get("timeout"), "rc": top.get("rc"), "out": top.get("out"),
            "outcome": stats.get("outcome"), "vm_executions": stats.get("vm_executions"),
            "legacy_executions": stats.get("legacy_executions")})
    nested_output = (
        ("assign-95", "fn(id(x)) { return x }\nx := print(" + id_calls(95) + ")\n"),
        ("array-94", "fn(id(x)) { return x }\nx := [print(" + id_calls(94) + ")]\n"),
        ("argument-95", "fn(id(x)) { return x }\nfn(f(x)) { return x }\nf(print(" +
         id_calls(95) + "))\n"),
        ("operator-95", "fn(id(x)) { return x }\nprint(" + id_calls(95) + ") + 1\n"),
    )
    for name, source in nested_output:
        got = outcome(invoke(nift, source, stack=low_stack, timeout=args.timeout))
        if got[0] != "fallback" or got[1] != "opaque:nesting-limit":
            failures.append("nested-output-%s classify: %r" % (name, got))
        result = invoke(nift, source, mode="require", stack=low_stack, timeout=args.timeout)
        if (result.get("timeout") or result.get("rc", 0) == 0 or result.get("out") or
                "opaque:nesting-limit" not in result.get("err", "")):
            failures.append("nested-output-%s require: %r" % (name, {
                "timeout": result.get("timeout"), "rc": result.get("rc"), "out": result.get("out"),
                "err": result.get("err")}))
    for n in (500, 5000, 8000):
        check_grouping("grouping-%d" % n, n, None)
    # 100,000 pure grouping parentheses are handled iteratively on a 1 MiB
    # stack: the VM itself executes them, never legacy.
    check_grouping("grouping-100000 under 1 MiB stack", 100000, low_stack)

    # Negative controls far above the limits fail cleanly: a documented reason,
    # no signal, no timeout.
    for name, source in (("unary-5000", unary(5000)), ("array-5000", arrays(5000)),
                         ("call-5000", calls(5000)), ("flat-100000", flat(100000))):
        result = invoke(nift, source, stack=low_stack, timeout=args.timeout)
        got = outcome(result)
        if result.get("timeout") or result.get("rc", 128) >= 128 or got[0] != "fallback" or got[1] not in LIMIT_REASONS:
            failures.append("%s under 1 MiB stack: %r" % (name, {
                "timeout": result.get("timeout"), "rc": result.get("rc"), "outcome": got}))

    # Wholly grouped assignment/increment/compound targets: legacy errors and
    # the VM must refuse before executing, on a 1 MiB stack too.
    for n in (1, 65, 100):
        for target in ("x", "a[0]", "o.k"):
            for op in (" = 5", "++", " += 2"):
                source = grouped_target(n, target, op)
                legacy = invoke(nift, source, mode="0", stack=low_stack, timeout=args.timeout)
                vm = invoke(nift, source, mode="require", stack=low_stack, timeout=args.timeout)
                if legacy.get("timeout") or legacy.get("rc", 0) == 0 or legacy.get("out"):
                    failures.append("grouped-target-%d-%s-%s legacy: %r" % (
                        n, target, op, {k: legacy.get(k) for k in ("timeout", "rc", "out", "err")}))
                if (vm.get("timeout") or vm.get("rc", 0) == 0 or vm.get("out") or
                        "opaque:legacy-runtime-error" not in vm.get("err", "")):
                    failures.append("grouped-target-%d-%s-%s vm: %r" % (
                        n, target, op, {k: vm.get(k) for k in ("timeout", "rc", "out", "err")}))

    if failures:
        for failure in failures:
            print("FAIL " + failure, file=sys.stderr)
        print("FAIL vm depth: %d failure(s)" % len(failures))
        return 1
    print("PASS vm depth")
    return 0


if __name__ == "__main__":
    sys.exit(main())
