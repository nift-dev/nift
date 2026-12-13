#!/usr/bin/env python3
"""R7 + R4 inference residuals: dynamic values in ordinary scripting.

Imprecise values (JSON injection and everything read from it) retain precise
fast paths when the inference proves a kind, and otherwise run the ordinary
operation with a run-time kind check. This suite covers loops, arithmetic,
collection callbacks, nested/computed/chained member and index reads, safe
navigation, function/module/session scopes, mutation/aliasing, heterogeneous
values, invalid run-time kinds and the read budget. Every VM run must report
one VM execution and zero legacy executions.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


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


def run(nift, root, source, env_extra=None, args=("case.f",), stdin_text=None):
    (root / "case.f").write_text(source, encoding="utf-8")
    stats = root / "stats.jsonl"
    stats.unlink(missing_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    env["NIFT_VM"] = "require"
    env["NIFT_VM_STATS"] = str(stats)
    if env_extra:
        env.update(env_extra)
    proc = subprocess.run([str(nift), *args], cwd=root, env=env, input=stdin_text,
                          text=True, capture_output=True, timeout=60)
    return proc, read_stats(stats)


def run_legacy(nift, root, source, env_extra=None, args=("case.f",), stdin_text=None):
    (root / "case.f").write_text(source, encoding="utf-8")
    env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    env["NIFT_VM"] = "0"
    if env_extra:
        env.update(env_extra)
    return subprocess.run([str(nift), *args], cwd=root, env=env, input=stdin_text,
                          text=True, capture_output=True, timeout=60)


def vm_only(rows):
    return bool(rows) and all(r.get("vm_executions") == 1 and r.get("legacy_executions") == 0 for r in rows)


FILES = {
    "nums.json": "[1, 2, 3]",
    "arr.json": '[{"v": 1}, {"v": 2}, {"v": 3}]',
    "data.json": '{"a": 1, "b": [10, 20], "c": {"d": 5}, "n": 2.5}',
    "mix.json": '[1, 2.5, "x", true, null, [3], {"v": 4}]',
    "str.json": '"hello"',
    "bool.json": "true",
    "null.json": "null",
    "number.json": "7",
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", type=Path, required=True)
    a = ap.parse_args()
    nift = a.nift.resolve()
    failures = []

    def check(name, condition, detail=""):
        if not condition:
            failures.append(name + ((": " + str(detail)) if detail else ""))

    def parity(name, source, extra=None):
        with tempfile.TemporaryDirectory(prefix="r7-") as td:
            base = Path(td)
            roots = {"legacy": base / "legacy", "vm": base / "vm"}
            for root in roots.values():
                root.mkdir()
                for rel, text in {**FILES, **(extra or {})}.items():
                    path = root / rel
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(text, encoding="utf-8")
            oracle = run_legacy(nift, roots["legacy"], source)
            proc, rows = run(nift, roots["vm"], source)
            def normalize_paths(text, root):
                for spelling in {str(root), str(root).replace("\\", "/")}:
                    text = text.replace(spelling, "$D")
                return text
            vm_err = normalize_paths(proc.stderr, roots["vm"])
            oracle_err = normalize_paths(oracle.stderr, roots["legacy"])
            check(name, (proc.returncode, proc.stdout, vm_err) ==
                  (oracle.returncode, oracle.stdout, oracle_err),
                  (proc.returncode, proc.stdout, vm_err,
                   oracle.returncode, oracle.stdout, oracle_err))
            check(name + " vm-only", vm_only(rows), rows)

    def vm_error(name, source, diagnostic, env_extra=None, extra=None, stdout=None):
        with tempfile.TemporaryDirectory(prefix="r7-") as td:
            root = Path(td)
            for rel, text in {**FILES, **(extra or {})}.items():
                path = root / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")
            proc, rows = run(nift, root, source, env_extra)
            expected_out = proc.stdout if stdout is None and not proc.stdout else stdout
            check(name, proc.returncode != 0 and proc.stdout == (expected_out or "") and
                  diagnostic in proc.stderr, (proc.returncode, proc.stdout, proc.stderr, rows))
            check(name + " vm-error",
                  bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows), rows)

    def pinned_once(name, source, vm_stdout, legacy_stdout):
        """Intentional exactly-once difference: safe links evaluate the receiver once."""
        with tempfile.TemporaryDirectory(prefix="r7-") as td:
            base = Path(td)
            roots = {"legacy": base / "legacy", "vm": base / "vm"}
            for root in roots.values():
                root.mkdir()
                for rel, text in FILES.items():
                    (root / rel).write_text(text, encoding="utf-8")
            oracle = run_legacy(nift, roots["legacy"], source)
            proc, rows = run(nift, roots["vm"], source)
            check(name, (proc.returncode, proc.stdout) == (0, vm_stdout) and
                  (oracle.returncode, oracle.stdout) == (0, legacy_stdout) and
                  proc.stdout != oracle.stdout,
                  (proc.returncode, proc.stdout, proc.stderr,
                   oracle.returncode, oracle.stdout, oracle.stderr))
            check(name + " vm-only", vm_only(rows), rows)

    # Iteration over injected arrays and objects, nested members and arithmetic.
    parity("for array arithmetic", 'for (x : inject("nums.json")) { print(x + 1) }\n')
    parity("for object elements", 'for (o : inject("arr.json")) { print(o.v * 2) }\n')
    parity("for pair object", 'for ((k, v) : inject("data.json")) { print(k); print(type(v)) }\n')
    parity("nested and computed member/index", '''o := inject("data.json")
print(o.c.d)
print(o["c"]["d"])
print(o.b[o.a])
print(o.n * 2)
''')
    parity("function-returned members", '''fn(load(p)) { return inject(p) }
print(load("data.json").c.d)
print(load("data.json").b[0] + load("data.json").a)
print(load("data.json").c["d"])
''')

    # Collection methods and their callbacks over injected arrays and records.
    parity("collection methods", '''xs := inject("nums.json")
print(xs.filter((x) => x > 1).length())
print(xs.map((x) => x * 2).length())
print(xs.group_by((x) => x % 2).keys().length())
print(xs.sort_by((x) => -x).first())
print(xs.unique().length())
''')
    parity("function-returned collection callbacks", '''fn(load(p)) { return inject(p) }
print(load("arr.json").filter((o) => o.v > 1).length())
print(load("arr.json").map((o) => o.v * 2).length())
print(load("arr.json").sort_by((o) => -o.v).first().v)
''')
    parity("chained computed receiver", '''fn(load(p)) { return inject(p) }
print(load("arr.json").filter((o) => o.v > 1).map((o) => o.v + 1).length())
''')

    # Heterogeneous JSON: every element is dispatched by its reached kind.
    parity("heterogeneous elements", '''for (x : inject("mix.json")) {
  if (type(x) == "int" || type(x) == "float") { print(x * 2) }
  else { print(type(x)) }
}
''')

    # Mutation, aliasing and the loop's entry snapshot.
    parity("mutation and aliasing", '''a := inject("nums.json")
b := a
b.push(4)
print(a.length())
a[0] = 9
print(b[0])
n := 0
for (x : a) { n += 1; if (x == 9) { a.push(5) } }
print(n)
print(a.length())
''')
    parity("dynamic collection mutators", '''a := inject("nums.json")
a.push(4)
print(a.length())
a[1] += 5
print(a[1])
''')
    parity("dynamic element assignment", '''o := inject("data.json")
o["a"] = 9
o["c"]["d"] = 8
print(o.a)
print(o.c.d)
''')

    # Unary and ordering errors use their own legacy categories.
    parity("dynamic unary categories", '''x := inject("str.json")
print(-x)
''')
    parity("dynamic unary plus category", '''x := inject("str.json")
print(+x)
''')
    parity("dynamic ordering category", '''x := inject("str.json")
print(x < 2)
''')

    # Statement-form increment and a loop-updated global are dynamic-aware.
    parity("dynamic increment statement", '''n := inject("number.json")
n++
print(n)
i := 0
while (i < 1) { i += 1; n++ }
print(n)
''')
    # A dynamic %= in loop code validates the reached integer, not the frac bit.
    parity("dynamic modulo assignment in loop", '''x := inject("number.json")
i := 0
while (i < 1) { i += 1; x %= 2 }
print(x)
''')
    # A computed dynamic receiver keeps the ordinary Length opcode.
    parity("computed dynamic receiver length", '''a := inject("nums.json")
print((a + a).length())
''')
    # A dynamic union with a collection keeps the reached-kind error rather than
    # narrowing to a plain dynamic result.
    vm_error("dynamic and collection concatenation",
             'm := map()\nfor (v : [inject("str.json"), m]) { print("x" + v) }\n',
             "string concatenation requires renderable scalar values", stdout="xhello\n")
    vm_error("dynamic and collection computed receiver",
             'm := map()\nfor (v : [inject("str.json"), m]) { print((v + v).length()) }\n',
             "arithmetic operators require numeric operands", stdout="10\n")

    # Safe navigation only short-circuits a null receiver.
    parity("safe member and index", '''o := inject("data.json")
print(o?.c?.d)
print(o?["a"])
xs := inject("nums.json")
print(xs?[0])
''')
    parity("safe navigation through null", '''o := inject("nullobj.json")
print(o?.c?.deep)
''', {"nullobj.json": '{"c": null}'})

    # Safe links evaluate the receiver once (intentional exactly-once difference:
    # legacy re-evaluates the receiver per link).
    pinned_once("safe link receiver exactly once", '''n := 0
fn(get()) { n += 1; print("get"); return {"a": 1, "c": {"d": 2}} }
print(get()?.a)
print(n)
''', "get\n1\n1\n", "get\nget\n1\n2\n")
    pinned_once("safe link chain receiver exactly once", '''n := 0
fn(get()) { n += 1; print("get"); return {"a": 1, "c": {"d": 2}} }
print(get()?.c?.d)
print(n)
''', "get\n2\n1\n", "get\nget\nget\n2\n3\n")

    # A statically null receiver short-circuits ?[ and does not evaluate the key.
    parity("safe index null receiver", '''x := null
print(x?[0])
fn(key()) { print("key"); return 0 }
print(x?[key()])
''')

    pinned_once("safe method chain receiver exactly once", '''n := 0
fn(get()) { n += 1; print("get"); return {"s": "  hi  "} }
print(get()?.s?.trim())
print(n)
''', "get\nhi\n1\n", "get\nget\nget\nhi\n3\n")

    # General safe postfix composition: methods, calls, mixed safe/plain links
    # and computed keys.
    parity("safe member and method chains", '''o := {"a": {"b": 3}, "k": [1, 2, 3], "s": "  x  ", "m": (v) => v + 1}
print(o?.a.b)
print(o?.a?.b)
print(o?.k?.length())
print(o?.s?.trim())
print(o?.k?[0])
print(o?.m(1))
print(o?.a["b"])
print(o?["k"][0])
''')
    parity("safe index method chains", '''a := ["  hi  ", [1, 2]]
i := 0
print(a?[0].trim())
print(a?[1].length())
print(a?[i].to_upper())
print(a?[1][1])
''')
    parity("safe chains through a call result", '''fn(f()) { return {"a": {"b": 7}, "s": " y "} }
print(f()?.a?.b)
print(f()?.s?.trim())
''')
    parity("safe chains in loop", '''xs := [{"a": 1}, null, {"a": 3}]
for (o : xs) { print(o?.a) }
''')
    parity("safe chains in function", '''fn(f(o)) { return o?.a?.b }
print(f({"a": {"b": 9}}))
print(f(null))
''')
    parity("safe chains in module", '''import("./safe_helper.f")
print(load_safe({"a": {"b": 11}}))
print(load_safe(null))
''', {"safe_helper.f": 'fn(load_safe(o)) { return o?.a?.b }\nexport(load_safe)\n'})
    parity("safe null ignores key and args", '''n := null
fn(key()) { print("key"); return 0 }
fn(arg()) { print("arg"); return 1 }
print(n?[key()])
print(n?.m(arg()))
''')

    # A null *link value* after a non-null safe receiver is ordinary null: a
    # following plain link must error, not short-circuit the chain.
    parity("safe link null value plain member", '''o := {"a": null}
print(o?.a.b)
''')
    vm_error("safe link null value length",
             'o := {"a": null}\nprint(o?.a.length())\n',
             "unknown value or malformed expression")
    parity("safe link null value in loop", '''xs := [{"a": null}]
for (o : xs) { print(o?.a.b) }
''')
    parity("safe link null value in function", '''fn(f(o)) { return o?.a.b }
print(f({"a": null}))
''')
    parity("safe link null value in module", '''import("./safe_null_helper.f")
print(load_null({"a": null}))
''', {"safe_null_helper.f": 'fn(load_null(o)) { return o?.a.b }\nexport(load_null)\n'})
    parity("safe collection callbacks", '''a := inject("nums.json")
print(a?.filter((x) => x > 1).length())
print(a?.map((x) => x * 2).length())
o := {"a": [1, 2, 3]}
print(o?.a.filter((x) => x > 1).length())
print(o?.a.map((x) => x + 1).length())
''')

    # A parenthesised group terminates the safe suffix: the inner safe link
    # short-circuits only inside the group, then the outer plain link sees an
    # ordinary null and errors.
    vm_error("grouped safe null value member", 'o := null\nprint((o?.a).b)\n',
             "value has no member: b")
    vm_error("grouped safe null value index", 'a := null\nprint((a?[0]).b)\n',
             "value has no member: b")
    vm_error("grouped safe nested member", 'o := null\nprint(((o?.a).b).c)\n',
             "value has no member: b")
    parity("grouped safe null value length", 'o := null\nprint((o?.a).length())\n')
    vm_error("grouped safe in loop", 'for (o : [null]) { print((o?.a).b) }\n',
             "value has no member: b")
    vm_error("grouped safe in function", 'fn(f(o)) { return (o?.a).b }\nprint(f(null))\n',
             "value has no member: b")
    vm_error("grouped safe in module", 'import("./grouped_helper.f")\nprint(load_grouped(null))\n',
             "value has no member: b", extra={"grouped_helper.f": 'fn(load_grouped(o)) { return (o?.a).b }\nexport(load_grouped)\n'})
    vm_error("grouped safe on injected null", 'o := inject("null.json")\nprint((o?.a).b)\n',
             "value has no member: b")

    # A parenthesised safe callee is an ordinary grouped callable: legacy
    # rejects it and does not evaluate its receiver or arguments.
    parity("grouped safe callee", 'o := null\nprint((o?.m)())\n')
    parity("grouped safe callee with arg", 'o := null\nfn(arg()) { print("arg"); return 1 }\n'
                                           'print((o?.m)(arg()))\n')
    parity("nested grouped safe callee", 'o := null\nprint(((o?.m))())\n')
    parity("effectful grouped safe callee", 'fn(get()) { print("get"); return null }\n'
                                            'fn(arg()) { print("arg"); return 1 }\n'
                                            'print((get()?.m)(arg()))\n')
    parity("grouped safe callee in if", 'o := null\nif (true) { print((o?.m)()) }\n')
    parity("grouped safe callee in loop", 'for (o : [null]) { print((o?.m)()) }\n')
    parity("grouped safe callee in lambda", 'f := (o) => (o?.m)()\nprint(f(null))\n')
    vm_error("grouped safe callee in function", 'fn(f(o)) { return (o?.m)() }\nprint(f(null))\n',
             "unknown value or malformed expression: (o?.m)()")
    vm_error("grouped safe callee in module", 'import("./grouped_call_helper.f")\nprint(bad_call(null))\n',
             "unknown value or malformed expression: (o?.m)()",
             extra={"grouped_call_helper.f": 'fn(bad_call(o)) { return (o?.m)() }\nexport(bad_call)\n'})

    # A statically null Ident still short-circuits a safe member.
    parity("statically null safe member", 'o := null\nprint(o?.a)\nif (true) { print(o?.a) }\n')
    parity("statically null safe member lambda", 'f := (o) => o?.a\nprint(f(null))\n')
    parity("statically null safe member loop", 'for (o : [null]) { print(o?.a) }\n')
    parity("statically null safe member function", 'fn(f(o)) { return o?.a }\nprint(f(null))\n')
    parity("statically null safe member module", 'import("./null_member_helper.f")\nprint(load_member(null))\n',
           {"null_member_helper.f": 'fn(load_member(o)) { return o?.a }\nexport(load_member)\n'})

    # Modules and persistent sessions.
    parity("module dynamic values", '''import("./helper.f")
for (o : load_json("arr.json")) { print(o.v + 1) }
print(load_json("nums.json").filter((x) => x > 1).length())
''', {"helper.f": 'fn(load_json(p)) { return inject(p) }\nexport(load_json)\n'})
    with tempfile.TemporaryDirectory(prefix="r7-session-") as td:
        root = Path(td)
        for rel, text in FILES.items():
            (root / rel).write_text(text, encoding="utf-8")
        proc, rows = run(nift, root, "", args=("-i",),
                         stdin_text='a := inject("nums.json")\nprint(a.map((x) => x + 1).length())\nfor (x : a) { print(x) }\n')
        check("session dynamic values", proc.returncode == 0 and proc.stdout == "3\n1\n2\n3\n",
              (proc.returncode, proc.stdout, proc.stderr, rows))
        check("session dynamic values vm-only", vm_only(rows), rows)
        proc, rows = run(nift, root, "", args=("-i",),
                         stdin_text='x := inject("data.json")\nprint(x.filter((v) => true))\n')
        check("session collection object category",
              "unknown value or malformed expression: x.filter" in proc.stderr and
              bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        proc, rows = run(nift, root, "", args=("-i",),
                         stdin_text='o := {"a": {"b": 4}, "s": " z "}\n'
                                    'print(o?.a?.b)\nprint(o?.s?.trim())\n'
                                    'n := null\nprint(n?.a)\nprint(n?["x"])\n')
        check("session safe chains",
              proc.returncode == 0 and proc.stdout == "4\nz\nnull\nnull\n" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        proc, rows = run(nift, root, "", args=("-i",),
                         stdin_text='o := {"a": null}\nprint(o?.a.b)\n')
        check("session safe null link value errors",
              "value has no member: b" in proc.stderr and
              bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        proc, rows = run(nift, root, "", args=("-i",),
                         stdin_text='o := null\nprint(o?.a)\nq := null\nprint((q?.a).b)\n')
        check("session static-null safe member and grouped error",
              "null\n" in proc.stdout and "value has no member: b" in proc.stderr and
              bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))
        proc, rows = run(nift, root, "", args=("-i",),
                         stdin_text='o := null\nprint((o?.m)())\n')
        check("session grouped safe callee errors",
              "unknown value or malformed expression: (o?.m)()" in proc.stderr and
              bool(rows) and rows[-1].get("outcome") == "vm-error" and vm_only(rows),
              (proc.returncode, proc.stdout, proc.stderr, rows))

    # A file that changes between executions is re-read each time.
    with tempfile.TemporaryDirectory(prefix="r7-change-") as td:
        root = Path(td)
        (root / "counter.json").write_text("[1]", encoding="utf-8")
        source = 'for (x : inject("counter.json")) { print(x * 10) }\n'
        first, rows1 = run(nift, root, source)
        (root / "counter.json").write_text("[2]", encoding="utf-8")
        second, rows2 = run(nift, root, source)
        check("dynamic file changes", (first.returncode, first.stdout) == (0, "10\n") and
              (second.returncode, second.stdout) == (0, "20\n"),
              (first.stdout, first.stderr, second.stdout, second.stderr))
        check("dynamic file changes vm-only", vm_only(rows1) and vm_only(rows2), (rows1, rows2))

    # Invalid reached kinds are ordinary errors, never internal failures or crashes.
    vm_error("arithmetic on a string", 'print(inject("str.json") * 2)\n',
             "arithmetic operators require numeric operands")
    vm_error("collection method on a string", 'print(inject("str.json").filter((x) => true))\n',
             "filter: unsupported for this value")
    # Object/bool/null receivers use legacy's malformed-expression category;
    # string/number use the method's unsupported category.
    parity("collection object category", '''x := inject("data.json")
print(x.filter((v) => true))
''')
    parity("collection bool category", '''x := inject("bool.json")
print(x.map((v) => v))
''')
    parity("collection null category", '''x := inject("null.json")
print(x.sort_by((v) => v))
''')
    parity("collection string category", '''x := inject("str.json")
print(x.group_by((v) => v))
''')
    parity("collection number category", '''x := inject("number.json")
print(x.filter((v) => true))
''')
    vm_error("missing member", 'print(inject("data.json").missing)\n', "has no member 'missing'")
    vm_error("missing index", 'print(inject("nums.json")[9])\n', "out of range")
    vm_error("single loop over object", 'for (x : inject("data.json")) { print(x) }\n',
             "object @for syntax is @for((key, val) : object)")
    vm_error("pair loop over array", 'for ((k, v) : inject("nums.json")) { print(k) }\n',
             "array @for syntax is @for(item : array)")
    vm_error("filter callback result kind", 'print(inject("nums.json").filter((x) => x).length())\n',
             "filter: callback must return bool")
    vm_error("sort_by key kind", 'print(inject("arr.json").sort_by((o) => o).length())\n',
             "sort_by: key must be scalar")
    vm_error("dynamic read limit", 'for (x : inject("big.json")) { print(x) }\n',
             "exceeds the read limit", {"NIFT_READ_LIMIT": "8"},
             {"big.json": "[" + ",".join(["1"] * 64) + "]"})

    for failure in failures:
        print("FAIL", failure)
    print(("PASS" if not failures else "FAIL") + f" r7 dynamic: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
