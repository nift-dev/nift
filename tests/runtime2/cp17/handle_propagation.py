#!/usr/bin/env python3
"""R10 general handle propagation: arguments, returns, captures and stream results.

Ownership contract under test (same isolate, same execution context):
  * Passing a handle to an ordinary user function borrows it. The caller keeps
    its reference; the callee may use it and close it (closing is effective for
    every alias, and close/use-after-close use the handle table's errors).
  * Returning a handle moves a new reference to the caller. The callee's local
    reference dies at return; the caller owns the returned reference.
  * A closure captures the binding cell, so the handle lives as long as the
    closure (or another alias) and is released with the last reference.
  * A stream expression result is an ordinary value: it may be passed to a user
    function, discarded as a statement, or nested through helpers.
  * Error unwinding silently abandons an open file whose last reference died in
    the unwound code, including a handle reached through the last cell/closure
    reference. A surviving alias keeps it usable.
Unsupported (still refused): handles in aggregates, rendering/interpolation,
comparison, native data arguments, any cross-thread/async transfer, and closure
captures inside a persisted session unit (session handles pass as arguments).
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

FILES = {"p": "one\ntwo\n", "tokens": "  alpha\tbravo   "}
MODULE = {"m.nft": 'fn(readit(f)) {\n  return f.read_line()\n}\nexport(readit)\n'}

PARITY = [
    ("helper_arg_read",
     'fn(readit(f)) { return f.read_line() }\n'
     'f := file("p"); f.open("r")\nprint(readit(f))\nf.close()\n', {}),
    ("helper_arg_write",
     'fn(writeit(o)) { o.write("x") }\n'
     'o := ofstream("out"); writeit(o); close(o); print(open("out"))\n', {}),
    ("factory_file_return",
     'fn(make()) { f := file("p"); f.open("r"); return f }\n'
     'f := make(); print(f.read_line()); f.close()\n', {}),
    ("factory_stream_return",
     'fn(make()) { s := ifstream("p"); return s }\n'
     's := make(); print(s.read_line()); close(s)\n', {}),
    ("closure_capture_close",
     'fn(outer()) { f := file("p"); f.open("r"); return () => { x := f.read_line(); f.close(); return x } }\n'
     'g := outer(); print(g())\n', {}),
    ("closure_shared_lifetime",
     'f := file("p"); f.open("r"); g := () => f.read_line()\n'
     'print(g()); print(f.read_line()); f.close()\n', {}),
    ("stream_insert_argument",
     'o := ofstream("out"); fn(take(x)) { return x }; take(o << 1); close(o); print(open("out"))\n', {}),
    ("stream_extract_argument",
     's := ifstream("tokens"); t := ""; fn(take(x)) { return x }; take(s >> t); print(t); close(s)\n', {}),
    ("stream_nested_argument",
     'fn(take(x)) { return x }\nfn(pass(x)) { return take(x) }\n'
     'o := ofstream("out"); pass(o << 1); close(o); print(open("out"))\n', {}),
    ("stream_next_extract",
     's := ifstream("tokens"); t := ""; fn(next(x)) { return x }; next(s) >> t; print(t); close(s)\n', {}),
    ("recursion",
     'fn(readn(f, n)) { if (n == 0) { return f.read_line() }; return readn(f, n - 1) }\n'
     'f := file("p"); f.open("r"); print(readn(f, 1)); f.close()\n', {}),
    ("callable_value_argument",
     'g := (x) => x.read_line()\nf := file("p"); f.open("r"); print(g(f)); f.close()\n', {}),
    ("alias_pass_twice",
     'fn(pair(a, b)) { return a.read_line() + "|" + b.read_line() }\n'
     'f := file("p"); f.open("r"); print(pair(f, f)); f.close()\n', {}),
    ("error_unwind_argument",
     'fn(leak()) { g := file("p"); g.open("r"); return g }\n'
     'fn(work()) { throw error("stop") }\nfn(id(a, b)) { return a }\n'
     'try { x := id(leak(), work()) } catch(e) { print(e.message) }\n', {}),
    ("error_unwind_captured",
     'fn(work()) { f := file("p"); f.open("r"); h := () => f.read_all(); throw error("s") }\n'
     'try { work() } catch(e) { print(e.message) }\n', {}),
    ("error_unwind_then_close",
     'fn(work()) { f := file("p"); f.open("r"); try { throw error("inner") } catch(e) { f.close() }; return 1 }\n'
     'print(work())\n', {}),
    ("module_helper",
     'import("m.nft")\nf := file("p"); f.open("r"); print(readit(f)); f.close()\n', MODULE),
    ("closure_in_array_unwind",
     'fn(work()) { f := file("p"); f.open("r"); h := () => f.read_all(); a := [h]; throw error("s") }\n'
     'try { work() } catch(e) { print(e.message) }\n', {}),
    ("closure_in_object_unwind",
     'fn(work()) { f := file("p"); f.open("r"); h := () => f.read_all(); o := {"h": h}; throw error("s") }\n'
     'try { work() } catch(e) { print(e.message) }\n', {}),
    ("closure_in_collection_unwind",
     'fn(work()) { f := file("p"); f.open("r"); h := () => f.read_all(); m := map(); m.set("h", h); '
     'throw error("s") }\ntry { work() } catch(e) { print(e.message) }\n', {}),
    ("shared_closures_unwind",
     'fn(work()) { a := []\n  if (true) { f := file("p"); f.open("r"); g1 := () => f.read_line(); '
     'g2 := () => f.read_line(); a.push(g1); a.push(g2) }\n  throw error("s") }\n'
     'try { work() } catch(e) { print(e.message) }\nprint("after")\n', {}),
    ("same_closure_twice_unwind",
     'fn(work()) { f := file("p"); f.open("r"); g := () => f.read_line(); a := [g, g]; throw error("s") }\n'
     'try { work() } catch(e) { print(e.message) }\nprint("after")\n', {}),
    ("surviving_shared_alias",
     'fn(work()) { f := file("p"); f.open("r"); g := () => f.read_line()\n'
     '  try { a := [g, g]; throw error("s") } catch(e) { print(e.message) }\n'
     '  print(g()); f.close(); print("done") }\nwork()\n', {}),
    ("reduce_returns_handle",
     'f := file("p"); f.open("r")\na := [1, 2]\n'
     'r := a.reduce((acc, x) => f, f)\nprint(r.read_line())\nr.close()\n', {}),
    ("reduce_handle_seed_scalar",
     'f := file("p"); f.open("r")\na := [1, 2]\n'
     'r := a.reduce((acc, x) => x, f)\nprint(r)\nf.close()\n', {}),
    ("reduce_handle_unwind",
     'fn(work()) { f := file("p"); f.open("r"); a := [1]; '
     'r := a.reduce((acc, x) => f, f); throw error("s") }\n'
     'try { work() } catch(e) { print(e.message) }\nprint("after")\n', {}),
]

SESSION = ('f := file("p"); f.open("r")\n'
           'fn(readit(x)) { return x.read_line() }\n'
           'print(readit(f))\nf.close()\nexit\n')



RUNTIME_GUARDS = [
    ("two_hop_alias",
     'f := file("p"); f.open("r")\nh1 := (x) => f\nh2 := h1\na := [1]\n'
     'r := a.map(h2)\nprint(r[0].read_line())\n'),
    ("aliased_named_function",
     'f := file("p"); f.open("r")\nfn(mk(x)) { return f }\ng := mk\na := [1]\n'
     'r := a.map(g)\nprint(r[0].read_line())\n'),
    ("callback_factory",
     'f := file("p"); f.open("r")\nfn(make_cb()) { return (x) => f }\ncb := make_cb()\n'
     'a := [1]\nr := a.map(cb)\nprint(r[0].read_line())\n'),
    ("higher_order_wrapper",
     'f := file("p"); f.open("r")\nfn(apply(cb, x)) { return cb(x) }\nfn(mk(x)) { return f }\n'
     'a := [1]\nr := a.map((x) => apply(mk, x))\nprint(r[0].read_line())\n'),
    ("callback_from_array",
     'f := file("p"); f.open("r")\ncbs := [(x) => f]\na := [1]\nr := a.map(cbs[0])\n'
     'print(r[0].read_line())\n'),
    ("runtime_computed_callback",
     'f := file("p"); f.open("r")\ncbs := [(x) => f]\ni := 0\ncb := cbs[i]\na := [1]\n'
     'r := a.map(cb)\nprint(r[0].read_line())\n'),
]

# VM-only: repeated caught error unwinds must release every handle-table slot.
REPEATED_UNWIND = (
    'fn(leak()) { g := file("p"); g.open("r"); return g }\n'
    'fn(work()) { throw error("stop") }\n'
    'fn(id(a, b)) { return a }\n'
    'n := 0\nwhile (n < 40) { n = n + 1; try { x := id(leak(), work()) } catch(e) { } }\n'
    'print(n)\n')

# VM-only: double close is an ordinary error for file() (D-039 buffer state).
FILE_DOUBLE_CLOSE = 'f := file("p"); f.open("r"); f.close(); f.close()\n'

# A stream close is idempotent; using an alias afterwards is the catchable
# runtime.handle_closed error (CP17 table semantics, approved difference).
STREAM_ALIAS_CLOSE = (
    's := ifstream("p"); t := s; close(s); close(t)\n'
    'try { print(t.read_line()) } catch(e) { print(e.code) }\n')

REFUSALS = [
    ("aggregate_array", 'a := [file("p")]\n', "host-handle-flow"),
    ("aggregate_object", 'o := {"f": file("p")}\n', "host-handle-flow"),
    ("print", 'print(file("p"))\n', "host-handle-flow"),
    ("comparison", 'print(file("p") == file("p"))\n', "host-handle-flow"),
    ("interpolation", 'print("$[file(\'p\')]")\n', "host-handle-flow"),
    ("native_arg", 'print(len(file("p")))\n', "host-handle-flow"),
    ("thread_direct", 'f := file("p")\nfn(id(x)) { return x }\nt := thread(id, [1, f])\nprint(t.join())\n',
     "non-transferable resource"),
    ("thread_capture", 'f := file("p")\ng := () => f.path()\nt := thread(g)\nprint(t.join())\n',
     "non-transferable resource"),
    ("async_argument", 'fn[async](p(x)) { return 1 }\nf := file("p")\na := p(f)\nawait a\n',
     "host-handle-flow"),
    ("array_push_storage", 'a := []; a.push(file("p"))\n', "host-handle-flow"),
    ("array_set_storage", 'a := [0]; a[0] = file("p")\n', "host-handle-flow"),
    ("array_set_dynamic_storage", 'a := [0]; i := 0; a[i] = file("p")\n', "host-handle-flow"),
    ("array_insert_storage", 'a := []; a.insert(0, file("p"))\n', "host-handle-flow"),
    ("map_set_storage", 'm := map(); m.set("k", file("p"))\n', "host-handle-flow"),
    ("set_add_storage", 's := set(); s.add(file("p"))\n', "host-handle-flow"),
    ("stack_push_storage", 'st := stack(); st.push(file("p"))\n', "host-handle-flow"),
    ("struct_closure_storage",
     'struct(S) { h := () => 0 }\nfn(work()) { f := file("p"); h := () => f.read_all(); s := S(); '
     's.h = h; throw error("s") }\ntry { work() } catch(e) { print(e.message) }\n', "struct-field-init"),
    ("map_callback_storage",
     'f := file("p"); f.open("r"); a := [1, 2]; b := a.map((x) => f)\n', "host-handle-flow"),
    ("sort_callback_storage",
     'f := file("p"); f.open("r"); a := [2, 1]; a.sort_by((x) => f)\n', "host-handle-flow"),
    ("filter_callback_storage",
     'f := file("p"); f.open("r"); a := [1, 2]; b := a.filter((x) => f)\n', "host-handle-flow"),
    ("plain_sort_callback_storage",
     'f := file("p"); f.open("r"); a := [2, 1]; a.sort((x, y) => f)\n', "host-handle-flow"),
    ("named_map_callback_storage",
     'f := file("p"); f.open("r"); fn(mk(x)) { return f }; a := [1, 2]; b := a.map(mk)\n',
     "host-handle-flow"),
    ("aliased_map_callback_storage",
     'f := file("p"); f.open("r"); g := (x) => f; a := [1, 2]; b := a.map(g)\n',
     "host-handle-flow"),
]

# Session task-boundary refusals: a callable that carries a handle from
# outside the task may not cross thread()/async transfer, including through a
# factory or an aggregate member. The callable may still create/use its own
# local handle inside the task.
SESSION_TASK_REFUSALS = [
    ("thread_closure_capture",
     'f := file("p"); f.open("r"); g := () => f.read_line(); t := thread(g); print(t.join())\nexit\n',
     "non-transferable resource"),
    ("thread_lambda_capture",
     'f := file("p"); f.open("r"); t := thread(() => f.read_line()); print(t.join())\nexit\n',
     "non-transferable resource"),
    ("thread_factory_capture",
     'f := file("p"); f.open("r"); fn(mk()) { return () => f.read_line() }; g := mk(); '
     't := thread(g); print(t.join())\nexit\n', "non-transferable resource"),
    ("thread_array_member_capture",
     'f := file("p"); f.open("r"); a := [() => f.read_line()]; t := thread(a[0]); '
     'print(t.join())\nexit\n', "non-transferable resource"),
    ("thread_object_member_capture",
     'f := file("p"); f.open("r"); o := {"g": () => f.read_line()}; t := thread(o.g); '
     'print(t.join())\nexit\n', "non-transferable resource"),
    ("async_callable_argument_capture",
     'f := file("p"); f.open("r"); g := () => f.read_line(); fn[async](w(cb)) { return cb() }; '
     'p := w(g); print(await p)\nexit\n', "host-handle-flow"),
]

REPEATED_SHARED_UNWIND = (
    'fn(work()) { a := []\n'
    '  if (true) { f := file("p"); f.open("r"); g1 := () => f.read_line(); g2 := () => f.read_line(); '
    'a.push(g1); a.push(g2) }\n'
    '  throw error("s") }\n'
    'n := 0\nwhile (n < 40) { n = n + 1; try { work() } catch(e) { } }\nprint(n)\n')

CYCLE_UNWIND = (
    'fn(id(x)) { return x }\n'
    'fn(work()) { f := file("p"); f.open("r"); g := id\n'
    '  g = () => { f.read_line(); return g() }\n'
    '  a := [g]; throw error("s") }\n'
    'try { work() } catch(e) { print(e.message) }\nprint("after")\n')

DEPTH_CHAIN = (
    'fn(nest(n, f, inner)) {\n'
    '  if (n == 0) { return inner }\n'
    '  next := () => { x := f.path(); return inner() }\n'
    '  return nest(n - 1, f, next)\n'
    '}\n'
    'fn(work(n)) {\n'
    '  f := file("p"); f.open("r")\n'
    '  c := nest(n, f, () => f.path())\n'
    '  throw error("stop")\n'
    '}\n'
    'try { work(%d) } catch(e) { print(e.message) }\n')


def run(nift, root, source, mode, env_extra=None):
    (root / "case.f").write_text(source)
    env = dict(os.environ)
    env["NIFT_VM"] = mode
    env.pop("NIFT_VM_STATS", None)
    if env_extra:
        env.update(env_extra)
    proc = subprocess.run([nift, "case.f"], cwd=root, env=env, stdin=subprocess.DEVNULL,
                          capture_output=True, timeout=60)
    files = {}
    for entry in sorted(root.iterdir()):
        if entry.is_file() and entry.name not in ("case.f", "m.nft"):
            files[entry.name] = entry.read_bytes()
    return proc, files


def fresh(base, files):
    root = Path(tempfile.mkdtemp(dir=base))
    for name, text in FILES.items():
        (root / name).write_text(text)
    for name, text in files.items():
        (root / name).write_text(text)
    return root


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    args = ap.parse_args()
    nift = os.path.abspath(args.nift)
    base = tempfile.mkdtemp(prefix="cp17-propagation-")
    failures = []
    try:
        for name, source, extra in PARITY:
            left = fresh(base, extra)
            right = fresh(base, extra)
            legacy, legacy_files = run(nift, left, source, "0")
            vm, vm_files = run(nift, right, source, "require")
            problems = []
            if vm.returncode != 0:
                problems.append("VM did not run: %r %r" % (vm.stdout, vm.stderr[-200:]))
            if (vm.returncode, vm.stdout, vm.stderr) != (legacy.returncode, legacy.stdout, legacy.stderr):
                problems.append("legacy differs: legacy %r vm %r" %
                                ((legacy.returncode, legacy.stdout, legacy.stderr),
                                 (vm.returncode, vm.stdout, vm.stderr)))
            if vm_files != legacy_files:
                problems.append("files differ: legacy %r vm %r" % (legacy_files, vm_files))
            if b"managed file left open" in vm.stderr and b"managed file left open" not in legacy.stderr:
                problems.append("VM reported a leak legacy did not: %r" % (vm.stderr[-200:],))
            if problems:
                failures.append((name, problems))
            else:
                print("ok   %s (legacy parity)" % name)

        root = fresh(base, {})
        proc, _ = run(nift, root, REPEATED_UNWIND, "require", {"NIFT_HANDLE_LIMIT": "8"})
        if proc.returncode != 0 or proc.stdout != b"40\n" or proc.stderr:
            failures.append(("repeated_unwind",
                             ["rc %d stdout %r stderr %r" % (proc.returncode, proc.stdout, proc.stderr[-200:])]))
        else:
            print("ok   repeated_unwind (40 iterations under NIFT_HANDLE_LIMIT=8)")

        root = fresh(base, {})
        proc, _ = run(nift, root, REPEATED_SHARED_UNWIND, "require", {"NIFT_HANDLE_LIMIT": "8"})
        if proc.returncode != 0 or proc.stdout != b"40\n" or b"managed file left open" in proc.stderr:
            failures.append(("repeated_shared_unwind",
                             ["rc %d stdout %r stderr %r" %
                              (proc.returncode, proc.stdout, proc.stderr[-300:])]))
        else:
            print("ok   repeated_shared_unwind (40 shared-closure unwinds under NIFT_HANDLE_LIMIT=8)")

        root = fresh(base, {})
        proc, _ = run(nift, root, CYCLE_UNWIND, "require")
        if proc.returncode != 0 or b"after" not in proc.stdout or b"managed file left open" in proc.stderr:
            failures.append(("cycle_unwind",
                             ["rc %d stdout %r stderr %r" %
                              (proc.returncode, proc.stdout, proc.stderr[-300:])]))
        else:
            print("ok   cycle_unwind (cyclic closure graph, no leak report)")

        for depth in (32, 64, 100):
            root = fresh(base, {})
            proc, _ = run(nift, root, DEPTH_CHAIN % depth, "require")
            if proc.returncode != 0 or proc.stdout != b"stop\n" or proc.stderr:
                failures.append(("closure_chain_depth_%d" % depth,
                                 ["rc %d stdout %r stderr %r" %
                                  (proc.returncode, proc.stdout, proc.stderr[-300:])]))
            else:
                print("ok   closure_chain_depth_%d (abandoned through %d nested closures)" % (depth, depth))

        root = fresh(base, {})
        proc, _ = run(nift, root, FILE_DOUBLE_CLOSE, "require")
        if proc.returncode != 1 or b"close: file is not open" not in proc.stderr:
            failures.append(("file_double_close",
                             ["expected the file buffer close error, got %r %r" %
                              (proc.returncode, proc.stderr[-200:])]))
        else:
            print("ok   file_double_close (ordinary buffer error)")

        root = fresh(base, {})
        proc, _ = run(nift, root, STREAM_ALIAS_CLOSE, "require")
        if proc.returncode != 0 or proc.stdout != b"runtime.handle_closed\n":
            failures.append(("stream_alias_close",
                             ["expected runtime.handle_closed, got %r %r" %
                              (proc.returncode, proc.stdout + proc.stderr[-200:])]))
        else:
            print("ok   stream_alias_close (idempotent close, catchable use after close)")

        root = fresh(base, {})
        (root / "case.f").write_text("")
        env = dict(os.environ, NIFT_VM="require", NO_COLOR="1")
        proc = subprocess.run([nift, "-i"], cwd=root, env=env, input=SESSION.encode(),
                              capture_output=True, timeout=60)
        if proc.returncode != 0 or proc.stdout != b"null\none\n":
            failures.append(("session_persistence",
                             ["rc %d stdout %r stderr %r" %
                              (proc.returncode, proc.stdout, proc.stderr[-300:])]))
        else:
            print("ok   session_persistence (later session unit calls a helper with the handle)")

        root = fresh(base, {})
        (root / "case.f").write_text("")
        proc = subprocess.run([nift, "-i"], cwd=root, env=env,
                              input=('f := file("p"); f.open("r")\n'
                                     'fn(capture()) { return f.read_line() }\n'
                                     'g := () => f.read_line()\n'
                                     'print(capture())\nprint(g())\nf.close()\nexit\n').encode(),
                              capture_output=True, timeout=60)
        if (proc.returncode, proc.stdout) != (0, b"null\none\ntwo\n") or proc.stderr:
            failures.append(("session_capture_supported",
                             ["expected the captured-handle session to run, got rc %d stdout %r stderr %r" %
                              (proc.returncode, proc.stdout, proc.stderr[-300:])]))
        else:
            print("ok   session_capture_supported (session closure/function use one open handle across inputs)")

        root = fresh(base, {})
        (root / "case.f").write_text("")
        proc = subprocess.run([nift, "-i"], cwd=root, env=env,
                              input=('f := file("p"); f.open("r")\n'
                                     'fn[async](readcap()) { return f.read_line() }\n'
                                     'p := readcap()\nprint(await p)\nexit\n').encode(),
                              capture_output=True, timeout=60)
        if proc.returncode != 1 or b"host-handle-flow" not in proc.stderr:
            failures.append(("session_async_capture_refused",
                             ["expected the session async handle-transfer refusal, got rc %d stderr %r" %
                              (proc.returncode, proc.stderr[-300:])]))
        else:
            print("ok   session_async_capture_refused (cross-task handle transfer still refused)")

        for name, source, needle in SESSION_TASK_REFUSALS:
            root = fresh(base, {})
            (root / "case.f").write_text("")
            proc = subprocess.run([nift, "-i"], cwd=root, env=env, input=source.encode(),
                                  capture_output=True, timeout=60)
            text = proc.stderr.decode(errors="replace")
            if proc.returncode != 1 or needle not in text or "compiler defect" in text:
                failures.append((name, ["expected a clean %s refusal, got rc %d stderr %r" %
                                        (needle, proc.returncode, text[-300:])]))
            else:
                print("ok   %s (refused: %s)" % (name, needle))

        root = fresh(base, {})
        (root / "case.f").write_text("")
        proc = subprocess.run([nift, "-i"], cwd=root, env=env,
                              input=('fn[async](w()) { f := file("p"); f.open("r"); '
                                     'x := f.read_line(); f.close(); return x }\n'
                                     'p := w()\nprint(await p)\nexit\n').encode(),
                              capture_output=True, timeout=60)
        if (proc.returncode, proc.stdout) != (0, b"one\n") or proc.stderr:
            failures.append(("async_local_handle_supported",
                             ["expected an async-local handle to work, got rc %d stdout %r stderr %r" %
                              (proc.returncode, proc.stdout, proc.stderr[-300:])]))
        else:
            print("ok   async_local_handle_supported (task-local handle created, used and closed)")

        for name, source in RUNTIME_GUARDS:
            root = fresh(base, {})
            proc, _ = run(nift, root, source, "require")
            text = proc.stderr.decode(errors="replace")
            if proc.returncode != 1 or proc.stdout or "host-handle-flow" not in text:
                failures.append((name, ["expected runtime/compile handle-store refusal, got rc %d stdout %r stderr %r" %
                                        (proc.returncode, proc.stdout, text[-300:])]))
            elif "managed file left open" in text:
                failures.append((name, ["handle leaked after refused aggregate store: %r" % (text[-300:],)]))
            else:
                print("ok   %s (refused without storing or leaking)" % name)

        for name, source, needle in REFUSALS:
            root = fresh(base, {})
            proc, files = run(nift, root, source, "require")
            text = proc.stderr.decode(errors="replace")
            if proc.returncode != 1 or proc.stdout or needle not in text:
                failures.append((name, ["expected refusal %r, got rc %d stdout %r stderr %r" %
                                        (needle, proc.returncode, proc.stdout, text[-300:])]))
            elif "marker" in files:
                failures.append((name, ["side effect ran before refusal"]))
            else:
                print("ok   %s (refused: %s)" % (name, needle))
    finally:
        shutil.rmtree(base, ignore_errors=True)
    for name, problems in failures:
        print("FAIL %s: %s" % (name, "; ".join(problems)))
    total = len(PARITY) + 10 + len(SESSION_TASK_REFUSALS) + 1 + len(RUNTIME_GUARDS) + len(REFUSALS) + 1
    print(("%s handle propagation: %d cases, %d failure(s)" %
           ("PASS" if not failures else "FAIL", total, len(failures))))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
