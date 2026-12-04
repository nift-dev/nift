#!/usr/bin/env python3
"""Regression tests for Decimal literals through observable typed parameters.

The zero-valued decimal and huge-exponent spellings decode to Decimal. R3 gives
every declaration and parameter one lexical textual type, in loop code and at
top level. A decimal-spelled parameter is therefore double-typed and a later
`x = 1.5` prints 1.5 in every context (legacy's prepared value typing refused
some of these). An int argument must still reject `x = 1.5`, and a string
argument must reject it as a double-to-string write.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

SPELLINGS = ["0.0", "1e300", "1.7976931348623157e308", "5e-324"]
NEGATIVE = [
    ("int", "2", b"cannot assign double to int binding 'x'"),
    ("string", '"s"', b"cannot assign double to string binding 'x'"),
]


def run(nift, text, vm):
    with tempfile.TemporaryDirectory(prefix="nift-decimal-") as folder:
        path = os.path.join(folder, "case.f")
        with open(path, "w", encoding="utf-8", newline="") as handle:
            handle.write(text)
        env = dict(os.environ)
        env["NIFT_VM"] = "require" if vm else "0"
        env.pop("NIFT_VM_STATS", None)
        result = subprocess.run([nift, path], cwd=folder, capture_output=True, text=True,
                                timeout=60, env=env)
        return result.stdout, result.stderr, result.returncode


def final_error(text):
    return re.sub(r"^error: .*?:\d+:\d+: ", "", text.strip())


def contexts(argument):
    loop = (
        "fn(f(x)) { x = 1.5; print(x) }\n"
        "i := 0\n"
        f"while(i < 1) {{ f({argument}); i += 1 }}\n"
    )
    fn = (
        "fn(f(x)) { x = 1.5; print(x) }\n"
        "fn(case(v)) { f(v) }\n"
        "i := 0\n"
        f"while(i < 1) {{ case({argument}); i += 1 }}\n"
    )
    return {"loop": loop, "fn-from-loop": fn}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", required=True)
    parser.add_argument("--oracle", default=None)
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    nift = os.path.abspath(args.nift)
    oracle = os.path.abspath(args.oracle) if args.oracle else nift
    passed = failed = 0

    for spelling in SPELLINGS:
        for context, text in contexts(spelling).items():
            name = "decimal_param_%s_%s" % (
                spelling.replace("-", "neg").replace(".", "_"), context.replace("-", "_"))
            legacy = run(oracle, text, vm=False)
            vm = run(nift, text, vm=True)
            if vm[2] != 0 or vm[0] != "1.5\n" or vm[1] != "":
                failed += 1
                print(f"FAIL {name}: VM rc={vm[2]} out={vm[0]!r} err={final_error(vm[1])!r}")
                continue
            if legacy[2] == 0 and (legacy[0] != vm[0] or legacy[1] != vm[1]):
                failed += 1
                print(f"FAIL {name}: legacy ran differently: rc={legacy[2]} out={legacy[0]!r} "
                      f"err={legacy[1]!r}")
                continue
            passed += 1
            if args.verbose:
                print(f"PASS {name}: R3 lexical parameter typing (1.5)")

    for kind, argument, want in NEGATIVE:
        for context, text in contexts(argument).items():
            name = "decimal_param_negative_%s_%s" % (kind, context.replace("-", "_"))
            vm = run(nift, text, vm=True)
            if vm[2] == 0 or vm[0] != "" or want not in vm[1].encode():
                failed += 1
                print(f"FAIL {name}: expected a lexical binding-type error, got rc={vm[2]} "
                      f"out={vm[0]!r} err={final_error(vm[1])!r}")
                continue
            passed += 1
            if args.verbose:
                print(f"PASS {name}: rejected with {want.decode()!r}")

    print(f"PASS {passed}, FAIL {failed}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
