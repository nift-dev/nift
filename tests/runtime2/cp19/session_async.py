#!/usr/bin/env python3
"""R11 persistent-session async execution across several inputs.

Each case is one interactive stdin stream (one statement per line, as the REPL
reads it). `parity` cases must equal the legacy interpreter; `pinned` cases
cover Runtime 2.0-only cancellation or the corrected first-class async value
and pin their exact output. Every executed statement must be a real VM
execution (never a fallback), and the session must exit normally.
"""
import argparse, json, os, subprocess, sys, tempfile
from pathlib import Path

CASES = [
    ("suspend-resume", "parity", """fn[async](slow()) { sleep(120); return 41 }
p := slow()
print(type(p))
print("mid")
print(await p)
print(p.done())
print(p.status())
exit
"""),
    ("error-recovery", "parity", """fn[async](boom()) { sleep(20); throw error("bad", "user.bad") }
q := boom()
print("spawned")
try { print(await q) } catch(e) { print(e.code) }
print("still here")
exit
"""),
    ("task-snapshot", "parity", """x := 1
fn[async](work()) { x = x + 1; return x }
p := work()
print("main " + x)
print(await p)
print("after " + x)
exit
"""),
    ("fire-and-forget", "parity", """fn[async](later()) { sleep(60); print("task done") }
p := later()
print("main done")
exit
"""),
    ("nested-composition", "parity", """fn[async](leaf(x)) { sleep(10); return x + 1 }
fn[async](parent(x)) { p := leaf(x); q := leaf(x + 1); return (await p) + (await q) }
r := parent(10)
print(await r)
exit
"""),
    ("nested-task-snapshot", "parity", """x := 1
fn[async](child()) { x = x + 10; return x }
fn[async](parent()) { p := child(); y := x; x = x + 1; return [y, await p, x] }
p := parent()
print((await p).stringify())
print("main " + x)
exit
"""),
    ("high-slot-read", "parity", """a := 1
b := 2
c := 3
d := 4
e := 5
f := 6
g := 7
h := 8
i := 9
j := 10
k := 11
l := 12
m := 13
n := 14
o := 15
p1 := 16
q := 17
r := 18
s := 19
t := 20
u := 21
v1 := 22
w := 23
x := 10
fn[async](read_x()) { return x }
p := read_x()
print("main " + x)
print(await p)
exit
"""),
    ("high-slot-write", "parity", """a := 1
b := 2
c := 3
d := 4
e := 5
f := 6
g := 7
h := 8
i := 9
j := 10
k := 11
l := 12
m := 13
n := 14
x := 10
fn[async](bump_x()) { x = x + 1; return x }
p := bump_x()
print("before " + x)
print(await p)
print("after " + x)
exit
"""),
    ("high-slot-fire-and-forget", "parity", """a := 1
b := 2
c := 3
d := 4
e := 5
f := 6
g := 7
h := 8
i := 9
j := 10
k := 11
l := 12
m := 13
n := 14
x := 99
fn[async](later()) { sleep(40); print("task x=" + x) }
p := later()
print("main x=" + x)
exit
"""),
    ("named-value", "pinned", """fn[async](add(a, b)) { return a + b }
g := add
p := g(1, 2)
print(type(p))
print(await p)
exit
""", "future\n3\n", 0),
    ("cancel-across-inputs", "pinned", """fn[async](slow()) { sleep(400); return 1 }
p := slow()
cancel(p)
try { print(await p) } catch(e) { print(e.code) }
print(p.done())
exit
""", "runtime.cancelled\nnull\ntrue\n", 0),
    ("cleanup-at-exit", "pinned", """fn[async](a()) { sleep(40); print("a done") }
fn[async](b()) { sleep(20); print("b done") }
p := a()
q := b()
print("main")
exit
""", "main\nb done\na done\n", 0),
    ("local-handle", "parity", """fn[async](w()) { f := file("p"); f.open("r"); x := f.read_line(); f.close(); return x }
p := w()
print(await p)
exit
"""),
    ("local-handle-error", "pinned", """fn[async](w()) { f := file("p"); f.open("r"); throw error("bad") }
p := w()
try { await p } catch(e) { print(e.message) }
print("after")
exit
""", "bad\nnull\nafter\n", 0),
]


def run(binary, text, directory, vm):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    env.update(HOME=str(directory), LANG="C", LC_ALL="C", TZ="UTC", NIFT_PREVALIDATE="off",
               NIFT_VM=vm, NIFT_VM_STATS=str(Path(directory) / "stats.jsonl"))
    p = subprocess.run([binary, "-i"], input=text, text=True, cwd=directory, env=env,
                       capture_output=True, timeout=120)
    stats = Path(directory) / "stats.jsonl"
    rows = [json.loads(line) for line in stats.read_text().splitlines() if line.strip()] if stats.exists() else []
    return p, rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    a = ap.parse_args()
    binary = str(Path(a.nift).resolve())
    failures = 0
    with tempfile.TemporaryDirectory(prefix="session-async-") as td:
        root = Path(td)
        for case in CASES:
            name, kind, text = case[:3]
            d = root / name
            d.mkdir()
            (d / "p").write_text("one\n")
            vm, rows = run(binary, text, d, "require")
            if not rows or not all(r.get("outcome") in ("vm", "vm-error") and r.get("vm_executions") == 1
                                   and r.get("legacy_executions") == 0 for r in rows):
                failures += 1
                print(f"FAIL {name}: not a real VM session ({rows})")
                continue
            if kind == "parity":
                d2 = root / (name + "-legacy")
                d2.mkdir()
                (d2 / "p").write_text("one\n")
                legacy, _ = run(binary, text, d2, "0")
                want = (legacy.stdout, legacy.returncode)
                label = "legacy parity"
            else:
                want = (case[3], case[4])
                label = "pinned result"
            got = (vm.stdout, vm.returncode)
            if got != want:
                failures += 1
                print(f"FAIL {name} ({label}): got {got!r} want {want!r}; stderr={vm.stderr!r}")
            else:
                print(f"PASS {name} ({label}): {len(rows)} VM inputs")
    print(("FAIL" if failures else "PASS") + f" session async: {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
