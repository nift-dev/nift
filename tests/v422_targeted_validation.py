#!/usr/bin/env python3
"""v4.22 targeted-build tracking validation: fast metadata path, full-digest
fallback, transactional witness and adversarial source-change contracts."""
import argparse, json, os, pathlib, re, shutil, struct, subprocess, sys, tempfile, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--threshold", type=int, default=8)
ARGS = AP.parse_args()
if sys.platform == "win32":
    print("SKIP v422 targeted validation on Windows (POSIX targeted fast path)")
    sys.exit(77)
NIFT = str(pathlib.Path(ARGS.nift).resolve())
ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD=str(ARGS.threshold))
CHECKS = 0

def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError(f"{label}: {detail}")

def write(root, rel, text):
    p = root / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)

def run(root, *args, ok=True, env=None, timeout=120):
    e = dict(ENV)
    if env: e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0:
        raise AssertionError(f"{' '.join(args)} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p

def validation(stderr):
    m = re.search(r"NIFT_TRACKED_STATS validation=([a-z-]+)", stderr)
    return m.group(1) if m else None

def setup(root, count=12, pad_bytes=0, mode="modified"):
    (root / "templates").mkdir(parents=True, exist_ok=True)
    (root / "content" / "p").mkdir(parents=True, exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    write(root, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 2, "incremental-mode": mode}}))
    write(root, "templates/template.html", "T:$[page.title]|@content")
    tracked = []
    for i in range(count):
        tracked.append({"name": f"p/{i}", "title": f"T{i}", "template": "templates/template.html"})
        write(root, f"content/p/{i}.html", f"body{i}\n")
    if pad_bytes:
        # JSON whitespace padding puts later entries outside any fixed sampled window.
        blob = '{"tracked":[' + " " * pad_bytes + ",".join(json.dumps(x) for x in tracked) + "]}\n"
        write(root, ".nift/tracked.json", blob)
    else:
        write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))

def page(root, name): return (root / "public" / f"{name}.html").read_text()
def cache(root): return root / ".nift/public/tracked-cache.bin"

def settle_source(root):
    # Make the source stamp comfortably older than the cache generation so the
    # metadata fast path is eligible without a racy window.
    src = root / ".nift/tracked.json"
    st = src.stat()
    old = st.st_mtime_ns - 5_000_000_000
    os.utime(src, ns=(st.st_atime_ns, old))
    # ctime cannot be set; wait out the conservative race window once.
    time.sleep(2.15)

def fast_and_full(scratch):
    root = scratch / "fast"; root.mkdir(); setup(root); settle_source(root)
    run(root, "build", "--all")
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("fast: targeted warm uses metadata fast path", validation(out.stderr) == "metadata-fast-path", out.stderr)
    check("fast: output correct", page(root, "p/1") == "T:T1|body1")
    # Forced full validation always hashes the source.
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1", "NIFT_TRACKED_FULL_VALIDATE": "1"})
    check("force-full: full digest used", validation(out.stderr) == "full-digest", out.stderr)
    check("force-full: output correct", page(root, "p/1") == "T:T1|body1")
    # Same-size timestamp-preserving edit after the fast path must be caught.
    src = root / ".nift/tracked.json"; st = src.stat()
    text = src.read_text().replace('"title": "T1"', '"title": "U1"')
    check("edit: same size", len(text.encode()) == st.st_size)
    src.write_text(text)
    os.utime(src, ns=(st.st_atime_ns, st.st_mtime_ns))
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("edit: metadata change avoids fast path", validation(out.stderr) != "metadata-fast-path", out.stderr)
    check("edit: new title used", page(root, "p/1") == "T:U1|body1", page(root, "p/1"))
    # No stale fast path remains after the mismatch fallback/rewrite.
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("edit: post-upgrade validation succeeds", page(root, "p/1") == "T:U1|body1")

def outside_sampled(scratch):
    root = scratch / "large"; root.mkdir(); setup(root, count=100, pad_bytes=17_000_000); settle_source(root)
    run(root, "build", "--all")
    out = run(root, "build", "p/99", env={"NIFT_TRACKED_STATS": "1"})
    check("large: fast path", validation(out.stderr) == "metadata-fast-path", out.stderr)
    src = root / ".nift/tracked.json"; st = src.stat()
    text = src.read_text().replace('"title": "T99"', '"title": "Z99"')
    check("large: same size", len(text.encode()) == st.st_size)
    src.write_text(text)
    os.utime(src, ns=(st.st_atime_ns, st.st_mtime_ns))
    out = run(root, "build", "p/99", env={"NIFT_TRACKED_STATS": "1"})
    check("large: outside-sample edit detected", validation(out.stderr) != "metadata-fast-path" and page(root, "p/99") == "T:Z99|body99", out.stdout + out.stderr)

def graph_and_recovery(scratch):
    root = scratch / "graph"; root.mkdir(); setup(root); settle_source(root)
    run(root, "build", "--all")
    # Added page.
    data = json.loads((root / ".nift/tracked.json").read_text())
    data["tracked"].append({"name": "p/new", "title": "NEW", "template": "templates/template.html"})
    write(root, ".nift/tracked.json", json.dumps(data))
    write(root, "content/p/new.html", "newbody\n")
    out = run(root, "build", "p/new", env={"NIFT_TRACKED_STATS": "1"})
    check("added: detected and built", validation(out.stderr) != "metadata-fast-path" and page(root, "p/new") == "T:NEW|newbody", out.stdout + out.stderr)
    # Renamed/deleted page: old name no longer tracked, new works.
    data["tracked"][-1]["name"] = "p/renamed"
    write(root, ".nift/tracked.json", json.dumps(data))
    write(root, "content/p/renamed.html", "renamed\n")
    miss = run(root, "build", "p/new", ok=False)
    check("deleted/renamed: old target not tracking", "not tracking" in miss.stdout, miss.stdout)
    out = run(root, "build", "p/renamed")
    check("deleted/renamed: new target built", page(root, "p/renamed") == "T:NEW|renamed", out.stdout)
    # Corrupt tracked-cache index block -> fallback full loader, correct output.
    raw = bytearray(cache(root).read_bytes())
    # Header: index offset at 112; corrupt an index hash byte near the middle.
    index_offset = struct.unpack_from("<Q", raw, 112)[0]
    raw[index_offset + 8] ^= 0x33
    cache(root).write_bytes(bytes(raw))
    out = run(root, "build", "p/1")
    check("corrupt index: falls back correctly", page(root, "p/1") == "T:T1|body1", out.stdout + out.stderr)
    # Truncated cache -> fallback and regeneration.
    cache(root).write_bytes(cache(root).read_bytes()[:64])
    out = run(root, "build", "p/2")
    check("truncated cache: output correct", page(root, "p/2") == "T:T2|body2")
    check("truncated cache: regenerated", cache(root).stat().st_size > 512)
    # Old cache generation (v4.21 upgrade simulation: zero generation + no witness)
    # must force full digest, not trust stale metadata.
    raw = bytearray(cache(root).read_bytes())
    struct.pack_into("<I", raw, 76, 0); struct.pack_into("<I", raw, 92, 0)
    cache(root).write_bytes(bytes(raw))
    witness = root / ".nift/public/tracked-validation.bin"
    if witness.exists(): witness.unlink()
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("upgrade: unknown generation forces full digest", validation(out.stderr) == "full-digest", out.stderr)
    check("upgrade: output correct", page(root, "p/1") == "T:T1|body1")
    # Corrupt witness cannot authorize a changed source.
    witness = root / ".nift/public/tracked-validation.bin"
    if witness.exists(): witness.write_bytes(b"garbage")
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("witness corrupt: still validates", page(root, "p/1") == "T:T1|body1")

def tracked_cache_reuse(scratch):
    # Full opens must actually reuse the V5 tracked cache: the write-side
    # payload checksum must agree with the full-file reader. A rejected cache
    # re-parses tracked.json and atomically replaces the cache on every run.
    root = scratch / "reuse"; root.mkdir(); setup(root, count=40); settle_source(root)
    run(root, "build", "--all")
    cache_path = cache(root)
    check("reuse: cache exists", cache_path.is_file())
    before = cache_path.stat()
    run(root, "status")
    after_status = cache_path.stat()
    check("reuse: status reuses cache inode", after_status.st_ino == before.st_ino, (before.st_ino, after_status.st_ino))
    check("reuse: status leaves cache untouched", after_status.st_mtime_ns == before.st_mtime_ns, (before.st_mtime_ns, after_status.st_mtime_ns))
    run(root, "build")
    after_build = cache_path.stat()
    check("reuse: no-op build reuses cache inode", after_build.st_ino == before.st_ino, (before.st_ino, after_build.st_ino))
    check("reuse: no-op build leaves cache untouched", after_build.st_mtime_ns == before.st_mtime_ns)
    # A changed source still invalidates the cache and rebuilds it once.
    src = root / ".nift/tracked.json"
    data = json.loads(src.read_text())
    data["tracked"][0]["title"] = "REUSED"
    write(root, ".nift/tracked.json", json.dumps(data))
    run(root, "build")
    changed = cache_path.stat()
    check("reuse: source edit rewrites cache", changed.st_ino != before.st_ino or changed.st_mtime_ns != before.st_mtime_ns)
    stable = cache_path.stat()
    run(root, "status")
    check("reuse: rewritten cache reused", cache_path.stat().st_ino == stable.st_ino)
    check("reuse: edited title reflected", page(root, "p/0") == "T:REUSED|body0")
    # Full open must validate source content, not just metadata: a same-size
    # timestamp-preserving edit invalidates the cache and reports the page.
    src = root / ".nift/tracked.json"
    st = src.stat()
    text = src.read_text().replace('"title": "T1"', '"title": "U1"')
    check("reuse: same-size edit", len(text.encode()) == st.st_size)
    src.write_text(text)
    os.utime(src, ns=(st.st_atime_ns, st.st_mtime_ns))
    status = run(root, "status").stdout
    check("reuse: full open digest detects edit", "p/1" in status and "up to date" not in status, status)
    out = run(root, "build")
    check("reuse: edit rebuilt", "built p/1" in out.stdout and page(root, "p/1") == "T:U1|body1", out.stdout)

def relocation_and_modes(scratch):
    root = scratch / "reloc"; root.mkdir(); setup(root); settle_source(root)
    run(root, "build", "--all")
    dst = scratch / "reloc-copy"; shutil.copytree(root, dst, copy_function=shutil.copy2)
    out = run(dst, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("relocation: changed ctime avoids fast path", validation(out.stderr) != "metadata-fast-path", out.stderr)
    check("relocation: output correct", page(dst, "p/1") == "T:T1|body1")
    # Target then global: both remain correct after a source edit.
    src = dst / ".nift/tracked.json"; data = json.loads(src.read_text())
    data["tracked"][2]["title"] = "G2"; write(dst, ".nift/tracked.json", json.dumps(data))
    out = run(dst, "build", "p/2")
    check("target edit: updated", page(dst, "p/2") == "T:G2|body2", out.stdout)
    out = run(dst, "build")
    check("target->global: no stale output", page(dst, "p/2") == "T:G2|body2")
    # Modes: hash and hybrid use the same targeted loader/validation contract.
    for mode in ("hash", "hybrid"):
        m = scratch / f"mode-{mode}"; m.mkdir(); setup(m, mode=mode); settle_source(m)
        run(m, "build", "--all")
        out = run(m, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
        check(f"{mode}: targeted fast path", validation(out.stderr) == "metadata-fast-path", out.stderr)
        check(f"{mode}: output correct", page(m, "p/1") == "T:T1|body1")

def global_load_witness(scratch):
    root = scratch / "global-witness"; root.mkdir(); setup(root, count=40)
    run(root, "build", "--all")
    witness = root / ".nift/public/tracked-validation.bin"
    check("global witness: initial build does not record witness", not witness.exists())
    time.sleep(2.2)
    out = run(root, "build", env={"NIFT_TRACKED_STATS": "1"})
    check("global witness: settled build uses full digest", validation(out.stderr) == "full-digest", out.stderr)
    check("global witness: settled build records witness", witness.is_file())
    out = run(root, "build", env={"NIFT_TRACKED_STATS": "1"})
    check("global witness: witness fast path", validation(out.stderr) == "metadata-fast-path", out.stderr)
    # Corrupt witness cannot authorize a changed source and revalidates.
    witness.write_bytes(b"garbage")
    out = run(root, "build", env={"NIFT_TRACKED_STATS": "1"})
    check("global witness: corrupt witness revalidates", validation(out.stderr) == "full-digest", out.stderr)
    # Timestamp-preserving source edit still invalidates through ctime/digest.
    src = root / ".nift/tracked.json"
    st = src.stat()
    text = src.read_text().replace('"title": "T1"', '"title": "U1"')
    check("global witness: same-size edit", len(text.encode()) == st.st_size)
    src.write_text(text)
    os.utime(src, ns=(st.st_atime_ns, st.st_mtime_ns))
    out = run(root, "build", env={"NIFT_TRACKED_STATS": "1"})
    check("global witness: tamper detected", validation(out.stderr) == "full-digest-mismatch", out.stderr)
    check("global witness: tamper rebuilt", "built p/1" in out.stdout and page(root, "p/1") == "T:U1|body1", out.stdout)
    # Explicit full validation bypasses settled metadata/witness shortcuts.
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1", "NIFT_TRACKED_FULL_VALIDATE": "1"})
    check("global witness: forced full validation", validation(out.stderr) == "full-digest", out.stderr)
    check("global witness: forced validation output", page(root, "p/1") == "T:U1|body1")
    # Header source-stamp mismatch is rejected even before witness/digest reuse.
    raw = bytearray(cache(root).read_bytes())
    struct.pack_into("<q", raw, 64, struct.unpack_from("<q", raw, 64)[0] ^ 1)
    cache(root).write_bytes(bytes(raw))
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("global stamp: corrupt header mtime rejected",
          validation(out.stderr) != "metadata-fast-path" and page(root, "p/1") == "T:U1|body1", out.stderr)
    # Implausible future cache generation is ignored.
    raw = bytearray(cache(root).read_bytes())
    struct.pack_into("<I", raw, 76, 0xffffffff); struct.pack_into("<I", raw, 92, 0xffffffff)
    cache(root).write_bytes(bytes(raw))
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("global generation: future generation rejected",
          validation(out.stderr) != "metadata-fast-path" and page(root, "p/1") == "T:U1|body1", out.stderr)
    # Forced validation also disables the overlay shortcut.
    run(root, "track", "p/overlay", "Overlay", "templates/template.html")
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1", "NIFT_TRACKED_FULL_VALIDATE": "1"})
    check("global overlay: forced validation not metadata fast",
          validation(out.stderr) != "metadata-fast-path" and page(root, "p/1") == "T:U1|body1", out.stderr)

with tempfile.TemporaryDirectory(prefix="nift-v422-targeted-") as td:
    scratch = pathlib.Path(td)
    fast_and_full(scratch)
    outside_sampled(scratch)
    graph_and_recovery(scratch)
    tracked_cache_reuse(scratch)
    relocation_and_modes(scratch)
    global_load_witness(scratch)
print(f"PASS v422 targeted validation ({CHECKS} checks)")
