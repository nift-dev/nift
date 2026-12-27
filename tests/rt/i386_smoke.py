#!/usr/bin/env python3
"""Lightweight i386 (32-bit Linux) compilation and runtime smoke checks.

The caller builds Nift with a 32-bit i386 compiler (CI uses multilib). This
guard proves the executable is an i386 ELF and exercises the paths most likely
to expose width assumptions: CLI identity, project lifecycle, Runtime 2.0
strings/bytes/scripting, both template renderers, incremental/targeted/hybrid
builds, and the bundled FFI path.
"""
import argparse
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ap = argparse.ArgumentParser()
ap.add_argument("--nift", required=True)
ap.add_argument("--cc", default="cc")
args = ap.parse_args()
NIFT = str(pathlib.Path(args.nift).resolve())
CC = args.cc
checks = 0


def check(label, cond, detail=""):
    global checks
    checks += 1
    if not cond:
        raise AssertionError(f"{label}: {detail}")


def run(cwd, *argv, env=None, ok=True):
    e = dict(os.environ)
    if env:
        e.update(env)
    p = subprocess.run([NIFT, *argv], cwd=cwd, env=e, capture_output=True, text=True, timeout=120)
    if ok and p.returncode != 0:
        raise AssertionError(f"nift {' '.join(argv)} rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    return p


def write(root, rel, text):
    p = pathlib.Path(root) / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)


def compile_shared(work, source_text):
    src = pathlib.Path(work) / "fixture.c"
    lib = pathlib.Path(work) / "libfixture.so"
    src.write_text(source_text)
    p = subprocess.run([CC, "-shared", "-fPIC", str(src), "-o", str(lib)],
                       capture_output=True, text=True, timeout=120)
    if p.returncode != 0:
        raise AssertionError(f"32-bit fixture compile failed: {p.stdout}\n{p.stderr}")
    return lib


blob = pathlib.Path(NIFT).read_bytes()
check("ELF class 32", blob[:5] == b"\x7fELF\x01", blob[:8])
check("ELF machine i386", len(blob) >= 20 and struct.unpack("<H", blob[18:20])[0] == 3)

v = run("/tmp", "version")
check("version", re.match(r"^Nift v\d+\.\d+\.\d+\b", v.stdout) is not None, v.stdout + v.stderr)
a = run("/tmp", "about")
check("about", "Nift" in a.stdout and len(a.stdout) > 100, a.stdout[-200:])

init = tempfile.mkdtemp(prefix="nift32-init-")
try:
    run(init, "init")
    check("init config", pathlib.Path(init, ".nift/config.json").is_file())
    run(init, "build", "--all")
    check("init output", any(pathlib.Path(init, "public").rglob("*.html")))
    st = run(init, "status")
    check("init status", "up to date" in st.stdout, st.stdout)
finally:
    shutil.rmtree(init, ignore_errors=True)

proj = tempfile.mkdtemp(prefix="nift32-proj-")
try:
    cfg = {"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/t.html",
        "build-threads": 2, "incremental-mode": "modified", "minify-exts": []}}
    write(proj, ".nift/config.json", json.dumps(cfg))
    tracked = []
    for i in range(3):
        name = f"p/{i}"
        tracked.append({"name": name, "title": f"T{i}", "template": "templates/t.html"})
        if i == 0:
            body = '''@script {
  s := "  hello, world  "
  print(s.trim().to_upper())
  b := bytes([0, 1, 255])
  print(is_bytes(b))
  print(b.length())
  return "script-ok"
}
'''
        else:
            body = f"body-{i}\n"
        write(proj, f"content/{name}.html", body)
    write(proj, ".nift/tracked.json", json.dumps({"tracked": tracked}))
    write(proj, "templates/t.html", "T:$[page.name]:$[page.title]|@content")
    r0 = run(proj, "build", "--all")
    out0 = pathlib.Path(proj, "public/p/0.html").read_text()
    script_log = r0.stdout + r0.stderr
    check("runtime2 string", "HELLO, WORLD" in script_log, script_log)
    check("runtime2 bytes", "true" in script_log and "\n3\n" in script_log, script_log)
    check("script return", "script-ok" in out0, out0)
    check("pages", len(list(pathlib.Path(proj, "public/p").glob("*.html"))) == 3)

    cfg_vm = json.loads(pathlib.Path(proj, ".nift/config.json").read_text())
    cfg_vm["config"]["template-engine"] = "vm"
    write(proj, ".nift/config.json", json.dumps(cfg_vm))
    run(proj, "build", "--all")
    check("vm fallback parity", pathlib.Path(proj, "public/p/0.html").read_text() == out0)
    cfg_vm["config"]["template-engine"] = "legacy"
    write(proj, ".nift/config.json", json.dumps(cfg_vm))
    run(proj, "build", "--all")
    check("legacy restored parity", pathlib.Path(proj, "public/p/0.html").read_text() == out0)

    write(proj, "content/p/1.html", "changed-body-1\n")
    r = run(proj, "build")
    check("incremental one page", "1 file rebuilt" in r.stdout, r.stdout + r.stderr)
    check("incremental output", "changed-body-1" in pathlib.Path(proj, "public/p/1.html").read_text())
    st = run(proj, "status")
    check("incremental status", "up to date" in st.stdout, st.stdout)
    write(proj, "content/p/2.html", "targeted-body-2\n")
    r = run(proj, "build", "p/2")
    check("targeted build rc", r.returncode == 0, r.stdout + r.stderr)
    check("targeted output", "targeted-body-2" in pathlib.Path(proj, "public/p/2.html").read_text())
    check("targeted untouched", "changed-body-1" in pathlib.Path(proj, "public/p/1.html").read_text())
    st = run(proj, "status")
    check("targeted settled status", "up to date" in st.stdout, st.stdout)

    cfg_vm["config"]["incremental-mode"] = "hybrid"
    write(proj, ".nift/config.json", json.dumps(cfg_vm))
    run(proj, "build", "--all")
    st = run(proj, "status")
    check("hybrid noop", "up to date" in st.stdout, st.stdout)
    target = pathlib.Path(proj, "content/p/1.html")
    before = target.stat()
    target.write_text("timestamp-preserving-edit\n")
    os.utime(target, ns=(before.st_atime_ns, before.st_mtime_ns))
    r = run(proj, "build")
    check("hybrid timestamp-preserving",
          "1 file rebuilt" in r.stdout and "timestamp-preserving-edit" in pathlib.Path(proj, "public/p/1.html").read_text(),
          r.stdout)

    lib = compile_shared(proj, "long long nift_ffi_add_i64(long long a, long long b) { return a + b; }\n")
    write(proj, "ffi.f", f'lib := ffi_open("{lib}")\nprint(ffi_call(lib, "nift_ffi_add_i64", "i64(i64,i64)", 2, 3))\n')
    ffi = run(proj, "ffi.f", env={"NIFT_VM": "0"})
    check("ffi i386", ffi.stdout.strip() == "5", ffi.stdout + ffi.stderr)
finally:
    shutil.rmtree(proj, ignore_errors=True)

strict = tempfile.mkdtemp(prefix="nift32-strict-")
try:
    cfg = {"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/t.html",
        "build-threads": 2, "incremental-mode": "modified", "template-engine": "vm-strict", "minify-exts": []}}
    write(strict, ".nift/config.json", json.dumps(cfg))
    write(strict, ".nift/tracked.json", json.dumps({"tracked": [{"name": "s/0", "title": "S0", "template": "templates/t.html"}]}))
    write(strict, "content/s/0.html", "strict-body\n")
    write(strict, "templates/t.html", "V:$[page.name]:$[page.title]|@content")
    run(strict, "build", "--all")
    sout = pathlib.Path(strict, "public/s/0.html").read_text()
    check("vm-strict output", sout.strip() == "V:s/0:S0|strict-body", sout)
finally:
    shutil.rmtree(strict, ignore_errors=True)

print(f"PASS i386 smoke ({checks} checks)")
