#!/usr/bin/env python3
"""Persistent sidecar-discovery cache contracts."""
import argparse, json, os, pathlib, shutil, subprocess, tempfile, time
ap = argparse.ArgumentParser(); ap.add_argument("--nift", required=True); args = ap.parse_args()
NIFT = str(pathlib.Path(args.nift).resolve())

def run(root, *cmd, ok=True):
    p = subprocess.run([NIFT, *cmd], cwd=root, capture_output=True, text=True)
    if (p.returncode == 0) != ok:
        raise SystemExit(f"nift {' '.join(cmd)} unexpected rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    return p.stdout + p.stderr

def make(root):
    (root/".nift").mkdir(parents=True); (root/"content").mkdir(); (root/"templates").mkdir(); (root/"public").mkdir()
    (root/".nift/config.json").write_text(json.dumps({"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":"templates/t.html","build-threads":2,"incremental-mode":"modified","minify-exts":[]}}))
    tracked = [{"name":"/","title":"Home","template":"templates/t.html"},{"name":"a","title":"A","template":"templates/t.html"}]
    (root/"content/index.html").write_text("home"); (root/"content/a.html").write_text("a")
    for i in range(70):
        tracked.append({"name":f"d{i}/p","title":f"D{i}","template":"templates/t.html"})
        directory = root/f"content/d{i}"; directory.mkdir()
        (directory/"p.html").write_text(f"page {i}")
    (root/".nift/tracked.json").write_text(json.dumps({"tracked":tracked}))
    (root/"templates/t.html").write_text("@content")
    (root/"content/a.pre-build.f").write_text('f := file("pre.txt")\nf.open("w")\nf.write("1")\nf.save()\nf.close()\n')
    # source-sidecar discovery needs the sidecar file itself to be a hook dependency
    (root/"content/a.pre-build.f").write_text('f := file("pre.txt")\nf.open("w")\nf.write("1")\nf.save()\nf.close()\n')

with tempfile.TemporaryDirectory(prefix="nift-sidecar-cache-") as td:
    root = pathlib.Path(td)
    make(root)
    run(root, "build", "--all")
    assert (root/"pre.txt").exists()
    cache = root/".nift/public/sidecar-cache.bin"
    # warm no-op from root and from a subdirectory
    run(root, "build")
    run(root/"content", "build")
    # remove sidecar: directory mtime changes; discovery must drop the hook
    (root/"content/a.pre-build.f").unlink()
    run(root, "build", "--all")
    # add a new sidecar: must be discovered
    (root/"content/a.post-build.f").write_text('f := file("post.txt")\nf.open("w")\nf.write("2")\nf.save()\nf.close()\n')
    run(root, "build")
    assert (root/"post.txt").exists(), "new sidecar not discovered"
    if os.name == "nt":
        # The persistent directory-mtime cache is POSIX-only; Windows uses the
        # generic scanner and must not create derived cache state.
        assert not cache.exists(), "Windows wrote POSIX sidecar cache"
    else:
        assert cache.is_file(), "sidecar cache not written"
        # corrupt cache must fall back and be rewritten
        cache.write_bytes(b"garbage")
        run(root, "build")
        assert cache.is_file() and cache.read_bytes()[:8] == b"NIFTS1\0\0", "cache not recovered"
        # missing cache must be recreated by a build, but read-only commands must
        # not persist derived cache state (they have no build ownership).
        cache.unlink()
        run(root, "status")
        assert not cache.exists(), "status wrote sidecar cache without build ownership"
        run(root, "build")
        assert cache.is_file()
        # a truncated cache with a valid header must be rejected and rebuilt.
        data = cache.read_bytes()
        cache.write_bytes(data[:max(12, len(data)//2)])
        run(root, "build")
        assert cache.is_file() and cache.read_bytes() == data, "truncated cache was not rebuilt"
    # sidecar content change must still invalidate through hook dependency
    (root/"content/a.post-build.f").write_text('f := file("post.txt")\nf.open("w")\nf.write("3")\nf.save()\nf.close()\n')
    time.sleep(0.02)
    run(root, "build")
    assert (root/"post.txt").read_text() == "3"
print("PASS: sidecar discovery cache contracts")
