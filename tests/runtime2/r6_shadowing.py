#!/usr/bin/env python3
"""R6 (owner ruling, Phase III): function/callable shadowing and explicit native access.

User-defined functions, callable bindings and parameters may take registered
native/built-in names; the lexical definition wins. Registered native names are
not reserved. `native::` reaches public registered natives even when shadowed,
never internal compiler operators. args/cmd, language syntax, the L6 mandatory
qualification and session schema/value coexistence are preserved.

Every positive case must run entirely on the VM (stats outcome vm/vm-error and
zero legacy executions). Runtime errors are asserted after their side effects,
never as an admission bypass.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

FAILS = []


def env_for(d, vm):
    e = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    e.update(PATH="/usr/bin:/bin", HOME=d, LANG="C", NO_COLOR="1", NIFT_VM="require" if vm else "0")
    return e


def run_script(nift, src, files=None, extra=None, vm=True):
    d = tempfile.mkdtemp(prefix="r6-")
    try:
        for name, data in (files or {}).items():
            path = os.path.join(d, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as f:
                f.write(data)
        with open(os.path.join(d, "main.f"), "w") as f:
            f.write(src)
        stats = os.path.join(d, "stats.jsonl")
        env = env_for(d, vm)
        env["NIFT_VM_STATS"] = stats
        env.update(extra or {})
        p = subprocess.run([nift, "main.f"], cwd=d, env=env, capture_output=True, text=True, timeout=60,
                           stdin=subprocess.DEVNULL)
        st = json.loads(open(stats).read().splitlines()[-1]) if os.path.exists(stats) else {}
        return p.returncode, p.stdout, p.stderr, st, d
    finally:
        shutil.rmtree(d, ignore_errors=True)


def run_session(nift, inputs):
    d = tempfile.mkdtemp(prefix="r6-session-")
    try:
        stats = os.path.join(d, "stats.jsonl")
        env = env_for(d, True)
        env["NIFT_VM_STATS"] = stats
        p = subprocess.run([nift, "-i"], cwd=d, env=env, input=inputs, capture_output=True, text=True, timeout=60)
        rows = [json.loads(x) for x in open(stats).read().splitlines()] if os.path.exists(stats) else []
        return p.returncode, p.stdout, p.stderr, rows
    finally:
        shutil.rmtree(d, ignore_errors=True)


def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + ((": " + detail) if detail and not cond else ""))
    if not cond:
        FAILS.append(name)


def positive(name, src, want, files=None, extra=None, stderr_ok=False):
    rc, out, err, st, _ = run_script(NIFT, src, files, extra)
    ok = rc == 0 and out == want and (stderr_ok or err == "") and st.get("outcome") == "vm" and \
        st.get("legacy_executions") == 0
    check(name, ok, "rc %s out %r err %r stats %r (want %r)" % (rc, out, err[-300:], st, want))


def runtime_error(name, src, want_out, needle, files=None, extra=None):
    rc, out, err, st, _ = run_script(NIFT, src, files, extra)
    ok = rc == 1 and out == want_out and needle in err and st.get("legacy_executions") == 0 and \
        st.get("outcome") in ("vm-error", "vm")
    check(name, ok, "rc %s out %r err %r stats %r (need %r)" % (rc, out, err[-300:], st, needle))


def refusal(name, src, needle, files=None, extra=None):
    rc, out, err, st, _ = run_script(NIFT, src, files, extra)
    ok = rc == 1 and out == "" and needle in err and st.get("vm_executions", 0) == 0 and \
        st.get("legacy_executions", 0) == 0
    check(name, ok, "rc %s out %r err %r stats %r (need %r)" % (rc, out, err[-300:], st, needle))


NIFT = ""


def main_cases():
    # User functions shadow the listed native heads; native:: remains the native.
    positive("fn-shadows-native-heads",
             'fn(min(a, b)) { return 0 }\nfn(max(a, b)) { return 1 }\n'
             'fn(type(x)) { return "user" }\nfn(error(x)) { return 9 }\n'
             'fn(len(x)) { return 8 }\nfn(sha256(x)) { return "h" }\n'
             'fn(sha256_file(p)) { return "f" }\nfn(print(x)) { return "P" + x }\n'
             'native::print(min(1, 2))\nnative::print(max(1, 2))\nnative::print(type(1))\n'
             'native::print(error(1))\nnative::print(len(1))\nnative::print(sha256("a"))\n'
             'native::print(sha256_file("a"))\nnative::print(print("x"))\n',
             "0\n1\nuser\n9\n8\nh\nf\nPx\n")

    positive("error-fn-and-binding-shadow",
             'fn(error(x)) { return 1 }\nnative::print(error(1))\n'
             'error := (x) => 2\nnative::print(error(1))\n',
             "1\n2\n")
    positive("error-constructor-unshadowed",
             'native::print(type(error("m")))\n', "error\n")

    # Binding-wins names: the value, not the built-in/constructor.
    positive("binding-wins-native-names",
             'map := () => 7\nset := (x) => x + 1\nstack := (x) => x * 2\n'
             'validate := (a, b) => "v"\ndeepcopy := (x) => x + 3\n'
             'cancel := (x) => x + 4\nchannel := (x) => x + 5\n'
             'native::print(map())\nnative::print(set(1))\nnative::print(stack(2))\n'
             'native::print(validate(1, 2))\nnative::print(deepcopy(1))\n'
             'native::print(cancel(1))\nnative::print(channel(1))\n',
             "7\n2\n4\nv\n4\n5\n6\n")

    # A non-callable shadow is undefined callable after the argument side effect.
    runtime_error("non-callable-shadow-after-args",
                  'n := 0\nfn(inc()) { native::print("arg")\nn = n + 1\nreturn 1 }\n'
                  'min := 5\nmin(inc())\nnative::print("unreached")\n',
                  "arg\n", "undefined callable: min")

    # Local, block, loop, lambda-parameter, closure and global shadowing.
    positive("scopes-closures",
             'fn(f()) { min := (x) => x + 10\nreturn min(1) }\n'
             'native::print(f())\ni := 0\nwhile (i < 2) {\n  min := (x) => x + i\n'
             '  native::print(min(10))\n  i += 1\n}\n'
             'if (true) { min := (x) => x * 2\nnative::print(min(5)) }\n'
             'g := (min) => min(3)\nnative::print(g((x) => x - 1))\n'
             'fn(make(offset)) { return (min) => min + offset }\n'
             'h := make(10)\nnative::print(h(5))\n',
             "11\n10\n11\n10\n2\n15\n")

    # Async named function shadowing (R11 infrastructure), and a sync lambda
    # shadowing the async name.
    positive("async-shadowing",
             'fn[async](work(x)) { return x + 1 }\nnative::print(await work(2))\n'
             'work := (x) => x * 10\nnative::print(work(5))\n',
             "3\n50\n")

    # thread is a call-site/declaration-order tier: a later binding does not
    # affect an earlier spawn, its own RHS still spawns, and once shadowed the
    # ordinary binding wins.
    positive("thread-later-binding",
             'fn(work(x)) { return x + 1 }\nt := thread(work, 1)\nthread := 5\n'
             'native::print(t.join())\n', "2\n")
    positive("thread-rhs-spawn",
             'fn(work(x)) { return x + 1 }\nthread := thread(work, 1)\n'
             'native::print(thread.join())\n', "2\n")
    runtime_error("thread-earlier-binding",
                  'thread := 5\nfn(inc()) { native::print("arg")\nreturn 1 }\n'
                  'thread(inc())\nnative::print("unreached")\n',
                  "arg\n", "undefined callable: thread")
    positive("thread-param-shadow",
             'fn(work(x)) { return x + 1 }\nfn(f(thread)) { return thread(1) }\n'
             'native::print(f((x) => x + 2))\n', "3\n")
    positive("thread-local-shadow",
             'fn(work(x)) { return x + 1 }\nfn(f()) { thread := (x) => x + 10\n'
             'return thread(1) }\nnative::print(f())\n', "11\n")
    positive("thread-async-interplay",
             'fn(work(x)) { return x + 1 }\nt := thread(work, 2)\n'
             'thread := (x) => x * 10\nnative::print(t.join())\n'
             'native::print(thread(3))\n', "3\n30\n")

    # The same declaration-order rule applies to the collection constructors.
    positive("map-later-binding",
             'm := map()\nmap := 5\nm.set("a", 1)\n'
             'native::print(m.get("a"))\n', "1\n")
    positive("map-rhs-constructor",
             'map := map()\nnative::print(map.size())\n', "0\n")

    # native:: public access to shadowed natives, and no internal/method entry.
    positive("native-qualified-public",
             'fn(min(a, b)) { return 0 }\nfn(type(x)) { return "user" }\n'
             'fn(sha256(x)) { return "u" }\n'
             'native::print(native::min(1, 2))\nnative::print(native::type(1))\n'
             'native::print(native::sha256("a").length())\n',
             "1\nint\n64\n")
    refusal("native-internal-not-nameable",
            'print("first")\nnative::read_val()\n', "native::read_val is not a native function")

    # The seven L6 natives stay qualified; a user function of each name is
    # ordinary, while native:: performs the host operation.
    l6 = ('fn(cat(x)) { return "u" }\nfn(cp(a, b)) { return "u" }\nfn(mv(a, b)) { return "u" }\n'
          'fn(rm(a)) { return "u" }\nfn(ls(a)) { return "u" }\nfn(mkdir(a)) { return "u" }\n'
          'fn(touch(a)) { return "u" }\n'
          'native::print(cat("x") + cp(1, 2) + mv(1, 2) + rm(1) + ls(1) + mkdir(1) + touch(1))\n'
          'native::mkdir("dd")\nnative::touch("dd/t")\nnative::cp("a.txt", "dd/b.txt")\n'
          'native::mv("dd/b.txt", "dd/c.txt")\n'
          'native::cat("dd/c.txt")\n'
          'native::print(native::ls("dd").length())\nnative::rm("dd/c.txt")\n'
          'native::print(native::ls("dd").length())\n')
    rc, out, err, st, d = run_script(NIFT, l6, {"a.txt": "A"})
    # The run helper removes its temp dir; check the observable output only.
    check("l6-shadowed-qualified",
          rc == 0 and out == "uuuuuuu\nA2\n1\n" and err == "" and st.get("legacy_executions") == 0,
          "rc %s out %r err %r stats %r" % (rc, out, err[-300:], st))

    # Native checks are not bypassed by qualification: arity and host failure.
    refusal("qualified-arity-check", 'native::min()\n', "builtin-arity:min")
    runtime_error("qualified-host-check", 'native::cat("missing.txt")\n', "", "cat")

    # Imported definition shadows a built-in; export collision remains a refusal.
    positive("import-shadow-builtin",
             'import("lib.f")\nnative::print(min(1, 2))\n',
             "7\n", {"lib.f": 'fn(min(a, b)) { return 7 }\nexport(min)\n'})
    refusal("import-export-collision",
            'import("a.f")\nimport("b.f")\nprint(x)\n', "export collides",
            {"a.f": "x := 1\nexport(x)\n", "b.f": "x := 2\nexport(x)\n"})


def session_cases():
    # A built-in name defined as a function, then called in a later input.
    rc, out, err, rows = run_session(NIFT, 'fn(min(a, b)) { return 0 }\n'
                                             'print(min(1, 2))\nexit\n')
    check("session-fn-shadow-across-inputs",
          rc == 0 and out == "0\n" and err == "" and rows and
          all(r.get("outcome") == "vm" and r.get("legacy_executions") == 0 for r in rows),
          "rc %s out %r err %r stats %r" % (rc, out, err[-300:], rows))

    # Function then callable binding replacement (legacy reads the binding).
    rc, out, err, rows = run_session(NIFT, 'fn(g()) { return 1 }\nprint(g())\n'
                                             'g := () => 2\nprint(g())\nexit\n')
    check("session-callable-shadow-replacement",
          rc == 0 and out == "1\n2\n" and err == "" and rows and
          all(r.get("outcome") == "vm" and r.get("legacy_executions") == 0 for r in rows),
          "rc %s out %r err %r stats %r" % (rc, out, err[-300:], rows))

    # Parameter shadows a native name in a later function.
    rc, out, err, rows = run_session(NIFT, 'fn(f(min)) { return min(3, 4) }\n'
                                             'print(f((a, b) => a - b))\nexit\n')
    check("session-param-shadow",
          rc == 0 and out == "-1\n" and err == "" and rows and
          all(r.get("outcome") == "vm" and r.get("legacy_executions") == 0 for r in rows),
          "rc %s out %r err %r stats %r" % (rc, out, err[-300:], rows))

    # A schema and a value binding of the same spelling coexist; construction
    # keeps its precedence over the value.
    rc, out, err, rows = run_session(NIFT, 'struct(P) { v := 1 }\nP := 5\n'
                                             'print(P)\np := P()\nprint(p.v)\nexit\n')
    check("session-schema-value-coexistence",
          rc == 0 and out == "5\n1\n" and err == "" and rows and
          all(r.get("outcome") == "vm" and r.get("legacy_executions") == 0 for r in rows),
          "rc %s out %r err %r stats %r" % (rc, out, err[-300:], rows))

    # Session-only built-in reservation is gone; args/cmd stay reserved in a
    # block/function (the top-level shadow exception is args_cmd's).
    rc, out, err, rows = run_session(NIFT, 'print := (x) => x + 1\n'
                                             'native::print(2)\nexit\n')
    check("session-binding-native-name",
          rc == 0 and out == "2\n" and err == "" and rows and
          all(r.get("outcome") == "vm" and r.get("legacy_executions") == 0 for r in rows),
          "rc %s out %r err %r stats %r" % (rc, out, err[-300:], rows))


def main():
    global NIFT
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    a = ap.parse_args()
    NIFT = os.path.abspath(a.nift)
    main_cases()
    session_cases()
    print("r6-shadowing: %d failure(s)" % len(FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
