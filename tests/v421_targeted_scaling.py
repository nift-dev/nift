#!/usr/bin/env python3
"""v4.21 lightweight targeted builds on large (threshold-enabled) projects.

Exercises the v3 tracked cache/index, targeted delta metadata persistence,
lazy full-model materialisation, cache corruption fallbacks, source-stat
validation and interaction with failed-page state.
"""
import argparse, hashlib, json, os, pathlib, shutil, subprocess, sys, tempfile, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--threshold", type=int, default=8)
ARGS = AP.parse_args()
if sys.platform == "win32":
    print("SKIP v421 targeted scaling on Windows (POSIX-only targeted fast path)")
    sys.exit(77)

NIFT = str(pathlib.Path(ARGS.nift).resolve())
THRESHOLD = str(ARGS.threshold)
ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD=THRESHOLD)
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

def run(root, *args, ok=True, env=None, timeout=60):
    e = dict(ENV)
    if env: e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0:
        raise AssertionError(f"{' '.join(args)} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p

def setup(root, count=12, template="T:$[page.title]|@content"):
    (root / "templates").mkdir(parents=True, exist_ok=True)
    (root / "content" / "p").mkdir(parents=True, exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    write(root, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 2, "incremental-mode": "modified"}}))
    write(root, "templates/template.html", template)
    tracked = []
    for i in range(count):
        tracked.append({"name": f"p/{i}", "title": f"T{i}", "template": "templates/template.html"})
        write(root, f"content/p/{i}.html", f"body{i}\n")
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))

def page(root, name):
    return (root / "public" / f"{name}.html").read_text()

def delta(root):
    return root / ".nift/public/page-cache-delta.bin"

def cache(root):
    return root / ".nift/public/page-cache.bin"

def tracked_cache(root):
    return root / ".nift/public/tracked-cache.bin"

def status_clean(root, label):
    out = run(root, "status").stdout
    check(label + ": status clean", "up to date" in out, out)

def run_case(scratch):
    # Baseline targeted fast path after a fully initialised large project.
    root = scratch / "fast"; root.mkdir(); setup(root)
    run(root, "build", "--all")
    check("full: authoritative", (root / ".nift/public/authoritative-metadata").is_file())
    hdr = tracked_cache(root).read_bytes()[:128]
    check("full: V6 tracked cache", hdr[:16].startswith(b"NIFTTRK2") and int.from_bytes(hdr[16:20], "little") == 6)
    original_cache = cache(root).read_bytes()
    out = run(root, "build", "p/1").stdout
    check("targeted: built", "specified files built successfully" in out, out)
    check("targeted: output", page(root, "p/1") == "T:T1|body1", page(root, "p/1"))
    check("targeted: delta written", delta(root).is_file())
    check("targeted: page cache untouched", cache(root).read_bytes() == original_cache)
    status_clean(root, "after targeted")
    # Second targeted build updates the same delta; status remains clean.
    run(root, "build", "p/2")
    check("targeted second: output", page(root, "p/2") == "T:T2|body2")
    check("targeted second: delta grew", delta(root).stat().st_size > 16)
    status_clean(root, "after second targeted")
    # Missing target fails quickly and does not disturb metadata.
    before = delta(root).read_bytes()
    miss = run(root, "build", "p/missing", ok=False)
    check("missing: reported", "not tracking" in miss.stdout and "p/missing" in miss.stdout, miss.stdout)
    check("missing: delta untouched", delta(root).read_bytes() == before)
    status_clean(root, "after missing target")
    # Duplicate requested names keep the explicit error.
    dup = run(root, "build", "p/1", "p/1", ok=False)
    check("duplicate: error", "duplicate tracked name" in dup.stderr, dup.stderr)
    # Mixed existing + missing targets keep the fast path and report the miss.
    mixed = run(root, "build", "p/1", "p/missing-mixed", ok=False)
    check("mixed missing: reports missing", "not tracking" in mixed.stdout and "p/missing-mixed" in mixed.stdout, mixed.stdout)
    check("mixed missing: built existing", "1 of 2 specified files built successfully" in mixed.stdout, mixed.stdout)
    status_clean(root, "after mixed missing")
    # Dirty global incremental build appends a page-cache delta while
    # preserving the base cache and earlier targeted outputs.
    write(root, "content/p/3.html", "edited3\n")
    run(root, "build")
    check("dirty global: rebuilt edit", page(root, "p/3") == "T:T3|edited3")
    check("dirty global: delta retained", delta(root).is_file())
    check("dirty global: base cache preserved", cache(root).read_bytes() == original_cache)
    check("dirty global: targeted outputs retained", page(root, "p/1") == "T:T1|body1" and page(root, "p/2") == "T:T2|body2")
    status_clean(root, "after dirty global")

    # Tracked-name @path lookup resolves from the index without materialising.
    paths = scratch / "paths"; paths.mkdir(); setup(paths, template="L:@path('p/2')|@content")
    run(paths, "build", "--all")
    run(paths, "build", "p/1")
    check("path lookup: output", "./2.html" in page(paths, "p/1"), page(paths, "p/1"))
    check("path lookup: stayed partial", delta(paths).is_file())
    status_clean(paths, "path lookup")

    # Global project model / hierarchy accesses materialise full tracking safely.
    for kind, template, expect in (
        ("project", "N:$[project.files.size()]|@content", "N:12|body4"),
        ("hierarchy", "S:$[page.siblings.size()]|@content", "S:11|body4"),
    ):
        g = scratch / kind; g.mkdir(); setup(g, template=template)
        if kind == "hierarchy":
            data = json.loads((g / ".nift/tracked.json").read_text())
            data["tracked"].append({"name": "p", "title": "P", "template": "templates/template.html"})
            write(g, ".nift/tracked.json", json.dumps(data))
            write(g, "content/p.html", "parent\n")
        run(g, "build", "--all")
        run(g, "build", "p/4")
        check(f"{kind}: output", expect in page(g, "p/4"), page(g, "p/4"))
        status_clean(g, kind)
        # Full clean equivalence.
        write(g, "content/p/4.html", "again4\n")
        run(g, "build")
        check(f"{kind}: incremental parity", page(g, "p/4") == (f"N:12|again4" if kind == "project" else "S:11|again4"), page(g, "p/4"))

    # Corrupt delta heals on the next targeted append and never loses updates.
    d = scratch / "delta-corrupt"; d.mkdir(); setup(d)
    run(d, "build", "--all"); run(d, "build", "p/1")
    data = bytearray(delta(d).read_bytes())
    data[-1] ^= 0x7f
    delta(d).write_bytes(bytes(data))
    # Corrupt delta makes full validation fall back, then a new targeted build heals.
    run(d, "build", "p/2")
    status_clean(d, "delta corrupt healed")
    check("delta corrupt: old output", page(d, "p/1") == "T:T1|body1")
    # Header garbage.
    delta(d).write_bytes(b"garbage")
    run(d, "build", "p/1")
    status_clean(d, "delta header garbage healed")

    # Corrupt tracked-cache record/template falls back to full and stays correct.
    tc = scratch / "tracked-corrupt"; tc.mkdir(); setup(tc)
    run(tc, "build", "--all")
    raw = bytearray(tracked_cache(tc).read_bytes())
    pos = raw.find(b"templates/template.html")
    check("tc corrupt: template present", pos > 0)
    raw[pos + 10] = ord("X")
    tracked_cache(tc).write_bytes(bytes(raw))
    run(tc, "build", "p/1")
    check("tc corrupt: output uses source template", page(tc, "p/1") == "T:T1|body1", page(tc, "p/1"))
    status_clean(tc, "tracked cache corrupt")

    # Manual tracked.json edit preserving size and mtime is not trusted blindly.
    e = scratch / "edit"; e.mkdir(); setup(e)
    run(e, "build", "--all")
    src = e / ".nift/tracked.json"
    st = src.stat()
    text = src.read_text().replace('"title": "T1"', '"title": "U1"')
    check("edit: same size", len(text.encode()) == st.st_size)
    src.write_text(text)
    os.utime(src, ns=(st.st_atime_ns, st.st_mtime_ns))
    run(e, "build", "p/1")
    check("edit: new title used", page(e, "p/1") == "T:U1|body1", page(e, "p/1"))
    status_clean(e, "tracked edit preserved mtime")

    # Added per-page sidecar is discovered for a targeted build.
    h = scratch / "sidecar"; h.mkdir(); setup(h)
    run(h, "build", "--all")
    write(h, "content/p/1.pre-build.f", "f := file('hook.txt')\nf.open('w')\nf.write('ran')\nf.save()\nf.close()\n")
    run(h, "build", "p/1")
    check("sidecar: ran", (h / "hook.txt").is_file() and (h / "hook.txt").read_text() == "ran")

    # Damaged failed-page state falls back safely instead of dropping entries.
    f = scratch / "failed"; f.mkdir(); setup(f)
    run(f, "build", "--all")
    write(f, ".nift/failed.json", "{not json")
    run(f, "build", "p/1")
    check("failed corrupt: output", page(f, "p/1") == "T:T1|body1")
    # A damaged list conservatively marks every page failed; the target build
    # fixes only its own page, and a full build clears the rest.
    st = run(f, "status").stdout
    check("failed corrupt: others remain marked", "need rebuilding" in st, st)
    run(f, "build")
    status_clean(f, "failed corrupt recovered")
    # A targeted build preserves another page's failed entry.
    write(f, "content/p/5.html", "$[definitely_missing_function()]\n")
    run(f, "build", "p/5", ok=False)
    check("failed list: entry recorded", '"p/5"' in (f / ".nift/failed.json").read_text())
    run(f, "build", "p/1")
    check("failed list: other entry preserved", '"p/5"' in (f / ".nift/failed.json").read_text(), (f / ".nift/failed.json").read_text())
    write(f, "content/p/5.html", "fixed5\n")
    out = run(f, "build").stdout
    check("failed list: repaired by full build", "p/5" in out and page(f, "p/5") == "T:T5|fixed5", out)
    check("failed list: cleared", not (f / ".nift/failed.json").exists())

    # Removal of tracked cache falls back to the full reader and recreates V6.
    r = scratch / "nocache"; r.mkdir(); setup(r)
    run(r, "build", "--all")
    tracked_cache(r).unlink()
    run(r, "build", "p/1")
    check("nocache: output", page(r, "p/1") == "T:T1|body1")
    check("nocache: V6 recreated", tracked_cache(r).read_bytes()[16:20] == (6).to_bytes(4, "little"))

    # Content-only tracked entries (omitted template) use the targeted fast path.
    co = scratch / "content-only"; co.mkdir(); setup(co)
    data = json.loads((co/".nift/tracked.json").read_text())
    for entry in data["tracked"]:
        entry.pop("template", None)
    write(co, ".nift/tracked.json", json.dumps(data))
    write(co, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 2, "incremental-mode": "modified"}}))
    run(co, "build", "--all")
    before_cache = cache(co).read_bytes()
    run(co, "build", "p/1")
    check("content-only: output", page(co, "p/1") == "body1\n")
    check("content-only: delta used", delta(co).is_file() and cache(co).read_bytes() == before_cache)
    status_clean(co, "content-only")

    # Corrupted page-cache payload with an intact header: targeted build does
    # not trust old page metadata and still produces correct output; a later
    # full open detects the corruption and repairs metadata rather than
    # accepting stale output as current.
    pc = scratch / "pagecache-corrupt"; pc.mkdir(); setup(pc)
    run(pc, "build", "--all")
    p2_before = page(pc, "p/2")
    # Leave a recognisably stale output, change the source, and corrupt the
    # page-cache payload while keeping its header intact.
    write(pc, "public/p/1.html", "STALE-SENTINEL\n")
    write(pc, "content/p/1.html", "fresh-after-corrupt\n")
    raw_pc = bytearray(cache(pc).read_bytes())
    raw_pc[len(raw_pc) // 2] ^= 0x5a
    cache(pc).write_bytes(bytes(raw_pc))
    run(pc, "build", "p/1")
    check("pagecache corrupt: stale output replaced", page(pc, "p/1") == "T:T1|fresh-after-corrupt", page(pc, "p/1"))
    check("pagecache corrupt: unrelated output preserved", page(pc, "p/2") == p2_before)
    st = run(pc, "status").stdout
    check("pagecache corrupt: detected by full open", "up to date" not in st and ("corrupt" in st or "need rebuilding" in st), st)
    run(pc, "build")
    check("pagecache corrupt: repaired output", page(pc, "p/1") == "T:T1|fresh-after-corrupt")
    check("pagecache corrupt: unrelated output still preserved", page(pc, "p/2") == p2_before)
    status_clean(pc, "pagecache corrupt repaired")

    # Corrupted index-indices must fall back, never resolve an existing target
    # as "not tracking".
    import struct
    idxd = scratch / "index-indices"; idxd.mkdir(); setup(idxd)
    run(idxd, "build", "--all")
    raw = bytearray(tracked_cache(idxd).read_bytes())
    count = struct.unpack_from("<I", raw, 48)[0]
    index_offset = struct.unpack_from("<Q", raw, 112)[0]
    block_count = (count + 63) // 64
    indices_offset = index_offset + count * 8 + block_count * 8
    wanted = 1469598103934665603
    for ch in b"p/1":
        wanted ^= ch; wanted = (wanted * 1099511628211) & ((1 << 64) - 1)
    lo, hi = 0, count
    while lo < hi:
        mid = (lo + hi) // 2
        hval = struct.unpack_from("<Q", raw, index_offset + mid * 8)[0]
        if hval < wanted: lo = mid + 1
        else: hi = mid
    check("index-indices: found slot", lo < count and struct.unpack_from("<Q", raw, index_offset + lo * 8)[0] == wanted)
    struct.pack_into("<I", raw, indices_offset + lo * 4, 0)
    tracked_cache(idxd).write_bytes(bytes(raw))
    out = run(idxd, "build", "p/1", ok=True).stdout
    check("index-indices corrupt: not treated as missing", "not tracking" not in out and page(idxd, "p/1") == "T:T1|body1", out)
    status_clean(idxd, "index-indices corrupt")

for name in ("run_case",):
    with tempfile.TemporaryDirectory(prefix="nift-v421-targeted-") as td:
        run_case(pathlib.Path(td))
print(f"PASS v421 targeted scaling ({CHECKS} checks)")
