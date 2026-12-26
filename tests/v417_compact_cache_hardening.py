#!/usr/bin/env python3
"""Compact/tracked cache hardening: truncation, corruption, fallback, append log, add/delete."""
import json, os, pathlib, random, shutil, struct, subprocess, sys, tempfile

NIFT = os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift"))
random.seed(417)

def run(cwd, *args, env=None, timeout=30):
    e = os.environ.copy()
    e["NIFT_INFO_PACK_THRESHOLD"] = "10"
    if env:
        e.update(env)
    p = subprocess.run([NIFT, *args], cwd=cwd, env=e, capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        raise AssertionError(f"command failed {args}: {p.stdout}\n{p.stderr}")
    return p

def setup(root, count=30):
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    (root / "content" / "p").mkdir(parents=True, exist_ok=True)
    (root / "templates").mkdir(exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    (root / ".nift" / "config.json").write_text(json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": -1, "incremental-mode": "modified"}}))
    (root / "templates" / "template.html").write_text("T:$[page.title]|@content")
    tracked = []
    for i in range(count):
        tracked.append({"name": f"p/{i}", "title": f"T{i}", "template": "templates/template.html"})
        (root / "content" / "p" / f"{i}.html").write_text(f"body{i}\n")
    (root / ".nift" / "tracked.json").write_text(json.dumps({"tracked": tracked}))

def noop(root):
    out = run(root, "build").stdout
    assert "up to date" in out or "built" in out, out

with tempfile.TemporaryDirectory(prefix="nift-v417-hardening-") as td:
    root = pathlib.Path(td)
    setup(root)
    run(root, "build", "--all")
    run(root, "build")
    cache = root / ".nift" / "public" / "page-cache.bin"
    tracked_cache = root / ".nift" / "public" / "tracked-cache.bin"
    original = cache.read_bytes()
    tracked_original = tracked_cache.read_bytes()
    header_size = 176
    sizes = sorted(set([0, 1, 15, 16, 31, 32, 63, 64, 159, header_size, header_size + 1,
                        len(original) // 2, len(original) - 1, len(original)]))
    for size in sizes:
        cache.write_bytes(original[:size])
        noop(root)
    cache.write_bytes(original)
    # Random mutations across header, tables, records, and file tail.
    for _ in range(120):
        data = bytearray(original)
        mode = random.randrange(3)
        if mode == 0:
            pos = random.randrange(min(len(data), header_size + 4096))
        elif mode == 1:
            pos = random.randrange(len(data))
        else:
            pos = random.randrange(len(data))
        data[pos] ^= 1 << random.randrange(8)
        cache.write_bytes(bytes(data))
        noop(root)
    cache.write_bytes(original)
    # Tracked cache truncations and corruptions (v2 header is 56 bytes).
    for size in list(range(0, 65)) + [len(tracked_original) // 2, len(tracked_original) - 1]:
        tracked_cache.write_bytes(tracked_original[:size])
        noop(root)
    tracked_cache.write_bytes(tracked_original)
    for _ in range(80):
        data = bytearray(tracked_original)
        pos = random.randrange(min(len(data), 512) if random.randrange(2) else len(data))
        data[pos] ^= 1 << random.randrange(8)
        tracked_cache.write_bytes(bytes(data))
        noop(root)
    tracked_cache.write_bytes(tracked_original)
    # Dirty incremental builds append a page-cache delta while preserving the
    # base cache; corrupt/truncate the delta and verify safe fallback/recovery.
    delta = root / ".nift" / "public" / "page-cache-delta.bin"
    (root / "content" / "p" / "4.html").write_text("edited\n")
    out = run(root, "build").stdout
    assert "built p/4" in out, out
    assert delta.is_file() and delta.stat().st_size > 0
    first_delta_size = delta.stat().st_size
    # Multiple sequential delta updates exercise non-8-byte-aligned append tails.
    (root / "content" / "p" / "5.html").write_text("edited5\n")
    out = run(root, "build").stdout
    assert "built p/5" in out, out
    assert (root / "public" / "p" / "5.html").read_text() == "T:T5|edited5"
    (root / "content" / "p" / "6.html").write_text("edited6\n")
    out = run(root, "build").stdout
    assert "built p/6" in out, out
    assert (root / "public" / "p" / "6.html").read_text() == "T:T6|edited6"
    assert "up to date" in run(root, "build").stdout
    assert delta.stat().st_size > first_delta_size
    delta_bytes = delta.read_bytes()
    for cut in [0, 1, len(delta_bytes) - 1, len(delta_bytes) // 2]:
        delta.write_bytes(delta_bytes[:cut])
        noop(root)
        assert (root / "public" / "p" / "5.html").read_text() == "T:T5|edited5"
    if delta.exists():
        for _ in range(40):
            data = bytearray(delta.read_bytes())
            if not data: break
            pos = random.randrange(len(data))
            data[pos] ^= 1 << random.randrange(8)
            delta.write_bytes(bytes(data))
            noop(root)
    delta.write_bytes(b"garbage")
    noop(root)
    # Full rebuild regenerates a valid cache after corruption.
    cache.write_bytes(b"garbage")
    run(root, "build", "--all")
    assert cache.read_bytes().startswith(b"NIFTSTAT1"), "cache not regenerated"
    noop(root)
    # Add/delete path exercises non-aligned record lookup and append updates.
    (root / "content" / "p" / "new.html").write_text("new\n")
    run(root, "track", "p/new", "New", "templates/template.html")
    out = run(root, "build").stdout
    assert "built p/new" in out, out
    actual = (root / "public" / "p" / "new.html").read_text()
    assert actual == "T:New|new", repr(actual)
    out = run(root, "build").stdout
    assert "up to date" in out, out
    run(root, "rm", "p/new")
    out = run(root, "build").stdout
    assert not (root / "public" / "p" / "new.html").exists()
    assert "up to date" in run(root, "build").stdout
    # Clean/incremental output parity after all mutations.
    inc = sorted((str(p.relative_to(root)), p.read_bytes()) for p in (root / "public").rglob("*.html"))
    run(root, "build", "--all")
    clean = sorted((str(p.relative_to(root)), p.read_bytes()) for p in (root / "public").rglob("*.html"))
    assert inc == clean
# Parallel sidecar-cache validation (large-project threshold) must still detect
# added, changed and removed build sidecars on directory-heavy projects.
with tempfile.TemporaryDirectory(prefix="nift-v417-sidecar-parallel-") as sd:
    sroot = pathlib.Path(sd)
    (sroot / ".nift").mkdir(); (sroot / "templates").mkdir(); (sroot / "public").mkdir()
    (sroot / ".nift" / "config.json").write_text(json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": -1, "incremental-mode": "modified"}}))
    (sroot / "templates" / "template.html").write_text("@content")
    tracked = []
    for i in range(30):
        tracked.append({"name": f"d{i}/p", "title": f"D{i}", "template": "templates/template.html"})
        d = sroot / "content" / f"d{i}"; d.mkdir(parents=True)
        (d / "p.html").write_text(f"page{i}")
    (sroot / ".nift" / "tracked.json").write_text(json.dumps({"tracked": tracked}))
    run(sroot, "build", "--all"); run(sroot, "build")
    side = sroot / "content" / "d0" / "p.post-build.f"
    side.write_text('f := file("post.txt")\nf.open("w")\nf.write("2")\nf.save()\nf.close()\n')
    run(sroot, "build")
    assert (sroot / "post.txt").read_text() == "2", "new sidecar not discovered with parallel validation"
    side.write_text('f := file("post.txt")\nf.open("w")\nf.write("3")\nf.save()\nf.close()\n')
    run(sroot, "build")
    assert (sroot / "post.txt").read_text() == "3", "changed sidecar not rerun"
    side.unlink()
    run(sroot, "build")
    assert (sroot / "post.txt").read_text() == "3", "removed sidecar changed output"
print("PASS v417 compact/tracked cache hardening")
