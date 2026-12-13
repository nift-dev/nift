#!/usr/bin/env python3
"""R4 general injection: JSON and bounded non-JSON expression injection.

JSON objects/arrays/scalars read through the Host layer, literal/computed
paths, functions/loops/modules/sessions, process/filesystem-produced files,
read limits, fs-root policy, dependency tracing, shadowing and native::.

A non-JSON source (or a top-level JSON string) is evaluated on the Runtime 2.0
compiler/VM against the caller's live lexical environment. Caller parameters,
locals, globals and session bindings are visible; caller functions, lambdas and
callables run with ordinary shadowing and native:: qualification; child
declarations stay local; existing mutable bindings can be assigned, compounded,
incremented and mutated, while const bindings still refuse. The fallback for a
caller scope over 1024 bindings keeps the bounded read-only snapshot contract.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

PY_EXE = sys.executable


def read_stats(path):
    if not path.exists():
        return []
    rows = []
    for line in path.read_text().splitlines():
        try:
            rows.append(json.loads(line))
        except ValueError:
            pass
    return rows


def run(nift, root, source, env_extra=None, trace=False, stdin_text=None, args=("case.f",)):
    (root / "case.f").write_text(source, encoding="utf-8")
    stats = root / "stats.jsonl"
    stats.unlink(missing_ok=True)
    trace_path = root / "trace.jsonl"
    env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    env["NIFT_VM"] = "require"
    env["NIFT_VM_STATS"] = str(stats)
    if trace:
        env["NIFT_TRACE_HOST"] = "3"
        env["NIFT_TRACE_HOST_VERSION"] = "2"
    if env_extra:
        env.update(env_extra)
    fd = None
    pass_fds = ()
    if trace:
        fd = os.open(trace_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        pass_fds = (fd,)
    try:
        proc = subprocess.run([str(nift), *args], cwd=root, env=env, input=stdin_text,
                              text=True, capture_output=True, timeout=60,
                              pass_fds=pass_fds)
    finally:
        if fd is not None:
            os.close(fd)
    rows = read_stats(stats)
    return proc, rows, trace_path.read_text() if trace else ""


def run_legacy(nift, root, source, env_extra=None):
    (root / "case.f").write_text(source, encoding="utf-8")
    env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    env["NIFT_VM"] = "0"
    if env_extra:
        env.update(env_extra)
    return subprocess.run([str(nift), "case.f"], cwd=root, env=env, text=True,
                          capture_output=True, timeout=60)


def vm_only(rows):
    return bool(rows) and all(r.get("vm_executions") == 1 and r.get("legacy_executions") == 0 for r in rows)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", type=Path, required=True)
    a = ap.parse_args()
    nift = a.nift.resolve()
    failures = []

    def check(name, condition, detail=""):
        if not condition:
            failures.append(name + ((": " + str(detail)) if detail else ""))

    def parity(name, files, source, env_extra=None):
        with tempfile.TemporaryDirectory(prefix="r4-") as td:
            base = Path(td)
            oracle_root = base / "legacy"
            vm_root = base / "vm"
            for root in (oracle_root, vm_root):
                root.mkdir()
                for rel, text in files.items():
                    path = root / rel
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(text, encoding="utf-8")
            oracle = run_legacy(nift, oracle_root, source, env_extra)
            proc, rows, _ = run(nift, vm_root, source, env_extra)
            check(name, (proc.returncode, proc.stdout, proc.stderr) ==
                  (oracle.returncode, oracle.stdout, oracle.stderr),
                  (proc.returncode, proc.stdout, proc.stderr, oracle.returncode, oracle.stdout, oracle.stderr))
            check(name + " vm-only", vm_only(rows), rows)

    def vm_error(name, files, source, diagnostic, env_extra=None):
        with tempfile.TemporaryDirectory(prefix="r4-") as td:
            root = Path(td)
            for rel, text in files.items():
                path = root / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")
            proc, rows, _ = run(nift, root, source, env_extra)
            check(name, proc.returncode != 0 and not proc.stdout and diagnostic in proc.stderr,
                  (proc.returncode, proc.stdout, proc.stderr, rows))
            check(name + " vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows), rows)

    json_files = {
        "data.json": '{"a": 1, "b": [true, null]}',
        "array.json": '[{"v": 1}, {"v": 2}]',
        "number.json": "7",
        "bool.json": "true",
        "null.json": "null",
        "string.json": '"hello"',
        "expr.f": "40 + 2\n",
    }
    parity("json objects arrays scalars", json_files, '''obj := inject("data.json")
print(obj.a)
print(obj.b.length())
print(obj.b[1] == null)
arr := inject("array.json")
print(arr.length())
print(arr[1].v)
print(inject("number.json"))
print(inject("bool.json"))
print(inject("null.json"))
print(inject("string.json"))
print(inject("expr.f"))
''')
    parity("json computed paths", json_files, '''p := "data" + ".json"
fn(load(q)) { return inject(q) }
print(inject(p).a)
print(load("array.json")[0].v)
''')
    parity("json function context", json_files, '''fn(load(p)) { return inject(p).a }
print(load("data.json"))
''')
    parity("json module context", {
        **json_files,
        "helper.f": 'fn(load_json(p)) { return inject(p).b[0] }\nexport(load_json)\n',
    }, 'import("./helper.f")\nprint(load_json("data.json"))\n')
    parity("native qualified inject", json_files, 'print(native::inject("data.json").a)\n')
    parity("user function shadows inject", json_files,
           'fn(inject(p)) { return "user" }\nprint(inject("data.json"))\n')

    # Injection inside loops and repeated/read-after-modify runs.
    with tempfile.TemporaryDirectory(prefix="r4-loop-") as td:
        root = Path(td)
        (root / "counter.json").write_text('{"v": 1}', encoding="utf-8")
        source = 'i := 0\nwhile(i < 2) { x := inject("counter.json"); print(x.v); i += 1 }\n'
        first, rows, _ = run(nift, root, source)
        (root / "counter.json").write_text('{"v": 2}', encoding="utf-8")
        second, rows2, _ = run(nift, root, source)
        check("json loop/repeated", (first.returncode, first.stdout) == (0, "1\n1\n"), (first.stdout, first.stderr))
        check("json read-after-modify", (second.returncode, second.stdout) == (0, "2\n2\n"), (second.stdout, second.stderr))
        check("json loop vm-only", vm_only(rows) and vm_only(rows2), (rows, rows2))

    # Session persists an injected value across statements.
    with tempfile.TemporaryDirectory(prefix="r4-session-") as td:
        root = Path(td)
        (root / "sess.json").write_text('{"v": 7}', encoding="utf-8")
        proc, rows, _ = run(nift, root, "", stdin_text='a := inject("sess.json")\nprint(a.v)\nprint(a.v + 1)\n',
                            args=("-i",))
        check("json session", proc.returncode == 0 and proc.stdout == "7\n8\n", (proc.returncode, proc.stdout, proc.stderr))
        check("json session vm-only", vm_only(rows), rows)
        (root / "interp.f").write_text('"$[s]!"\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, "", stdin_text='s := 5\nprint(inject("interp.f"))\n', args=("-i",))
        check("expression session binding", proc.returncode == 0 and proc.stdout == "5!\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        check("expression session vm-only", vm_only(rows), rows)

    # Files produced by process and filesystem operations.
    with tempfile.TemporaryDirectory(prefix="r4-process-") as td:
        root = Path(td)
        program = json.dumps(PY_EXE)
        source = (
            f'r := cmd({program}, "-c", "print(\'{{\\"v\\": 9}}\')").stdout("proc.json").run()\n'
            'print(inject("proc.json").v)\n'
            'f := file("fs.json")\nf.open("w")\nf.write("{\\"v\\": 11}")\nf.save()\nf.close()\n'
            'print(inject("fs.json").v)\n'
        )
        proc, rows, _ = run(nift, root, source)
        check("json from process and fs", proc.returncode == 0 and proc.stdout == "9\n11\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        check("json from process and fs vm-only", vm_only(rows), rows)

    # Dependency observation: each read is traced, nested reads included.
    with tempfile.TemporaryDirectory(prefix="r4-trace-") as td:
        root = Path(td)
        (root / "a.json").write_text('{"v": 1}', encoding="utf-8")
        (root / "nested.f").write_text('inject("a.json")\n', encoding="utf-8")
        proc, rows, trace = run(nift, root, 'print(inject("a.json").v)\nprint(inject("nested.f").v)\n', trace=True)
        seen = [json.loads(line) for line in trace.splitlines() if line.strip()]
        reads = [row.get("arg") for row in seen if row.get("op") == "inject"]
        check("json trace observation", proc.returncode == 0 and proc.stdout == "1\n1\n" and
              len(reads) == 3 and all(str(root) in (r or "") for r in reads), (proc.stdout, proc.stderr, reads))
        check("json trace vm-only", vm_only(rows), rows)

    # Errors and limits.
    vm_error("json missing", {}, 'print(inject("missing.json"))\n', "inject: source is not readable")
    vm_error("json malformed", {"bad.json": '{"x":'}, 'print(inject("bad.json"))\n', "inject:")
    vm_error("json directory", {}, 'print(inject("."))\n', "inject: source is not readable")
    vm_error("json read limit", {"big.json": "[" + ",".join(["1"] * 64) + "]"},
             'print(inject("big.json"))\n', "exceeds the read limit", {"NIFT_READ_LIMIT": "8"})
    # A non-JSON source over the 64 KiB snapshot cap is a clear limit, not a
    # partial evaluation.
    with tempfile.TemporaryDirectory(prefix="r4-cap-") as td:
        root = Path(td)
        (root / "large.f").write_text("1 + " * 20000 + "1\n", encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("large.f"))\n')
        check("json non-JSON snapshot cap", proc.returncode != 0 and "evaluation snapshot" in proc.stderr,
              (proc.returncode, proc.stderr))
        check("json non-JSON snapshot cap vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows), rows)

    # The fs-root case above uses a placeholder; rerun it with the real root.
    with tempfile.TemporaryDirectory(prefix="r4-root-") as td:
        base = Path(td)
        root = base / "root"
        root.mkdir()
        (root / "inside.json").write_text('{"v":1}', encoding="utf-8")
        (base / "outside.json").write_text('{"v":2}', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("../outside.json"))\n', {"NIFT_FS_ROOT": str(root)})
        check("json fs root real", proc.returncode != 0 and "path escapes configured filesystem root" in proc.stderr
              and vm_only(rows), (proc.returncode, proc.stderr, rows))
        proc, rows, _ = run(nift, root, 'print(inject("inside.json").v)\n', {"NIFT_FS_ROOT": str(root)})
        check("json fs root inside", proc.returncode == 0 and proc.stdout == "1\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))

    # Non-JSON expression injection: literals, locals, parameters, arithmetic,
    # method calls and interpolation.
    parity("expression bindings params locals", {
        "expr.f": 'x * 2 + y * 2 + "abc".length()\n',
    }, 'fn(calc(y)) { x := 3; return inject("expr.f") }\nprint(calc(5))\n')
    parity("expression interpolation quirk", {
        "interp.f": '"$[x]!"\n',
    }, 'x := 10\nprint(inject("interp.f"))\n')

    # Caller functions, lambdas and callables, including a lambda whose body
    # has no static caller in the caller unit (the injection is its only call).
    parity("expression caller named function", {
        "call.f": 'double(7)\n',
    }, 'fn(double(x)) { return x * 2 }\nprint(inject("call.f"))\n')
    parity("expression caller lambda", {
        "call.f": 'f(6)\n',
    }, 'f := (x) => x + 1\nprint(inject("call.f"))\n')
    parity("expression lambda mutates global", {
        "call.f": 'f(2)\n',
    }, 'n := 10\nf := (x) => { n = n + x; return n }\nprint(inject("call.f"))\nprint(n)\n')
    parity("expression shadowed builtin", {
        "call.f": 'copy(5)\n',
    }, 'fn(copy(x)) { return 99 }\nprint(inject("call.f"))\n')

    # Live mutation of caller bindings: scalar/global, aggregate identity,
    # compound/increment and exactly-once side effects.
    parity("expression scalar assignment", {
        "m.f": 'n = n + 1\n',
    }, 'n := 1\nprint(inject("m.f"))\nprint(n)\n')
    parity("expression compound assignment", {
        "c.f": 'n += 4\n',
    }, 'n := 1\nprint(inject("c.f"))\nprint(n)\n')
    parity("expression increment", {
        "i.f": 'n++\n',
    }, 'n := 1\nprint(inject("i.f"))\nprint(n)\n')
    parity("expression aggregate mutation", {
        "a.f": 'xs.push(3)\n',
    }, 'xs := [1, 2]\nprint(inject("a.f"))\nprint(xs.length())\nprint(xs[2])\n')
    parity("expression aggregate identity", {
        "a.f": 'alias.push(9)\n',
    }, 'xs := [1, 2]\nalias := xs\nprint(inject("a.f"))\nprint(xs.length())\n')
    parity("expression side effect order and once", {
        "o.f": 'nxt() + nxt()\n',
    }, 'i := 0\nfn(nxt()) { i = i + 1; return i }\nprint(inject("o.f"))\nprint(i)\n')

    # Child-scope declarations are local and do not leak to the caller.
    with tempfile.TemporaryDirectory(prefix="r4-decl-") as td:
        root = Path(td)
        (root / "d.f").write_text('y := 5\n', encoding="utf-8")
        (root / "s.f").write_text('y := x + 1\ny * 2\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'y := 1\nprint(inject("d.f"))\nprint(y)\n')
        check("expression child declaration", proc.returncode == 0 and proc.stdout == "5\n1\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        check("expression child declaration vm-only", vm_only(rows), rows)
        proc, rows, _ = run(nift, root, 'x := 4\nprint(inject("s.f"))\n')
        check("expression child declaration script", proc.returncode == 0 and proc.stdout == "10\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))

    # Const bindings keep their refusal; a scalar/aggregate identity write is
    # never committed through an injected expression.
    with tempfile.TemporaryDirectory(prefix="r4-const-") as td:
        root = Path(td)
        (root / "c.f").write_text('x = 2\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'const x := 1\nprint(inject("c.f"))\n')
        check("expression const refused", proc.returncode != 0 and
              "cannot assign to const binding: x" in proc.stderr, (proc.returncode, proc.stderr, rows))
        check("expression const vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows), rows)

    # Evaluation order: the path expression runs exactly once.
    with tempfile.TemporaryDirectory(prefix="r4-order-") as td:
        root = Path(td)
        (root / "v.f").write_text('n + 1\n', encoding="utf-8")
        source = (
            'n := 1\n'
            'fn(path()) { print("path"); return "v.f" }\n'
            'print(inject(path()))\n'
            'print(inject(path()))\n'
        )
        proc, rows, _ = run(nift, root, source)
        check("expression evaluation order", proc.returncode == 0 and proc.stdout == "path\n2\npath\n2\n",
              (proc.returncode, proc.stdout, proc.stderr))
        check("expression evaluation order vm-only", vm_only(rows), rows)

    # Nested injection inherits the caller environment and mutations.
    with tempfile.TemporaryDirectory(prefix="r4-nested-") as td:
        root = Path(td)
        (root / "leaf.f").write_text('40 + 2\n', encoding="utf-8")
        (root / "nested.f").write_text('inject("leaf.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("nested.f"))\n')
        check("expression nested inject", proc.returncode == 0 and proc.stdout == "42\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "inner.f").write_text('n = n + 1\n', encoding="utf-8")
        (root / "outer.f").write_text('inject("inner.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'n := 1\nprint(inject("outer.f"))\nprint(n)\n')
        check("expression nested mutation", proc.returncode == 0 and proc.stdout == "2\n2\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "inner_call.f").write_text('f(2)\n', encoding="utf-8")
        (root / "outer_call.f").write_text('inject("inner_call.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'fn(f(x)) { return x * 3 }\nprint(inject("outer_call.f"))\n')
        check("expression nested caller callable", proc.returncode == 0 and proc.stdout == "6\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        for i in range(12):
            (root / f"chain{i}.f").write_text(f'inject("chain{i + 1}.f")\n', encoding="utf-8")
        (root / "chain12.f").write_text("42\n", encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("chain0.f"))\n')
        check("expression recursion limit", proc.returncode != 0 and "evaluation nesting is too deep" in proc.stderr
              and vm_only(rows), (proc.returncode, proc.stderr, rows))

    # A failed evaluation leaves the process clean; the next run still works.
    with tempfile.TemporaryDirectory(prefix="r4-recover-") as td:
        root = Path(td)
        (root / "bad.f").write_text('missing_name\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("bad.f"))\n')
        check("expression failed eval", proc.returncode != 0 and "inject:" in proc.stderr and
              bool(rows) and rows[-1].get("outcome") == "vm-error", (proc.returncode, proc.stderr, rows))
        (root / "good.f").write_text('40 + 2\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("good.f"))\n')
        check("expression failed eval recovery", proc.returncode == 0 and proc.stdout == "42\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))

    # Module and async caller contexts use the same live environment.
    with tempfile.TemporaryDirectory(prefix="r4-context-") as td:
        root = Path(td)
        (root / "expr.f").write_text('x * 3\n', encoding="utf-8")
        (root / "helper.f").write_text('fn(load(x)) { return inject("expr.f") }\nexport(load)\n',
                                       encoding="utf-8")
        proc, rows, _ = run(nift, root, 'import("./helper.f")\nx := 4\nprint(load(2))\n')
        check("expression module function", proc.returncode == 0 and proc.stdout == "6\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "badinit.f").write_text('inject("expr.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'import("./badinit.f")\n')
        check("expression module init restricted", proc.returncode != 0 and
              ("module-host-op" in proc.stderr or "host operation" in proc.stderr),
              (proc.returncode, proc.stderr, rows))
        (root / "a.f").write_text('x + 1\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'fn[async](work(x)) { return inject("a.f") }\nprint(await work(4))\n')
        check("expression async context", proc.returncode == 0 and proc.stdout == "5\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))

    # args/cmd are untranslatable invocation names: their presence must not
    # break unrelated JSON or expression injection, but a direct reference is a
    # targeted refusal (never a synthetic declaration/unresolved-name).
    with tempfile.TemporaryDirectory(prefix="r4-args-") as td:
        root = Path(td)
        (root / "data.json").write_text('{"v": 7}', encoding="utf-8")
        (root / "interp.f").write_text('"$[s]!"\n', encoding="utf-8")
        (root / "uses_args.f").write_text("args\n", encoding="utf-8")
        source = (
            'a := inject("data.json")\nprint(a.v)\n'
            'print(cmd != "")\nprint(args.length() >= 0)\n'
            's := 9\nprint(inject("interp.f"))\nprint(args.length() >= 0)\n'
        )
        proc, rows, _ = run(nift, root, source)
        check("args cmd unrelated injection", proc.returncode == 0 and proc.stdout == "7\ntrue\ntrue\n9!\ntrue\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        check("args cmd unrelated injection vm-only", vm_only(rows), rows)
        proc, rows, _ = run(nift, root, 'print(inject("uses_args.f"))\n')
        check("args reference targeted", proc.returncode != 0 and
              "binding 'args' is not available to an injected expression" in proc.stderr and
              "unresolved-name" not in proc.stderr,
              (proc.returncode, proc.stderr, rows))
        check("args reference vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error", rows)

    # A caller callable or function shadows a same-named built-in/native, and
    # nested/deeper evaluation still resolves the caller's callable rather than
    # falling through to a Host operation.
    with tempfile.TemporaryDirectory(prefix="r4-shadow-") as td:
        root = Path(td)
        (root / "copyref.f").write_text("copy(5)\n", encoding="utf-8")
        proc, rows, _ = run(nift, root, 'fn(copy(x)) { return 99 }\nprint(inject("copyref.f"))\n')
        check("shadowed builtin callable", proc.returncode == 0 and proc.stdout == "99\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "data.txt").write_text("hello", encoding="utf-8")
        (root / "native.f").write_text('native::open("data.txt")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'fn(open(x)) { return "user" }\nprint(inject("native.f"))\n')
        check("native qualified callable", proc.returncode == 0 and proc.stdout == "hello\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "secret.json").write_text('{"secret": 1}', encoding="utf-8")
        (root / "nested_inject.f").write_text('inject("secret.json")\n', encoding="utf-8")
        proc, rows, trace = run(nift, root,
            'fn(inject(p)) { return 99 }\nprint(native::inject("nested_inject.f"))\n', trace=True)
        reads = [json.loads(line).get("arg") for line in trace.splitlines() if line.strip()]
        check("shadowed inject calls caller function", proc.returncode == 0 and proc.stdout == "99\n" and
              not any((arg or "").endswith("secret.json") for arg in reads),
              (proc.returncode, proc.stdout, proc.stderr, reads))
        check("shadowed inject calls caller function vm-only", vm_only(rows), rows)
        (root / "handleref.f").write_text("h\n", encoding="utf-8")
        proc, rows, _ = run(nift, root,
            'h := file("secret.json")\nprint(inject("handleref.f"))\n')
        check("caller handle refused", proc.returncode != 0 and
              "binding 'h' is not available to an injected expression" in proc.stderr,
              (proc.returncode, proc.stderr, rows))
        (root / "opaque.f").write_text('file("secret.json")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("opaque.f"))\n')
        check("injected handle result refused", proc.returncode != 0 and
              "opaque runtime value is not serializable" in proc.stderr, (proc.returncode, proc.stderr, rows))
        (root / "nested_copy.f").write_text('inject("inner_copy.f")\n', encoding="utf-8")
        (root / "inner_copy.f").write_text("copy(5)\n", encoding="utf-8")
        proc, rows, _ = run(nift, root,
            'fn(copy(x)) { return "user" }\nprint(inject("nested_copy.f"))\n')
        check("nested caller callable", proc.returncode == 0 and proc.stdout == "user\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "deep_copy_outer.f").write_text('inject("deep_copy_mid.f")\n', encoding="utf-8")
        (root / "deep_copy_mid.f").write_text('inject("inner_copy.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root,
            'fn(copy(x)) { return "user" }\nprint(inject("deep_copy_outer.f"))\n')
        check("deeper caller callable", proc.returncode == 0 and proc.stdout == "user\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "deep_inject_outer.f").write_text('native::inject("deep_inject_mid.f")\n', encoding="utf-8")
        (root / "deep_inject_mid.f").write_text('native::inject("nested_inject.f")\n', encoding="utf-8")
        proc, rows, trace = run(nift, root,
            'fn(inject(p)) { return 99 }\nprint(native::inject("deep_inject_outer.f"))\n', trace=True)
        reads = [json.loads(line).get("arg") for line in trace.splitlines() if line.strip()]
        check("deeper caller inject callable", proc.returncode == 0 and proc.stdout == "99\n" and
              not any((arg or "").endswith("secret.json") for arg in reads),
              (proc.returncode, proc.stdout, proc.stderr, reads))
        check("deeper caller inject callable vm-only", vm_only(rows), rows)

    # Host reads and filesystem path policy still apply to an injected source.
    with tempfile.TemporaryDirectory(prefix="r4-host-") as td:
        base = Path(td)
        root = base / "root"
        root.mkdir()
        (root / "data.txt").write_text("hello", encoding="utf-8")
        (base / "outside.txt").write_text("outside", encoding="utf-8")
        (root / "open.f").write_text('open("data.txt")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("open.f"))\n', {"NIFT_FS_ROOT": str(root)})
        check("expression host read", proc.returncode == 0 and proc.stdout == "hello\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "escape.f").write_text('open("../outside.txt")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("escape.f"))\n', {"NIFT_FS_ROOT": str(root)})
        check("expression host path policy", proc.returncode != 0 and
              "path escapes configured filesystem root" in proc.stderr and vm_only(rows),
              (proc.returncode, proc.stderr, rows))

    # Same-named bindings must keep their lexical identity: a parameter/local
    # whose register number coincides with a top-level binding is not that
    # global. Writes stay on the visible binding and cannot bypass const.
    parity("expression same-name param and global", {
        "e.f": 'x + y\n',
    }, 'x := 100\nfn(f(y, x)) { return inject("e.f") }\nprint(f(2, 5))\nprint(x)\n')
    parity("expression same-name locals", {
        "e.f": 'x\n',
    }, 'x := 100\nfn(zero()) { x := 5; return inject("e.f") }\n'
       'fn(two(a, b)) { x := 9; return inject("e.f") }\n'
       'print(zero())\nprint(two(1, 2))\nprint(x)\n')
    parity("expression same-name block and loop", {
        "e.f": 'x\n',
    }, 'x := 100\nfn(blk()) { if (true) { x := 5; return inject("e.f") } }\n'
       'fn(iterate()) { for (i : [0]) { x := 7; return inject("e.f") } }\n'
       'print(blk())\nprint(iterate())\nprint(x)\n')
    parity("expression const shadowed by parameter", {
        "m.f": 'x = 9\n',
    }, 'const x := 1\nfn(f(y, x)) { print(inject("m.f")); print(x); return x }\n'
       'print(f(0, 5))\nprint(x)\n')
    with tempfile.TemporaryDirectory(prefix="r4-const-param-") as td:
        root = Path(td)
        (root / "m.f").write_text('xs = [9]\nxs.length()\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'const xs := [1, 2, 3]\n'
              'fn(f(y, xs)) { print(inject("m.f")); return xs.length() }\n'
              'print(f(0, [5]))\nprint(xs.length())\n')
        check("expression const aggregate shadowed by parameter", proc.returncode == 0 and
              proc.stdout == "1\n1\n3\n" and vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))
    vm_error("expression const scalar rebind refused", {"c.f": "x = 2\n"},
             'const x := 1\nprint(inject("c.f"))\n', "cannot assign to const binding")
    vm_error("expression const aggregate rebind refused", {"c.f": "xs = [9]\n"},
             'const xs := [1]\nprint(inject("c.f"))\n', "declare-const")
    with tempfile.TemporaryDirectory(prefix="r4-const-agg-") as td:
        root = Path(td)
        (root / "a.f").write_text('xs.push(2)\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'const xs := [1]\nprint(inject("a.f"))\nprint(xs.length())\n')
        check("expression const aggregate element mutation", proc.returncode == 0 and
              proc.stdout == "2\n2\n" and vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))

    # A lambda containing inject makes the enclosing lexical bindings available
    # through closure cells, including nested lambdas.
    parity("expression injection in lambda reads capture", {
        "ln.f": 'n + 1\n',
    }, 'fn(g()) { n := 7; f := () => inject("ln.f"); return f() }\nprint(g())\n')
    parity("expression injection in lambda mutates capture", {
        "ln.f": 'n = n + 1\n',
    }, 'fn(g()) { n := 7; f := () => inject("ln.f"); print(f()); return n }\nprint(g())\n')
    parity("expression injection in nested lambda", {
        "ln.f": 'n + 1\n',
    }, 'fn(g()) { n := 3; f := () => { h := () => inject("ln.f"); return h() }; return f() }\n'
       'print(g())\n')

    # Callables created by the injected child cannot escape: their Proto belongs
    # to the child Program and would dangle after the injection finishes.
    vm_error("expression callable result refused", {"mk.f": '(x) => x + 1\n'},
             'f := inject("mk.f")\n', "callable values are not serializable")
    vm_error("expression callable commit refused", {"mk.f": 'f = (x) => x + 1\n'},
             'f := (x) => x\nprint(inject("mk.f"))\n', "callable values are not serializable")

    # Caller-owned callables nested in caller aggregates remain ordinary values:
    # the barrier only rejects callables created by the injected child.
    parity("expression caller-owned callable in aggregate", {
        "a.f": 'fns.length()\n',
    }, 'fns := [(x) => x + 1]\nprint(inject("a.f"))\n')
    with tempfile.TemporaryDirectory(prefix="r4-caller-callable-") as td:
        root = Path(td)
        (root / "a.f").write_text('fns\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'fns := [(x) => x + 1]\nprint(inject("a.f").length())\n')
        check("expression caller-owned callable aggregate result", proc.returncode == 0 and
              proc.stdout == "1\n" and vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))

    # Staged adoption: a child-local empty container may be stored first, but
    # adoption taints it and its descendants, so a later fill with a child
    # callable is refused before that fill.
    vm_error("expression staged adoption direct",
             {"stage.f": 'L := []\nA.push(L)\nL.push((x) => x + 100)\n0\n'},
             'const A := []\nprint(inject("stage.f"))\n', "injected callable cannot escape")
    vm_error("expression staged adoption helper",
             {"stage.f": 'L := []\nadopt(L)\nL.push((x) => x + 100)\n0\n'},
             'const A := []\nfn(adopt(v)) { A.push(v); return 0 }\nprint(inject("stage.f"))\n',
             "injected callable cannot escape")
    vm_error("expression staged adoption lambda",
             {"stage.f": 'f := () => { L := []; A.push(L); L.push((x) => x + 100); return 0 }\nf()\n'},
             'const A := []\nprint(inject("stage.f"))\n', "injected callable cannot escape")
    with tempfile.TemporaryDirectory(prefix="r4-staged-nested-inject-") as td:
        root = Path(td)
        (root / "inner.f").write_text('L := []\nA.push(L)\nL.push((x) => x + 100)\n0\n', encoding="utf-8")
        (root / "outer.f").write_text('inject("inner.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'const A := []\nprint(inject("outer.f"))\n')
        check("expression staged adoption nested inject", proc.returncode != 0 and
              "injected callable cannot escape" in proc.stderr and vm_only(rows),
              (proc.returncode, proc.stderr, rows))
    vm_error("expression staged adoption nested containers",
             {"stage.f": 'L := []\nK := [L]\nA.push(K)\nL.push((x) => x + 100)\n0\n'},
             'const A := []\nprint(inject("stage.f"))\n', "injected callable cannot escape")
    vm_error("expression staged adoption nested arrays",
             {"stage.f": 'L := []\nA.push([L])\nL.push((x) => x + 100)\n0\n'},
             'const A := []\nprint(inject("stage.f"))\n', "injected callable cannot escape")
    vm_error("expression staged adoption map",
             {"stage.f": 'M := map()\nA.push(M)\nM.set("k", (x) => x + 100)\n0\n'},
             'const A := []\nprint(inject("stage.f"))\n', "injected callable cannot escape")
    vm_error("expression staged adoption object",
             {"stage.f": 'O := {"a": []}\nA.push(O)\nO["a"] = [(x) => x + 100]\n0\n'},
             'const A := []\nprint(inject("stage.f"))\n', "injected callable cannot escape")

    # Containment has no depth cutoff: deeply nested child callables are still
    # found before a store, result, or commit.
    with tempfile.TemporaryDirectory(prefix="r4-deep-guard-") as td:
        root = Path(td)
        prelude = ('m := map()\n'
                   'fn(wrap(f, n)) { a := [f]; i := 1; while (i < n) { a = [a]; i += 1 }; return a }\n'
                   'fn(put(k)) { m.set("k", k); return 0 }\n')
        (root / "deep.f").write_text('f := (x) => x + 1\nw := wrap(f, 200)\nput(w)\n0\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, prelude + 'print(inject("deep.f"))\n')
        check("expression deep child callable store refused", proc.returncode != 0 and
              "injected callable cannot escape" in proc.stderr and vm_only(rows),
              (proc.returncode, proc.stderr, rows))
        (root / "deep_result.f").write_text('wrap((x) => x + 1, 200)\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, prelude + 'print(inject("deep_result.f"))\n')
        check("expression deep child callable result refused", proc.returncode != 0 and
              bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows),
              (proc.returncode, proc.stderr, rows))

    # Child-local map/stack callables are usable inside the child unit.
    with tempfile.TemporaryDirectory(prefix="r4-child-container-") as td:
        root = Path(td)
        (root / "map.f").write_text('m := map()\nm.set("k", (x) => x + 10)\nf := m.get("k")\nf(41)\n',
                                    encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("map.f"))\n')
        check("expression child-local map callable", proc.returncode == 0 and proc.stdout == "51\n" and
              vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "stack.f").write_text('s := stack()\ns.push((x) => x + 10)\nf := s.top()\nf(41)\n',
                                      encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("stack.f"))\n')
        check("expression child-local stack callable", proc.returncode == 0 and proc.stdout == "51\n" and
              vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))

    # A declaration-led injected script still scans the whole token: a visible
    # opaque shadow named inject/copy is refused before evaluation, never
    # falling through to the Host inject read or builtin copy.
    with tempfile.TemporaryDirectory(prefix="r4-decl-shadow-") as td:
        root = Path(td)
        (root / "secret.json").write_text('{"secret": 1}', encoding="utf-8")
        (root / "d.f").write_text('x := 1\ninject("secret.json")\n', encoding="utf-8")
        proc, rows, trace = run(nift, root,
            'inject := map()\nprint(native::inject("d.f"))\n', trace=True)
        reads = [json.loads(line).get("arg") for line in trace.splitlines() if line.strip()]
        check("expression declaration-led shadowed inject", proc.returncode != 0 and
              "binding 'inject' is not available" in proc.stderr and
              not any((arg or "").endswith("secret.json") for arg in reads),
              (proc.returncode, proc.stderr, reads))
        (root / "c.f").write_text('x := 1\ncopy(5)\n', encoding="utf-8")
        proc, rows, _ = run(nift, root,
            'copy := map()\nprint(native::inject("c.f"))\n')
        check("expression declaration-led shadowed copy", proc.returncode != 0 and
              "binding 'copy' is not available" in proc.stderr,
              (proc.returncode, proc.stderr, rows))

    # Futures carry their completion payload: a child-created callable in a
    # completed Future result/error is still detected before it can be stored.
    with tempfile.TemporaryDirectory(prefix="r4-future-") as td:
        root = Path(td)
        prelude = 'fn[async](af(g)) { return g }\nconst A := []\n'
        (root / "fut.f").write_text('f := af((x) => x + 1)\nawait f\nA.push(f)\n0\n',
                                     encoding="utf-8")
        proc, rows, _ = run(nift, root, prelude + 'print(inject("fut.f"))\n')
        check("expression future child callable refused", proc.returncode != 0 and
              "injected callable cannot escape" in proc.stderr and vm_only(rows),
              (proc.returncode, proc.stderr, rows))
        (root / "fut_nested.f").write_text('f := af((x) => [(x) => x + 1])\nawait f\nA.push(f)\n0\n',
                                           encoding="utf-8")
        proc, rows, _ = run(nift, root, prelude + 'print(inject("fut_nested.f"))\n')
        check("expression future nested child callable refused", proc.returncode != 0 and
              "injected callable cannot escape" in proc.stderr and vm_only(rows),
              (proc.returncode, proc.stderr, rows))

    # Keyed mutation guards the key as well as the value. A child-created
    # callable key passed through a caller helper into a caller-owned map is
    # refused before map.set; a caller-owned callable key remains allowed.
    vm_error("expression child callable map key refused",
             {"key.f": 'put((x) => x + 1)\n0\n'},
             'm := map()\nfn(put(k)) { m.set(k, 1); return m.size() }\nprint(inject("key.f"))\n',
             "injected callable cannot escape")
    with tempfile.TemporaryDirectory(prefix="r4-caller-key-") as td:
        root = Path(td)
        (root / "key.f").write_text('put(g)\n0\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'm := map()\ng := (x) => x + 1\n'
              'fn(put(k)) { m.set(k, 1); return m.size() }\n'
              'print(inject("key.f"))\nprint(m.size())\n')
        check("expression caller-owned callable map key", proc.returncode == 0 and
              proc.stdout == "0\n1\n" and vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))

    # A visible opaque binding is excluded from the live commit descriptor but
    # does not break an unrelated injection. Referencing it by name still fails.
    with tempfile.TemporaryDirectory(prefix="r4-opaque-") as td:
        root = Path(td)
        (root / "e.f").write_text('1 + 1\n', encoding="utf-8")
        (root / "use_m.f").write_text('m\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'm := map()\ns := set()\nst := stack()\n'
              'h := file("e.f")\nprint(inject("e.f"))\n'
              'print(m.size())\nprint(s.size())\nprint(st.size())\n')
        check("expression unrelated with opaque bindings", proc.returncode == 0 and
              proc.stdout == "2\n0\n0\n0\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        proc, rows, _ = run(nift, root, 'm := map()\nprint(inject("use_m.f"))\n')
        check("expression opaque reference targeted", proc.returncode != 0 and
              "binding 'm' is not available to an injected expression" in proc.stderr,
              (proc.returncode, proc.stderr, rows))

    # Child-local callables may be stored and called inside the child unit.
    with tempfile.TemporaryDirectory(prefix="r4-child-local-") as td:
        root = Path(td)
        (root / "local.f").write_text('a := []\na.push((x) => x + 10)\nf := a[0]\nf(41)\n',
                                      encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("local.f"))\n')
        check("expression child-local callable", proc.returncode == 0 and proc.stdout == "51\n" and
              vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))
        (root / "local-index.f").write_text('a := [0]\na[0] = (x) => x + 10\nf := a[0]\nf(31)\n',
                                            encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("local-index.f"))\n')
        check("expression child-local indexed callable", proc.returncode == 0 and proc.stdout == "41\n" and
              vm_only(rows), (proc.returncode, proc.stdout, proc.stderr, rows))

    # A child-created callable cannot become reachable from caller-owned state,
    # including const aggregates, closure-captured arrays, nested containers,
    # or a commit value. The store barrier runs before the mutation.
    vm_error("expression child callable into const aggregate refused",
             {"push0.f": 'arr.push((x) => x + 1)\n0\n'},
             'const arr := []\nprint(inject("push0.f"))\n', "injected callable cannot escape")
    vm_error("expression child callable into captured const aggregate refused",
             {"push0.f": 'arr.push((x) => x + 1)\n0\n'},
             'fn(g()) { const arr := []; f := () => inject("push0.f"); return f() }\nprint(g())\n',
             "injected callable cannot escape")
    vm_error("expression child callable into const indexed aggregate refused",
             {"set0.f": 'A[0] = (x) => x + 1\n0\n'},
             'const A := [0]\nprint(inject("set0.f"))\n', "injected callable cannot escape")
    vm_error("expression child callable into nested array refused",
             {"nested.f": 'arr.push([(x) => x + 1])\n'},
             'const arr := []\nprint(inject("nested.f"))\n', "injected callable cannot escape")
    vm_error("expression child callable into nested object refused",
             {"nested.f": 'o["a"] = [(x) => x + 1]\n'},
             'const o := {"a": []}\nprint(inject("nested.f"))\n', "injected callable cannot escape")
    vm_error("expression child callable nested result refused",
             {"nested.f": '[(x) => x + 1]\n'},
             'print(inject("nested.f"))\n', "callable values are not serializable")
    vm_error("expression child callable nested commit refused",
             {"nested.f": 'f = [(x) => x + 1]\n'},
             'f := []\nprint(inject("nested.f"))\n', "callable values are not serializable")

    # Over the live bound the read-only snapshot still protects named caller
    # functions/callables, so a shadowed builtin/inject cannot leak through.
    with tempfile.TemporaryDirectory(prefix="r4-bigshadow-") as td:
        root = Path(td)
        prelude = "\n".join(f"v{i} := {i}" for i in range(1100)) + "\n"
        (root / "copy.f").write_text("copy(5)\n", encoding="utf-8")
        proc, rows, _ = run(nift, root, prelude + 'fn(copy(x)) { return 99 }\nprint(inject("copy.f"))\n')
        check("large scope shadowed builtin protected", proc.returncode != 0 and
              "binding 'copy' was omitted" in proc.stderr and vm_only(rows),
              (proc.returncode, proc.stderr, rows))
        (root / "secret.json").write_text('{"secret": 1}', encoding="utf-8")
        (root / "nested.f").write_text('inject("secret.json")\n', encoding="utf-8")
        proc, rows, trace = run(nift, root, prelude +
              'fn(inject(p)) { return 99 }\nprint(native::inject("nested.f"))\n', trace=True)
        reads = [json.loads(line).get("arg") for line in trace.splitlines() if line.strip()]
        check("large scope shadowed inject protected", proc.returncode != 0 and
              "binding 'inject' was omitted" in proc.stderr and
              not any((arg or "").endswith("secret.json") for arg in reads),
              (proc.returncode, proc.stderr, reads))

    # A symlink to a regular JSON file follows the target, like open/legacy.
    with tempfile.TemporaryDirectory(prefix="r4-link-") as td:
        root = Path(td)
        (root / "target.json").write_text('{"v": 13}', encoding="utf-8")
        try:
            (root / "link.json").symlink_to("target.json")
        except (OSError, NotImplementedError):
            (root / "link.json").write_text('{"v": 13}', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("link.json").v)\n')
        oracle = run_legacy(nift, root, 'print(inject("link.json").v)\n')
        check("symlink inject", (proc.returncode, proc.stdout, proc.stderr) ==
              (oracle.returncode, oracle.stdout, oracle.stderr) == (0, "13\n", ""),
              (proc.returncode, proc.stdout, proc.stderr, oracle.returncode, oracle.stdout, oracle.stderr))
        check("symlink inject vm-only", vm_only(rows), rows)

    # Large caller scopes must not block ordinary JSON injection: the snapshot
    # is built only on the expression branch.
    with tempfile.TemporaryDirectory(prefix="r4-bigenv-") as td:
        root = Path(td)
        (root / "data.json").write_text('{"v": 7}', encoding="utf-8")
        lines = [f"v{i} := {i}" for i in range(4200)]
        lines.append('print(inject("data.json").v)')
        proc, rows, _ = run(nift, root, "\n".join(lines) + "\n")
        check("large environment JSON inject", proc.returncode == 0 and proc.stdout == "7\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        check("large environment JSON inject vm-only", vm_only(rows), rows)

    # A source that cannot be evaluated still fails clearly; a non-JSON scope
    # over the live bound keeps the bounded read-only snapshot contract.
    vm_error("expression malformed source", {"bad.f": "1 +\n"},
             'print(inject("bad.f"))\n', "inject:")
    vm_error("expression compile error wrapped", {"bad.f": '"$[print(99)]"\n'},
             'print(inject("bad.f"))\n', "inject: cannot evaluate injected expression")
    with tempfile.TemporaryDirectory(prefix="r4-bigexpr-") as td:
        root = Path(td)
        (root / "big.f").write_text("1\n", encoding="utf-8")
        lines = [f"v{i} := {i}" for i in range(1100)]
        lines.append('print(inject("big.f"))')
        proc, rows, _ = run(nift, root, "\n".join(lines) + "\n")
        check("large non-JSON scope snapshot fallback", proc.returncode == 0 and proc.stdout == "1\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        check("large non-JSON scope snapshot fallback vm-only", vm_only(rows), rows)

    for failure in failures:
        print("FAIL", failure)
    print(("PASS" if not failures else "FAIL") + f" r4 injection: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
