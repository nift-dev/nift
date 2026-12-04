#!/usr/bin/env python3
"""R4 general injection: JSON and bounded non-JSON expression injection.

JSON objects/arrays/scalars read through the Host layer, literal/computed
paths, functions/loops/modules/sessions, process/filesystem-produced files,
read limits, fs-root policy, dependency tracing, shadowing and native::.

A non-JSON source (or a top-level JSON string) is evaluated as one expression
on the Runtime 2.0 VM against a literal snapshot of the caller's visible
bindings. Declarations, assignment/mutating methods and host operations other
than nested inject() are refused: a snapshot cannot write the caller's
bindings, and the evaluator is not a second I/O entry point.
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

    # Nested injection and the bounded recursion limit.
    with tempfile.TemporaryDirectory(prefix="r4-nested-") as td:
        root = Path(td)
        (root / "leaf.f").write_text('40 + 2\n', encoding="utf-8")
        (root / "nested.f").write_text('inject("leaf.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("nested.f"))\n')
        check("expression nested inject", proc.returncode == 0 and proc.stdout == "42\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        for i in range(12):
            (root / f"chain{i}.f").write_text(f'inject("chain{i + 1}.f")\n', encoding="utf-8")
        (root / "chain12.f").write_text("42\n", encoding="utf-8")
        proc, rows, _ = run(nift, root, 'print(inject("chain0.f"))\n')
        check("expression recursion limit", proc.returncode != 0 and "evaluation nesting is too deep" in proc.stderr
              and vm_only(rows), (proc.returncode, proc.stderr, rows))

    # args/cmd are untranslatable snapshot names: their presence must not break
    # unrelated JSON or expression injection, but a direct reference is a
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
              "the script invocation binding is not available" in proc.stderr and "unresolved-name" not in proc.stderr,
              (proc.returncode, proc.stderr, rows))
        check("args reference vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error", rows)

    # A caller callable that shadows a built-in must not leak through to the
    # built-in, and a caller function named inject must not enable a nested Host
    # read from inside an injected expression.
    with tempfile.TemporaryDirectory(prefix="r4-shadow-") as td:
        root = Path(td)
        (root / "copyref.f").write_text("copy(5)\n", encoding="utf-8")
        proc, rows, _ = run(nift, root, 'fn(copy(x)) { return 99 }\nprint(inject("copyref.f"))\n')
        check("shadowed builtin callable refused", proc.returncode != 0 and
              "binding 'copy' was omitted" in proc.stderr, (proc.returncode, proc.stderr, rows))
        check("shadowed builtin callable vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error", rows)
        (root / "secret.json").write_text('{"secret": 1}', encoding="utf-8")
        (root / "nested_inject.f").write_text('inject("secret.json")\n', encoding="utf-8")
        proc, rows, trace = run(nift, root,
            'fn(inject(p)) { return 99 }\nprint(native::inject("nested_inject.f"))\n', trace=True)
        reads = [json.loads(line).get("arg") for line in trace.splitlines() if line.strip()]
        check("shadowed inject no nested host read", proc.returncode != 0 and
              "binding 'inject' was omitted" in proc.stderr and
              not any((arg or "").endswith("secret.json") for arg in reads),
              (proc.returncode, proc.stderr, reads))
        check("shadowed inject vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error", rows)
        (root / "handleref.f").write_text("h\n", encoding="utf-8")
        proc, rows, _ = run(nift, root,
            'h := file("secret.json")\nprint(inject("handleref.f"))\n')
        check("caller handle refused", proc.returncode != 0 and "binding 'h' was omitted" in proc.stderr,
              (proc.returncode, proc.stderr, rows))
        # Nested and deeper evaluations inherit the protection list.
        (root / "nested_copy.f").write_text('inject("inner_copy.f")\n', encoding="utf-8")
        (root / "inner_copy.f").write_text("copy(5)\n", encoding="utf-8")
        proc, rows, _ = run(nift, root,
            'fn(copy(x)) { return "user" }\nprint(inject("nested_copy.f"))\n')
        check("nested shadowed callable refused", proc.returncode != 0 and
              "binding 'copy' was omitted" in proc.stderr, (proc.returncode, proc.stderr, rows))
        check("nested shadowed callable vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error", rows)
        (root / "deep_copy_outer.f").write_text('inject("deep_copy_mid.f")\n', encoding="utf-8")
        (root / "deep_copy_mid.f").write_text('inject("inner_copy.f")\n', encoding="utf-8")
        proc, rows, _ = run(nift, root,
            'fn(copy(x)) { return "user" }\nprint(inject("deep_copy_outer.f"))\n')
        check("deeper shadowed callable refused", proc.returncode != 0 and
              "binding 'copy' was omitted" in proc.stderr, (proc.returncode, proc.stderr, rows))
        (root / "deep_inject_outer.f").write_text('native::inject("deep_inject_mid.f")\n', encoding="utf-8")
        (root / "deep_inject_mid.f").write_text('native::inject("nested_inject.f")\n', encoding="utf-8")
        proc, rows, trace = run(nift, root,
            'fn(inject(p)) { return 99 }\nprint(native::inject("deep_inject_outer.f"))\n', trace=True)
        reads = [json.loads(line).get("arg") for line in trace.splitlines() if line.strip()]
        check("deeper shadowed inject no secret read", proc.returncode != 0 and
              "binding 'inject' was omitted" in proc.stderr and
              not any((arg or "").endswith("secret.json") for arg in reads),
              (proc.returncode, proc.stderr, reads))
        check("deeper shadowed inject vm-error", bool(rows) and rows[-1].get("outcome") == "vm-error", rows)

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

    # Unsupported expression cases are refused, never evaluated with a lost
    # mutation or the wrong scope.
    vm_error("expression mutation refused", {"m.f": "n = n + 1\n"},
             'n := 1\nprint(inject("m.f"))\n', "declaration or mutation in an injected expression is not supported")
    vm_error("expression declaration refused", {"d.f": "y := 5\n"},
             'print(inject("d.f"))\n', "declaration or mutation in an injected expression is not supported")
    vm_error("expression caller function refused", {"f.f": "f()\n"},
             'fn(f()) { return 7 }\nprint(inject("f.f"))\n', "binding 'f' was omitted")
    vm_error("expression host operation refused", {"open.f": 'open("case.f")\n'},
             'print(inject("open.f"))\n', "host operation")
    vm_error("expression interpolation side effect refused", {"p.f": '"$[print(7)]"\n'},
             'print(inject("p.f"))\n', "inject:")

    for failure in failures:
        print("FAIL", failure)
    print(("PASS" if not failures else "FAIL") + f" r4 injection: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
