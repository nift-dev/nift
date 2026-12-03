#!/usr/bin/env python3
"""R1 (general native argument evaluation) regression suite.

Covers the native argument contracts added for R1 on the VM:
  * obj.get(key, default): lazy default, present-null, exactly-once receiver/key,
    computed and throwing operands, in loops/functions.
  * range/substr/slice: sequential evaluation and validation, exactly-once,
    invalid-first suppression, receiver aliasing.
  * setenv/unsetenv/env: computed operands in order.
  * filesystem move/copy/remove: per-operand evaluation+validation, exactly-once,
    arrays/globs, multiple sources, invalid-first suppression, native:: and
    Dynamic dispatch through the same lowering.

Some filesystem recipes intentionally differ from legacy (which double-evaluates
prepared-loop operands): their exactly-once result is asserted explicitly.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

failures = []
checks = 0


def environment(work):
    return {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C", "LC_ALL": "C", "TZ": "UTC",
            "HOME": work, "TMPDIR": work,
            **{k: os.environ[k] for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS") if k in os.environ}}


def run_one(nift, root, source, files, mode):
    for name, data in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data)
    script = root / "case.f"
    script.write_text(source + "\n")
    env = environment(str(root))
    env["NIFT_VM"] = mode
    proc = subprocess.run([nift, "case.f"], cwd=root, env=env, capture_output=True, text=True, timeout=60)
    result = {"exit": proc.returncode, "stdout": proc.stdout, "stderr": proc.stderr,
              "files": {p.relative_to(root).as_posix(): p.read_text()
                        for p in root.rglob("*") if p.is_file() and p != script}}
    return result


def normalise(result, root):
    result = dict(result)
    result["stderr"] = result["stderr"].replace(str(root), "<ROOT>")
    result["stdout"] = result["stdout"].replace(str(root), "<ROOT>")
    return result


def case(name, source, legacy_equal=True, expected=None, files=None):
    global checks
    checks += 1
    files = files or {}
    with tempfile.TemporaryDirectory(prefix="nift-r1-") as directory:
        root = Path(directory).resolve()
        vm = normalise(run_one(ROOT_NIFT, root, source, files, "require"), root)
        if legacy_equal:
            legacy = normalise(run_one(ROOT_NIFT, root, source, files, "0"), root)
            if vm != legacy:
                failures.append(f"{name}: VM != legacy\n  vm     {vm}\n  legacy {legacy}")
                return
        if expected is not None:
            for key, want in expected.items():
                if vm.get(key) != want:
                    failures.append(f"{name}: {key} {vm.get(key)!r} != {want!r} (full {vm!r})")
                    return
        print(f"PASS {name}")


def fs_files():
    return {"a": "A", "b": "B", "one/a": "ONE", "two/a": "TWO"}


def main():
    global ROOT_NIFT
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", default="./nift")
    args = parser.parse_args()
    ROOT_NIFT = str(Path(args.nift).resolve())

    # ---- object.get -----------------------------------------------------
    case("get-present", 'fn(d()) { print("default"); return 9 }\n'
                        'o := {"a": 1}\nprint(o.get("a", d()))\n')
    case("get-present-null", 'fn(d()) { print("default"); return 9 }\n'
                             'o := {"a": null}\nprint(o.get("a", d()))\n')
    case("get-absent-default-once", 'fn(d()) { print("default"); return 9 }\n'
                                    'o := {"a": 1}\nprint(o.get("z", d()))\n')
    case("get-missing-key-throwing-default", 'fn(d()) { print("default"); return 1 / 0 }\n'
                                             'o := {"a": 1}\nprint(o.get("z", d()))\n',
         legacy_equal=False, expected={"exit": 1, "stdout": "default\n"})
    case("get-key-throw-suppresses-default", 'fn(d()) { print("default"); return 9 }\n'
                                            'o := {"a": 1}\nprint(o.get(o.zz, d()))\n',
         legacy_equal=False, expected={"exit": 1, "stdout": ""})
    case("get-receiver-key-once", 'fn(rec()) { print("receiver"); return {"a": 1} }\n'
                                  'fn(key()) { print("key"); return "a" }\n'
                                  'fn(d()) { print("default"); return 9 }\n'
                                  'print(rec().get(key(), d()))\n')
    case("get-chained", 'fn(d()) { print("default"); return 9 }\n'
                        'o := {"a": {"b": 1}}\nprint(o.get("a", {}).get("b", d()))\n')
    case("get-in-loop", 'fn(d()) { print("default"); return 9 }\n'
                        'o := {"a": 1}\ni := 0\nwhile (i < 2) { i += 1\nprint(o.get("a", d())) }\n',
         legacy_equal=False, expected={"exit": 0, "stdout": "1\n1\n"})
    case("get-in-function", 'fn(d()) { print("default"); return 9 }\n'
                            'fn(lookup(o)) { return o.get("a", d()) }\n'
                            'print(lookup({"a": 1}))\nprint(lookup({"b": 1}))\n')
    case("get-dynamic-object-array", 'fn(d()) { print("default"); return 9 }\n'
                                     'fn(lookup(o)) { return o.get("z", d()) }\n'
                                     'print(lookup({"a": 1}))\nprint(lookup([1]))\n',
         legacy_equal=False, expected={"exit": 1, "stdout": "default\n9\n"})

    # ---- range / substr / slice ----------------------------------------
    case("range-computed-stop", 'fn(f()) { print("stop"); return 3 }\n'
                                'r := range(0, f())\nprint(r.size())\n')
    case("range-invalid-first-suppresses", 'fn(f()) { print("stop"); return 3 }\n'
                                           'r := range("x", f())\nprint(r.size())\n')
    case("range-invalid-second-suppresses", 'fn(f()) { print("step"); return 1 }\n'
                                            'r := range(0, "x", f())\nprint(r.size())\n')
    case("substr-computed", 'fn(f()) { print("len"); return 2 }\n'
                            's := "abcd"\nprint(s.substr(1, f()))\n')
    case("substr-invalid-first-suppresses", 'fn(f()) { print("len"); return 2 }\n'
                                            's := "abcd"\nprint(s.substr("x", f()))\n')
    case("substr-receiver-alias", 's := "abc"\n'
                                  'fn(f()) { s = "zzz"; print("len"); return 2 }\n'
                                  'print(s.substr(1, f()))\n')
    case("slice-computed", 'fn(f()) { print("end"); return 2 }\n'
                           'a := [1, 2, 3]\nprint(a.slice(1, f()).stringify())\n')
    case("slice-invalid-first-suppresses", 'fn(f()) { print("end"); return 2 }\n'
                                           'a := [1, 2, 3]\nprint(a.slice("x", f()).stringify())\n')
    case("slice-receiver-alias-mutation", 'a := [1, 2, 3]\n'
                                          'fn(f()) { a.push(4); print("end"); return 2 }\n'
                                          'print(a.slice(1, f()).stringify())\n')
    case("slice-throw-later", 'fn(f()) { print("end"); return 1 / 0 }\n'
                              'a := [1, 2, 3]\nprint(a.slice(1, f()).stringify())\n',
         legacy_equal=False, expected={"exit": 1, "stdout": "end\n"})

    # ---- environment ----------------------------------------------------
    case("setenv-computed-order", 'fn(g()) { print("value"); return "a" + "b" }\n'
                                  'setenv("NIFT_R1_SEQ", g())\nprint(getenv("NIFT_R1_SEQ"))\n')
    case("setenv-invalid-first-suppresses", 'fn(g()) { print("value"); return "ab" }\n'
                                            'setenv(1, g())\n')
    case("unsetenv-computed", 'setenv("NIFT_R1_UNSET", "x")\n'
                              'fn(g()) { print("name"); return "NIFT_R1_UNSET" }\n'
                              'unsetenv(g())\nprint(getenv("NIFT_R1_UNSET"))\n')

    # ---- filesystem -----------------------------------------------------
    case("fs-rm-invalid-first-suppresses", 'fn(g()) { print("later"); return "b" }\n'
                                           'native::rm(1, g())\n', files=fs_files(),
         legacy_equal=False, expected={"exit": 1, "stdout": "",
                                       "files": {"a": "A", "b": "B", "one/a": "ONE", "two/a": "TWO"}})
    case("fs-rm-computed-later", 'fn(g()) { print("later"); return "b" }\n'
                                 'native::rm("a", g())\n', files=fs_files())
    case("fs-rm-array", 'native::rm(["a", "b"])\n', files=fs_files())
    case("fs-copy-array-multiple-sources",
         'native::cp(["a", "b"], "one")\n', files=fs_files())
    case("fs-copy-invalid-source-suppresses-dest",
         'fn(g()) { print("dest"); return "one" }\n'
         'native::cp(["a", 7], g())\n', files=fs_files(),
         legacy_equal=False, expected={"exit": 1, "stdout": ""})
    case("fs-move-unmatched-suppresses-dest",
         'fn(g()) { print("dest"); return "out" }\n'
         'move("*.missing", g())\n', files=fs_files(),
         legacy_equal=False, expected={"exit": 1, "stdout": ""})
    case("fs-move-dest-throw-no-operation",
         'fn(g()) { print("dest"); return 1 / 0 }\n'
         'move("a", g())\n', files=fs_files(),
         legacy_equal=False, expected={"exit": 1, "stdout": "dest\n"})
    case("fs-move-exactly-once-loop",
         'n := 0\nfn(src()) { n += 1; print("s" + n); return "a" }\n'
         'fn(dst()) { n += 1; print("d" + n); return "out" }\n'
         'j := 0\nwhile (j < 1) { move(src(), dst()); j += 1 }\nprint(n)',
         files=fs_files(), legacy_equal=False,
         expected={"exit": 0, "stdout": "s1\nd2\n2\n",
                   "files": {"out": "A", "b": "B", "two/a": "TWO", "one/a": "ONE"}})
    case("fs-copy-argument-mutates-source",
         'source := "a"\nfn(dst()) { source = "b"; print("dest"); return "out" }\n'
         'j := 0\nwhile (j < 1) { copy(source, dst()); j += 1 }',
         files=fs_files(), legacy_equal=False,
         expected={"exit": 0, "stdout": "dest\n",
                   "files": {"out": "A", "b": "B", "a": "A", "two/a": "TWO", "one/a": "ONE"}})
    case("fs-native-qualified-computed-dest",
         'fn(g()) { print("dest"); return "out" }\n'
         'native::cp("a", g())\n', files=fs_files())

    if failures:
        print(f"FAIL r1 native arguments: {len(failures)} failure(s) of {checks}")
        for failure in failures:
            print("  " + failure)
        return 1
    print(f"PASS r1 native arguments: {checks} cases")
    return 0


if __name__ == "__main__":
    sys.exit(main())
