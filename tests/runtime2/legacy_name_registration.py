#!/usr/bin/env python3
"""R6: a registered built-in name is shadowable by user definitions (owner ruling, Phase III).

`sorted_set` is a legacy built-in (ParserExpression.cpp lists the collection constructors as
`{std::string("stack"), ..., std::string("sorted_set")}`). Its registration in legacy_special_name still describes
legacy's own precedence, but R6 says built-in membership alone does not reserve a name: a user
`fn(sorted_set())`, a `sorted_set := ...` binding or a parameter named `sorted_set` is the user's callable on the
VM (legacy's built-in still wins there, the historical reference). Member names (a struct field, a struct method
called as a method) are ordinary on both engines.

Each case records legacy's exact bytes (stdout, stderr with the path removed, exit status), and the VM outcome:
  "vm"         the VM runs it and its bytes equal legacy's
  "vm-shadow"  the VM runs it with its own expected bytes (the deliberate D-009 #3/R6 difference)
  <reason>     the VM refuses before running anything, with that reason and position (line, column)

  legacy_name_registration.py --nift NIFT            the cases
  legacy_name_registration.py --mutants              NIFT_LEGACY_NAMES_MUTANT=1 (the registration removed) must not
                                                     change the R6 shadowing outcomes
The mutant directory is deleted afterwards.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
UNRENDERABLE = b"print: value is not directly renderable\n"
CASES = {
    # name: (program, legacy (rc, stdout, stderr suffix after "main.f:"), VM outcome, VM bytes/reason)
    "user-fn": ('fn(sorted_set()) {\n  return 9\n}\nprint(sorted_set())\n',
                (1, b"", b"4:1: " + UNRENDERABLE), "vm-shadow", (0, b"9\n", b"")),
    "binding": ('sorted_set := () => 9\nprint(sorted_set())\n',
                (1, b"", b"2:1: " + UNRENDERABLE), "vm-shadow", (0, b"9\n", b"")),
    "parameter": ('fn(f(sorted_set)) {\n  return sorted_set()\n}\nprint(f(() => 9))\n',
                  (1, b"", b"4:1: " + UNRENDERABLE), "vm-shadow", (0, b"9\n", b"")),
    "struct-field": ('struct(S) {\n  sorted_set := 1\n  fn(run()) {\n    return 2\n  }\n}\ns := S()\nprint(s.run())\n',
                     (0, b"2\n", b""), "vm", None),
    "struct-method": ('struct(S) {\n  k := 1\n  fn(sorted_set()) {\n    return 9\n  }\n}\ns := S()\nprint(s.sorted_set())\n',
                      (0, b"9\n", b""), "vm", None),
}
MUTANT_CASES = ["user-fn", "binding", "parameter", "struct-field", "struct-method"]


def run(nift, src, mode):
    d = tempfile.mkdtemp(prefix="lnr-")
    try:
        with open(os.path.join(d, "main.f"), "w") as f:
            f.write(src)
        st = os.path.join(d, "st.jsonl")
        env = {"PATH": "/usr/bin:/bin", "HOME": d, "LANG": "C", "NIFT_VM": mode, "NIFT_VM_STATS": st}
        p = subprocess.run(["timeout", "30", nift, "main.f"], cwd=d, env=env, capture_output=True,
                           stdin=subprocess.DEVNULL)
        stats = json.loads(open(st).read().splitlines()[-1]) if os.path.exists(st) else {}
        err = p.stderr.replace((d + "/").encode(), b"")
        return p.returncode, p.stdout, err, stats
    finally:
        shutil.rmtree(d, ignore_errors=True)


def check(nift):
    failing = []
    for name, (src, (lrc, lout, lerr), want, at) in CASES.items():
        problems = []
        rc, out, err, _ = run(nift, src, "0")
        want_err = (b"error: main.f:" + lerr) if lerr else b""
        if (rc, out, err) != (lrc, lout, want_err):
            problems.append("legacy %r, recorded %r" % ((rc, out, err), (lrc, lout, want_err)))
        vrc, vout, verr, st = run(nift, src, "require")
        if want == "vm":
            if st.get("outcome") != "vm" or (vrc, vout, verr) != (rc, out, err):
                problems.append("VM %r %r, legacy %r" % (st.get("outcome"), (vrc, vout, verr), (rc, out, err)))
        elif want == "vm-shadow":
            erc, eout, eerr = at
            if st.get("outcome") != "vm" or st.get("legacy_executions") != 0 or \
                    (vrc, vout, verr) != (erc, eout, eerr):
                problems.append("VM %r %r, expected shadow %r" % (st.get("outcome"), (vrc, vout, verr), at))
        else:
            got = "%s %s:%s" % (st.get("reason"), st.get("line"), st.get("column"))
            if got != "%s %s" % (want, at) or vrc != 1 or vout:
                problems.append("VM %s rc %d stdout %r, expected the refusal %s at %s" % (got, vrc, vout, want, at))
        print(("PASS " if not problems else "FAIL ") + name)
        for p in problems:
            print("    " + p)
        if problems:
            failing.append(name)
    print("legacy-name-registration: %d/%d pass" % (len(CASES) - len(failing), len(CASES)))
    return failing


def mutants():
    out = os.path.join(ROOT, ".build", "mutant-nift", "legacy-names-1")
    try:
        b = subprocess.run([sys.executable, "-B", os.path.join(HERE, "sanctioned_mutant.py"), "--out", out,
                            "--define=-DNIFT_LEGACY_NAMES_MUTANT=1"], capture_output=True, text=True)
        if b.returncode != 0:
            print("FAIL legacy-names mutant: harness: build failed: %s" % (b.stderr[-400:] or b.stdout[-400:]))
            return 1
        failing = check(os.path.join(out, "nift"))
        if failing:
            print("FAIL legacy-names mutant 1: shadowing changed when sorted_set unregistered: %s" % failing)
            return 1
        print("PASS legacy-names mutant 1 (sorted_set unregistered): R6 shadowing unchanged")
        return 0
    finally:
        shutil.rmtree(out, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift")
    ap.add_argument("--mutants", action="store_true")
    args = ap.parse_args()
    if args.mutants:
        return mutants()
    return 1 if check(os.path.abspath(args.nift)) else 0


if __name__ == "__main__":
    sys.exit(main())
