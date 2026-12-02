#!/usr/bin/env python3
"""Stream/file value I/O (R10): read_val, write_val, <<, >> and free read().

Supported cases run on the legacy engine and on the Runtime 2.0 VM
(NIFT_VM=require) in separate copies of one sandbox; stdout, stderr, exit
status and the final file tree must be identical. Error cases must execute on
the VM and report legacy's error, never fall back. The read-limit cases assert
the VM's own fatal bound (file read_val is newly bounded; legacy does not bound
that buffer read), so they are checked on the VM only.

Expression-position << / >> is supported for assignment/declaration RHS,
chains, nested non-call forms and as arguments to user functions. A stream
expression compared directly (whose result is not a handle flow) is still
refused before execution by the CP17 handle-flow barrier.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

FILES = {
    "p": '42 3.5 true false null "a b"\n',
    "nested": '[1, [2, 3], "x"] {"a": 1, "b": [true, null]}\n',
    "expr": 'readval-1 a+2 [n, n*2]\n',
    "tokens": '  alpha\tbravo   ',
    "cursor": '1 2 3',
    "struct": 'abcdef',
    "bin": b'\x00\xffA',
    "special": b'$[1+1] one\x01two\x7f"q\\z',
    "specialtoken": 'text\nnested\ntext\n',
    "tok": '9',
    "tagfile": b'\x1fnift:file:xyz',
    "tagcollection": b'\x1fnift:collection:7',
    "tagstruct": b'\x1fnift:struct:7',
    "tagcallable": b'\x1fnift:callable:7',
    "collision": '"__nift_read_env_0_1__"\nobj["__nift_read_env_0_1__"]\nobj.__nift_read_env_0_1__\n',
    "key_quote": 'a"b',
    "key_back": 'a\\b',
    "key_control": b'a\x01b',
    "key_interp": '$[x]',
    "keytoken": 'obj.stringify()\nobj[kq]\nobj[kb]\nobj[kc]\nobj[ki]\n',
    "omitsafe": 'safe\n',
    "omitbad": 'bad\n',
    "extract_chain": '1 2',
}

SUPPORTED = [
    ("file_read_val_scalars",
     'f := file("p"); f.open("r")\n'
     'print(f.read_val().stringify())\nprint(f.read_val().stringify())\nprint(f.read_val())\n'
     'print(f.read_val())\nprint(f.read_val())\nprint(f.read_val().stringify())\n'
     'print(f.read_val())\nf.close()\n'),
    ("file_read_val_nested",
     'f := file("nested"); f.open("r")\n'
     'print(f.read_val().stringify())\nprint(f.read_val().stringify())\n'
     'print(f.read_val())\nf.close()\n'),
    ("file_read_val_bindings",
     'readval := 10\nfn(run_it()) { a := 3; n := 4\n'
     'f := file("expr"); f.open("r")\n'
     'x := f.read_val(); y := f.read_val(); z := f.read_val()\n'
     'f.close(); return x.stringify() + "/" + y.stringify() + "/" + z.stringify() }\n'
     'print(run_it())\n'),
    ("file_read_val_cursor",
     'f := file("cursor"); f.open("r")\n'
     'print(f.tell()); a := f.read_val(); print(f.tell()); print(a)\n'
     'b := f.read_val(); print(b); print(f.tell()); f.close()\n'),
    ("stream_read_val_order",
     's := ifstream("p")\n'
     'print(s.read_val().stringify()); print(s.read_val().stringify()); print(s.read_val())\n'
     'print(s.read_val()); print(s.read_val()); print(s.read_val().stringify())\n'
     'print(s.read_val()); print(s.read_val()); close(s)\n'),
    ("stream_read_val_bindings",
     'readval := 10\nfn(run_it()) { a := 3; n := 4\n'
     's := ifstream("expr")\n'
     'x := s.read_val(); y := s.read_val(); z := s.read_val()\n'
     'close(s); return x.stringify() + "/" + y.stringify() + "/" + z.stringify() }\n'
     'print(run_it())\n'),
    ("file_write_val_all",
     'f := file("vals"); f.open("w")\n'
     'f.write_val(null); f.write_val(true); f.write_val(4); f.write_val(1.5)\n'
     'f.write_val("q\\"uote"); f.write_val([1, [2], {"a": null}])\n'
     'f.write_val({"k": [1, "s", null]}); f.save(); f.close(); print(open("vals"))\n'),
    ("stream_write_val_all",
     'o := ofstream("vals")\n'
     'o.write_val(null); o.write_val(false); o.write_val(7); o.write_val(2.5)\n'
     'o.write_val("s"); o.write_val([1, {"z": true}]); close(o); print(open("vals"))\n'),
    ("write_val_struct_collection",
     'struct (P) { x := 1; y := "s" }\n'
     'p := P(); m := map(); m.set("a", 1); st := stack(); st.push(2)\n'
     'o := ofstream("vals"); o.write_val(p); o.write_val(m); o.write_val(st); close(o)\n'
     'print(open("vals"))\n'),
    ("write_val_file_cursor_overlap",
     'f := file("struct"); f.open("rw"); f.seek(2); f.write_val([1]); f.save(); f.close(); print(open("struct"))\n'),
    ("stream_insert_all",
     's := ifstream("bin"); raw := s.read_all_bytes(); close(s)\n'
     'o := ofstream("out"); o << "hello "; o << 42; o << " "; o << true; o << " "; o << null\n'
     'o << " "; o << raw; close(o)\n'
     'p := ifstream("out"); got := p.read_all_bytes(); close(p)\n'
     'print(got.length()); print(sha256(got)); print(open("out"))\n'),
    ("stream_insert_evaluation_order",
     'fn(next()) { print("eval"); return 5 }\n'
     'o := ofstream("out"); o << next(); close(o); print(open("out"))\n'),
    ("stream_extract_types",
     'w := ofstream("in"); w << "alpha "; w << 42; w << " true"; close(w)\n'
     's := ifstream("in"); a := ""; n := 0; b := false\n'
     's >> a; s >> n; s >> b; s >> a; close(s)\n'
     'print(a); print(n); print(b)\n'),
    ("stream_extract_function_and_loop",
     'fn(take(path, t)) { s := ifstream(path); s >> t; close(s); return t }\n'
     'print(take("tokens", ""))\n'
     's := ifstream("tokens"); a := ""; i := 0\n'
     'while (i < 2) { s >> a; print(a); i += 1 }\n'
     'close(s)\n'),
    ("free_read_lines",
     'x := read(); y := read(); z := read(); print(x); print(y); print(z)\n'),
    ("stream_insert_argument",
     'o := ofstream("out"); fn(take(x)) { return x }; take(o << 1); close(o); print(open("out"))\n'),
    ("stream_extract_argument",
     's := ifstream("tokens"); t := ""; fn(take(x)) { return x }; take(s >> t); print(t); close(s)\n'),
    ("stream_next_extract_argument",
     's := ifstream("tokens"); t := ""; fn(next(x)) { return x }; next(s) >> t; print(t); close(s)\n'),
    ("read_val_strings_exact",
     'text := open("special")\nnested := [text, {"k": text}]\n'
     'f := file("specialtoken"); f.open("r")\n'
     'a := f.read_val(); b := f.read_val(); c := f.read_val()\n'
     'f.close()\n'
     'print(a.length()); print(sha256(a)); print(sha256(b.stringify())); print(sha256(c))\n'),
    ("expression_stream_ops",
     'o := ofstream("out")\nx := o << 5\nprint("assigned")\nclose(o)\n'
     's := ifstream("tok"); a := 0\ny := s >> a\nclose(s)\n'
     'print(a)\nprint(open("out"))\n'),
    ("expression_stream_nested",
     'o := ofstream("out")\nx := (o << 1) << 2\nclose(o)\nprint(open("out"))\n'),
    ("read_val_placeholder_collision",
     'a := "SECRET"\nobj := {"__nift_read_env_0_1__": a}\n'
     'f := file("collision"); f.open("r")\n'
     'print(f.read_val()); print(f.read_val()); print(f.read_val())\nf.close()\n'),
    ("read_val_object_keys_exact",
     'kq := open("key_quote"); kb := open("key_back"); kc := open("key_control"); ki := open("key_interp")\n'
     'obj := [{"key": kq, "value": 1}, {"key": kb, "value": 2}, {"key": kc, "value": 3}, '
     '{"key": ki, "value": 4}].from_entries()\n'
     'f := file("keytoken"); f.open("r")\n'
     'print(f.read_val()); print(f.read_val()); print(f.read_val()); print(f.read_val()); print(f.read_val())\n'
     'f.close()\n'),
    ("read_val_omits_only_unsupported_binding",
     'safe := 7\nbad := (x) => x\nf := file("omitsafe"); f.open("r")\n'
     'print(f.read_val()); f.close()\n'),
    ("chained_extraction_contexts",
     'fn(extract(path)) { s := ifstream(path); x := 0; y := 0\n'
     's >> x >> y; close(s); return x * 10 + y }\n'
     'print(extract("extract_chain"))\n'
     's := ifstream("extract_chain"); a := 0; b := 0; i := 0\n'
     'while (i < 1) { s >> a >> b; i += 1 }\n'
     'close(s); print(a * 10 + b)\n'
     's2 := ifstream("extract_chain"); a2 := 0; b2 := 0\n'
     'z := (s2 >> a2) >> b2; close(s2); print(a2 * 10 + b2)\n'),
]

ERRORS = [
    ("stream_write_val_bytes",
     's := ifstream("bin"); b := s.read_all_bytes(); close(s)\n'
     'o := ofstream("out"); o.write_val(b)\n'),
    ("stream_write_val_error",
     'e := error("boom", "user.boom")\no := ofstream("out"); o.write_val(e)\n'),
    ("file_write_val_bytes",
     's := ifstream("bin"); b := s.read_all_bytes(); close(s)\n'
     'f := file("out"); f.open("w"); f.write_val(b)\n'),
    ("stream_insert_array_refused",
     'o := ofstream("out"); o << [1, 2]\n'),
    ("stream_insert_object_refused",
     'o := ofstream("out"); o << {"a": 1}\n'),
    ("stream_extract_mismatch",
     'w := ofstream("in"); w << "notnumber "; close(w)\n'
     's := ifstream("in"); n := 0; s >> n\n'),
    ("write_val_opaque_file",
     'v := open("tagfile")\no := ofstream("out"); o.write_val(v)\n'),
    ("write_val_opaque_collection",
     'v := open("tagcollection")\no := ofstream("out"); o.write_val(v)\n'),
    ("write_val_opaque_struct",
     'v := open("tagstruct")\no := ofstream("out"); o.write_val(v)\n'),
    ("write_val_opaque_callable",
     'v := open("tagcallable")\no := ofstream("out"); o.write_val(v)\n'),
]


def run(nift, root, source, mode, stdin_data=None):
    (root / "case.f").write_text(source)
    env = dict(os.environ)
    env["NIFT_VM"] = "0" if mode == "legacy" else "require"
    env.pop("NIFT_VM_STATS", None)
    stats = root / "stats.jsonl"
    if mode != "legacy":
        env["NIFT_VM_STATS"] = str(stats)
    proc = subprocess.run([nift, "case.f"], cwd=root, env=env, input=stdin_data,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
    record = None
    if stats.exists():
        rows = [json.loads(line) for line in stats.read_text().splitlines() if line.strip()]
        record = rows[-1] if rows else None
    return (proc.stdout, proc.stderr.replace(str(root).encode(), b"<root>"), proc.returncode), record


def measured_run(nift, root, env, timeout=120):
    """Run case.f in root and return (rc, stdout, stderr, peak_rss_bytes)."""
    with tempfile.TemporaryFile() as out, tempfile.TemporaryFile() as err:
        proc = subprocess.Popen([nift, "case.f"], cwd=root, env=env, stdout=out, stderr=err,
                                stdin=subprocess.DEVNULL)
        deadline = time.monotonic() + timeout
        while True:
            pid, status, usage = os.wait4(proc.pid, os.WNOHANG)
            if pid:
                break
            if time.monotonic() > deadline:
                proc.kill()
                pid, status, usage = os.wait4(proc.pid, 0)
                break
            time.sleep(0.01)
        proc.returncode = os.waitstatus_to_exitcode(status)
        out.seek(0); err.seek(0)
        peak = usage.ru_maxrss if sys.platform == "darwin" else usage.ru_maxrss * 1024
        return proc.returncode, out.read(), err.read(), peak


def snapshot(root):
    out = {}
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.name in ("case.f", "stats.jsonl"):
            continue
        out[str(path.relative_to(root))] = path.read_bytes()
    return out


def new_root(base):
    root = Path(tempfile.mkdtemp(dir=base))
    for name, text in FILES.items():
        path = root / name
        if isinstance(text, bytes):
            path.write_bytes(text)
        else:
            path.write_text(text)
    return root


def supported_case(nift, base, name, source, stdin_data=None):
    legacy_root = new_root(base)
    vm_root = new_root(base)
    legacy, _ = run(nift, legacy_root, source, "legacy", stdin_data)
    vm, record = run(nift, vm_root, source, "vm", stdin_data)
    problems = []
    if record is None or record.get("outcome") != "vm":
        problems.append("VM outcome %s/%s" % (record and record.get("outcome"), record and record.get("reason")))
    if vm != legacy:
        problems.append("legacy %r != vm %r" % (legacy, vm))
    if snapshot(legacy_root) != snapshot(vm_root):
        problems.append("file tree differs")
    return problems


def error_case(nift, base, name, source, stdin_data=None):
    legacy_root = new_root(base)
    vm_root = new_root(base)
    legacy, _ = run(nift, legacy_root, source, "legacy", stdin_data)
    vm, record = run(nift, vm_root, source, "vm", stdin_data)
    problems = []
    if record is None or record.get("outcome") != "vm-error":
        problems.append("VM outcome %s/%s" % (record and record.get("outcome"), record and record.get("reason")))
    if vm != legacy:
        problems.append("legacy %r != vm %r" % (legacy, vm))
    if snapshot(legacy_root) != snapshot(vm_root):
        problems.append("file tree differs")
    return problems


def read_val_bytes_case(nift, base):
    source = 's := ifstream("bytes-token"); x := s.read_val()\n'
    root = new_root(base)
    (root / "bytes-token").write_text("bytes([65])\n")
    legacy, _ = run(nift, root, source, "legacy")
    vm, record = run(nift, root, source, "vm")
    problems = []
    if legacy[2] == 0 or vm[2] == 0:
        problems.append("bytes token was accepted")
    if record is None or record.get("outcome") != "vm-error":
        problems.append("VM did not execute the bytes rejection (%s/%s)" %
                        (record and record.get("outcome"), record and record.get("reason")))
    if b"bytes" not in vm[1] or b"read_val" not in vm[1]:
        problems.append("VM bytes error does not name read_val and bytes: %r" % vm[1])
    return problems


def read_val_limit_case(nift, base):
    root = new_root(base)
    (root / "long").write_text("a" * 200 + "\n")
    source = 's := ifstream("long"); x := s.read_val()\n'
    (root / "case.f").write_text(source)
    env = dict(os.environ, NIFT_VM="require", NIFT_READ_LIMIT="64")
    proc = subprocess.run([nift, "case.f"], cwd=root, env=env, capture_output=True, timeout=60)
    text = proc.stdout + proc.stderr
    problems = []
    if proc.returncode == 0 or b"read_val:" not in text or b"exceeds the read limit of 64 bytes" not in text:
        problems.append("stream read_val did not stop at NIFT_READ_LIMIT: %r" % text[-300:])
    return problems


def free_read_arity_case(nift, base):
    root = new_root(base)
    (root / "case.f").write_text('x := read(1)\n')
    env = dict(os.environ, NIFT_VM="require")
    proc = subprocess.run([nift, "case.f"], cwd=root, env=env, capture_output=True, timeout=60)
    problems = []
    if proc.returncode == 0 or b"read" not in proc.stderr:
        problems.append("read() with an argument was not refused: %r" % (proc.stdout + proc.stderr)[-300:])
    return problems


def mutation_tokens_case(nift, base):
    problems = []
    for token in ("a=9", "a+=1", "a*=3", "a++", "++a", "a:=5"):
        root = new_root(base)
        (root / "mut-token").write_text(token + "\n")
        source = 'a := 1\nf := file("mut-token"); f.open("r")\nx := f.read_val()\nprint(a)\n'
        proc = subprocess.run([nift, "case.f"], cwd=root, env=dict(os.environ, NIFT_VM="require"),
                              input=source.encode(), stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        # write case.f through the normal helper so the source and diagnostics line up
        (root / "case.f").write_text(source)
        proc = subprocess.run([nift, "case.f"], cwd=root, env=dict(os.environ, NIFT_VM="require"),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        if proc.returncode == 0 or proc.stdout or b"read_val: mutation" not in proc.stderr:
            problems.append("%s was not refused (%r %r)" % (token, proc.stdout, proc.stderr[-120:]))
    return problems


def extraction_destination_case(nift, base):
    problems = []
    for source in (
        'fn(f()) { return 1 }\ns := ifstream("tokens"); t := ""; t = f; s >> t\n',
        's := ifstream("tokens"); t := [1]; s >> t\n',
        's := ifstream("tokens"); t := {"a": 1}; s >> t\n',
    ):
        root = new_root(base)
        (root / "case.f").write_text(source)
        proc = subprocess.run([nift, "case.f"], cwd=root, env=dict(os.environ, NIFT_VM="require"),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        if proc.returncode != 1 or proc.stdout or b"(extraction-destination)" not in proc.stderr:
            problems.append("destination was not refused: %r %r" % (proc.stdout, proc.stderr[-160:]))
    return problems


def expression_position_refusal_case(nift, base):
    root = new_root(base)
    (root / "case.f").write_text('o := ofstream("out")\nprint(o << 5)\nclose(o)\n')
    proc = subprocess.run([nift, "case.f"], cwd=root, env=dict(os.environ, NIFT_VM="require"),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
    problems = []
    if proc.returncode != 1 or proc.stdout or b"(host-handle-flow)" not in proc.stderr:
        problems.append("print(stream << value) was not refused before execution: %r" % (proc.stderr[-160:],))
    return problems


def snapshot_limit_case(nift, base):
    problems = []
    for count, refused in ((4095, False), (4096, True)):
        root = new_root(base)
        (root / "snap-token").write_text("1\n")
        names = "".join("v%d := 0\n" % k for k in range(count))
        (root / "case.f").write_text(names + 'f := file("snap-token"); f.open("r"); x := f.read_val(); print(x); f.close()\n')
        proc = subprocess.run([nift, "case.f"], cwd=root, env=dict(os.environ, NIFT_VM="require"),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        if refused:
            if proc.returncode != 1 or proc.stdout or b"(limit:read-value-environment)" not in proc.stderr:
                problems.append("the %d-binding snapshot was not refused: %r" % (count, proc.stderr[-160:]))
        elif proc.returncode != 0 or proc.stdout != b"1\n" or proc.stderr:
            problems.append("the %d-binding snapshot was refused or failed: %r %r" % (count, proc.stdout, proc.stderr[-160:]))
    return problems


def omitted_binding_case(nift, base):
    root = new_root(base)
    (root / "case.f").write_text('safe := 7\nbad := (x) => x\nf := file("omitbad"); f.open("r")\n'
                                 'x := f.read_val()\n')
    proc = subprocess.run([nift, "case.f"], cwd=root, env=dict(os.environ, NIFT_VM="require"),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
    problems = []
    if (proc.returncode != 1 or proc.stdout or b"read_val:" not in proc.stderr or
            b"binding 'bad' was omitted" not in proc.stderr):
        problems.append("a token needing an omitted binding was not diagnosed: %r" % (proc.stderr[-200:],))
    return problems


def large_snapshot_case(nift, base):
    problems = []
    for limit in (64, None):
        root = new_root(base)
        (root / "large-token").write_text("1\nsafe\n1\n")
        (root / "case.f").write_text(
            'a := range(0,1000000)\nobj := {"big": a}\nsafe := 7\n'
            'f := file("large-token"); f.open("r")\n'
            'print(f.read_val()); print(f.read_val()); print(f.read_val()); f.close()\n')
        env = dict(os.environ, NIFT_VM="require")
        env.pop("NIFT_READ_LIMIT", None)
        if limit is not None:
            env["NIFT_READ_LIMIT"] = str(limit)
        rc, out, err, peak = measured_run(nift, root, env)
        if rc != 0 or out != b"1\n7\n1\n" or err:
            problems.append("large unrelated binding at limit %r failed: %r %r" % (limit, out, err[-160:]))
        if peak > 200 * (1 << 20):
            problems.append("large unrelated binding at limit %r peaked at %d MiB" % (limit, peak >> 20))
    return problems


def large_snapshot_omitted_case(nift, base):
    problems = []
    for token, binding in (("a", b"binding 'a'"), ("obj", b"binding 'obj'")):
        root = new_root(base)
        (root / "large-token").write_text(token + "\n")
        (root / "case.f").write_text(
            'a := range(0,1000000)\nobj := {"big": a}\n'
            'f := file("large-token"); f.open("r")\nx := f.read_val()\n')
        env = dict(os.environ, NIFT_VM="require", NIFT_READ_LIMIT="64")
        proc = subprocess.run([nift, "case.f"], cwd=root, env=env, capture_output=True, timeout=120)
        text = proc.stdout + proc.stderr
        if proc.returncode != 1 or proc.stdout or binding not in text or b"omitted" not in text:
            problems.append("token using omitted %s was not diagnosed: %r" % (token, text[-200:]))
    return problems


def argument_position_refusal_case(nift, base):
    # A stream expression used as a comparison operand is not a handle flow;
    # it stays refused. (Passing the same expression to a user function is a
    # supported case in SUPPORTED.)
    source = 'o := ofstream("out"); x := o << 1 < 2\n'
    root = new_root(base)
    (root / "case.f").write_text(source)
    proc = subprocess.run([nift, "case.f"], cwd=root, env=dict(os.environ, NIFT_VM="require"),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
    if proc.returncode != 1 or proc.stdout or b"(host-handle-flow)" not in proc.stderr:
        return ["comparison of a stream result was not refused: %r" % (proc.stderr[-160:],)]
    return []


def token_evaluation_limit_case(nift, base):
    root = new_root(base)
    (root / "limittoken").write_text("range(0,2000000).length()\n")
    (root / "case.f").write_text('f := file("limittoken"); f.open("r"); x := f.read_val()\n')
    env = dict(os.environ, NIFT_VM="require", NIFT_READ_LIMIT="1024")
    proc = subprocess.run([nift, "case.f"], cwd=root, env=env, capture_output=True, timeout=60)
    text = proc.stdout + proc.stderr
    problems = []
    if proc.returncode == 0 or b"read_val:" not in text or b"exceeds the read limit of 1024 bytes" not in text:
        problems.append("token evaluation was not bounded by NIFT_READ_LIMIT: %r" % text[-200:])
    return problems


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    args = ap.parse_args()
    nift = os.path.abspath(args.nift)
    base = tempfile.mkdtemp(prefix="host-value-io-")
    failures = []
    try:
        for name, source in SUPPORTED:
            data = b"hello world\nnext\n" if name == "free_read_lines" else None
            problems = supported_case(nift, base, name, source, data)
            if problems:
                failures.append((name, problems))
        for name, source in ERRORS:
            problems = error_case(nift, base, name, source)
            if problems:
                failures.append((name, problems))
        problems = read_val_bytes_case(nift, base)
        if problems:
            failures.append(("read_val_bytes_rejection", problems))
        problems = read_val_limit_case(nift, base)
        if problems:
            failures.append(("read_val_limit", problems))
        problems = free_read_arity_case(nift, base)
        if problems:
            failures.append(("free_read_arity", problems))
        for name, fn in (("mutation_tokens", mutation_tokens_case),
                         ("extraction_destination", extraction_destination_case),
                         ("expression_position_refusal", expression_position_refusal_case),
                         ("snapshot_limit", snapshot_limit_case),
                         ("omitted_binding", omitted_binding_case),
                         ("large_snapshot", large_snapshot_case),
                         ("large_snapshot_omitted", large_snapshot_omitted_case),
                         ("argument_position_refusal", argument_position_refusal_case),
                         ("token_evaluation_limit", token_evaluation_limit_case)):
            problems = fn(nift, base)
            if problems:
                failures.append((name, problems))
    finally:
        shutil.rmtree(base, ignore_errors=True)
    for name, problems in failures:
        print("FAIL %s: %s" % (name, "; ".join(problems)))
    total = len(SUPPORTED) + len(ERRORS) + 12
    print(("%s host value I/O: %d cases, %d failure(s)" %
           ("PASS" if not failures else "FAIL", total, len(failures))))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
