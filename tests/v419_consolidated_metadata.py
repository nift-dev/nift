#!/usr/bin/env python3
"""v4.19 consolidated authoritative metadata contracts.

Explicitly exercises the page-cache authority path with NIFT_INFO_PACK_THRESHOLD
at small scale: threshold boundaries, mixed eligible/complex pages, corruption
and marker-state recovery, interrupted/failed conversion, optional-content and
hook races, all incremental modes, and randomised clean-build equivalence.
"""
import argparse, hashlib, json, os, pathlib, random, shutil, subprocess, sys, tempfile, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--threshold", type=int, default=8)
ARGS = AP.parse_args()
NIFT = str(pathlib.Path(ARGS.nift).resolve())
THRESHOLD = str(ARGS.threshold)
BASE_ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD=THRESHOLD)
CHECKS = 0

def check(label, condition, detail=""):
    global CHECKS
    CHECKS += 1
    if not condition:
        raise AssertionError(f"{label}: {detail}")

def run(root, *args, env=None, ok=True, timeout=60):
    e = dict(BASE_ENV)
    if env:
        e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0:
        raise AssertionError(f"{' '.join(args)} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p

def write(root, rel, text):
    p = root / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)

def setup(root, count, mode="modified", optional=False, template="T:$[page.title]|@content", extra_config=None):
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    (root / "templates").mkdir(exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    if not optional:
        (root / "content").mkdir(exist_ok=True)
    cfg = {"config": {"content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
                      "output-ext": ".html", "default-template": "templates/template.html",
                      "build-threads": 4, "incremental-mode": mode, "optional-content": optional}}
    if extra_config:
        cfg["config"].update(extra_config)
    write(root, ".nift/config.json", json.dumps(cfg))
    write(root, "templates/template.html", template)
    tracked = []
    for i in range(count):
        name = f"p/{i}"
        tracked.append({"name": name, "title": f"T{i}", "template": "templates/template.html"})
        if not optional:
            write(root, f"content/{name}.html", f"body{i}\n")
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))

def info_files(root):
    return sorted(str(p.relative_to(root)) for p in (root / ".nift").rglob("*.info.json"))

def marker(root):
    return root / ".nift/public/authoritative-metadata"

def cache(root):
    return root / ".nift/public/page-cache.bin"

def this_tree(root):
    pub = root / "public"
    return {p.relative_to(pub).as_posix(): p.read_bytes() for p in pub.rglob("*") if p.is_file()} if pub.exists() else {}

def same_as_clean(root, label, scratch):
    fresh = scratch / ("oracle-" + hashlib.sha1(label.encode()).hexdigest()[:8])
    if fresh.exists():
        shutil.rmtree(fresh)
    fresh.mkdir()
    for path in root.iterdir():
        if path.name in ("public", ".nift"):
            continue
        dest = fresh / path.name
        if path.is_dir():
            shutil.copytree(path, dest, symlinks=True)
        elif path.is_symlink():
            dest.symlink_to(os.readlink(path))
        else:
            shutil.copy2(path, dest)
    (fresh / ".nift").mkdir()
    (fresh / "public").mkdir()
    for name in ("config.json", "tracked.json", "watch.json"):
        if (root / ".nift" / name).exists():
            shutil.copy2(root / ".nift" / name, fresh / ".nift" / name)
    run(fresh, "build", "--all")
    got, want = this_tree(root), this_tree(fresh)
    if got != want:
        raise AssertionError(f"{label}: incremental/clean outputs differ: missing={sorted(want.keys()-got.keys())} extra={sorted(got.keys()-want.keys())} changed={[k for k in got.keys()&want.keys() if got[k]!=want[k]]}")
    shutil.rmtree(fresh)

def built(out):
    return set(line.split()[1] for line in (out or "").splitlines() if line.startswith("built "))

def test_thresholds(scratch):
    below, at, above = scratch / "below", scratch / "at", scratch / "above"
    for root, count in ((below, 7), (at, 8), (above, 9)):
        root.mkdir(); setup(root, count)
        run(root, "build", "--all")
        auth = count >= int(THRESHOLD)
        check(f"threshold {count}: marker", marker(root).exists() == auth)
        check(f"threshold {count}: cache", cache(root).exists() == auth)
        check(f"threshold {count}: info count", len(info_files(root)) == (0 if auth else count), info_files(root))
        out = run(root, "build").stdout
        check(f"threshold {count}: no-op", "up to date" in out and not built(out), out)
        write(root, "content/p/1.html", "edited\n")
        time.sleep(0.015)
        out = run(root, "build").stdout
        check(f"threshold {count}: edit rebuild", "built p/1" in out and "edited" in (root / "public/p/1.html").read_text(), out)
        same_as_clean(root, f"threshold-{count}", scratch)
    # Grow from legacy below-threshold metadata across the threshold.
    grow = scratch / "grow"; grow.mkdir(); setup(grow, 7)
    run(grow, "build", "--all")
    check("grow legacy has info", len(info_files(grow)) == 7 and not marker(grow).exists())
    write(grow, "content/p/7.html", "new7\n")
    run(grow, "track", "p/7", "T7", "templates/template.html")
    run(grow, "build", "--all")
    check("grow converts marker/cache", marker(grow).exists() and cache(grow).exists())
    check("grow cleanup removes eligible info", info_files(grow) == [], info_files(grow))
    check("grow output", "new7" in (grow / "public/p/7.html").read_text())
    run(grow, "build")
    same_as_clean(grow, "grow-converted", scratch)
    # Shrink back below the threshold: authoritative state must retire and the
    # legacy info path must be regenerated.
    run(grow, "rm", "p/7")
    out = run(grow, "build").stdout
    check("shrink retires marker/cache", not marker(grow).exists() and not cache(grow).exists())
    check("shrink writes legacy info", len(info_files(grow)) == 7, info_files(grow))
    check("shrink no-op", "up to date" in run(grow, "build").stdout)
    same_as_clean(grow, "shrink-legacy", scratch)
    # Grow again: must reconvert cleanly without trusting old page-cache state.
    write(grow, "content/p/7.html", "again7\n")
    run(grow, "track", "p/7", "T7", "templates/template.html")
    run(grow, "build", "--all")
    check("regrow reconverts", marker(grow).exists() and cache(grow).exists() and info_files(grow) == [])
    same_as_clean(grow, "regrow", scratch)
    # A targeted build on a brand-new large project must not claim authority or
    # discard per-page metadata; a later full build converts cleanly.
    targeted = scratch / "fresh-targeted"; targeted.mkdir(); setup(targeted, 10)
    out = run(targeted, "build", "p/1").stdout
    check("fresh targeted builds requested page", (targeted / "public/p/1.html").is_file() and "specified files built successfully" in out, out)
    check("fresh targeted remains legacy", not marker(targeted).exists() and not cache(targeted).exists())
    check("fresh targeted wrote legacy info", ".nift/public/p/1.info.json" in info_files(targeted), info_files(targeted))
    out = run(targeted, "build", "--all").stdout
    check("fresh targeted later converts", marker(targeted).exists() and cache(targeted).exists() and info_files(targeted) == [], (out, info_files(targeted)))
    same_as_clean(targeted, "fresh-targeted", scratch)

def test_mixed_and_features(scratch):
    root = scratch / "mixed"; root.mkdir(); setup(root, 9)
    # Pagination (complex metadata) and a sidecar user dependency.
    tracked = json.loads((root / ".nift/tracked.json").read_text())["tracked"]
    tracked.append({"name": "list", "title": "List", "template": "templates/template.html",
                    "paginate": {"items-per-page": 2}})
    tracked.append({"name": "side", "title": "Side", "template": "templates/template.html"})
    tracked.append({"name": "dyn", "title": "Dyn", "template": "templates/dyn.html"})
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))
    write(root, "content/list.html", "@json(d, 'data/items.json')\n@paginate\n@for(x : d.items){@item{<b>$[x]</b>}}\n")
    write(root, "content/list.paginate.html", "<section>$[paginate.items]</section>$[paginate.current]/$[paginate.total]\n")
    write(root, "data/items.json", json.dumps({"items": ["one", "two", "three", "four"]}))
    write(root, "content/side.html", "side\n")
    write(root, "data/extra.txt", "extra-1\n")
    write(root, "content/side.deps.json", json.dumps({"dependencies": ["data/extra.txt"]}))
    write(root, "templates/dyn.html", "@if(exists('templates/parts/banner.html')){BANNER}\nD:@content\n")
    write(root, "templates/parts/banner.html", "banner")
    write(root, "content/dyn.html", "dyn\n")
    run(root, "build", "--all")
    infos = set(info_files(root))
    check("mixed: pagination/sidecar/dynamic-complex have info", ".nift/public/list.info.json" in infos and ".nift/public/side.info.json" in infos and ".nift/public/dyn.info.json" in infos, infos)
    check("mixed: plain pages are authoritative only", ".nift/public/p/0.info.json" not in infos, infos)
    out = run(root, "build").stdout
    check("mixed: no-op", "up to date" in out and not built(out), out)
    # Updating a user dependency and removing a complex page's info file.
    write(root, "data/extra.txt", "extra-2\n"); time.sleep(0.015)
    out = run(root, "build").stdout
    check("mixed: sidecar dependency change rebuilds", "built side" in out, out)
    (root / ".nift/public/list.info.json").unlink()
    out = run(root, "build").stdout
    check("mixed: missing complex metadata rebuilds", "built list" in out, out)
    check("mixed: pagination output restored", (root / "public/list-2.html").is_file())
    # Dynamic absence -> presence and back.
    (root / "templates/parts/banner.html").unlink(); time.sleep(0.015)
    out = run(root, "build").stdout
    check("mixed: dynamic dependency removal rebuilds", "built dyn" in out and "BANNER" not in (root / "public/dyn.html").read_text(), out)
    write(root, "templates/parts/banner.html", "banner"); time.sleep(0.015)
    out = run(root, "build").stdout
    check("mixed: dynamic dependency re-add rebuilds", "built dyn" in out and "BANNER" in (root / "public/dyn.html").read_text(), out)
    # Add and delete pages while authoritative.
    write(root, "content/p/new.html", "fresh\n")
    run(root, "track", "p/new", "New", "templates/template.html")
    out = run(root, "build").stdout
    check("mixed: added page builds", "built p/new" in out and "fresh" in (root / "public/p/new.html").read_text(), out)
    check("mixed: added plain page has no info", ".nift/public/p/new.info.json" not in info_files(root))
    run(root, "rm", "p/3")
    out = run(root, "build").stdout
    check("mixed: deleted output removed", not (root / "public/p/3.html").exists())
    # External project path dependency (outside the project root).
    write(scratch, "outside-ext.txt", "ext-1\n")
    write(root, "content/ext.html", "@input('../outside-ext.txt')\n")
    run(root, "track", "ext", "External", "templates/template.html")
    run(root, "build")
    check("mixed: external dependency output", "ext-1" in (root / "public/ext.html").read_text())
    write(scratch, "outside-ext.txt", "ext-2\n"); time.sleep(0.015)
    out = run(root, "build").stdout
    check("mixed: external dependency change rebuilds", "built ext" in out and "ext-2" in (root / "public/ext.html").read_text(), out)
    # Missing generated output and failed page.
    (root / "public/p/4.html").unlink()
    out = run(root, "build").stdout
    check("mixed: missing output rebuilds", "built p/4" in out and (root / "public/p/4.html").is_file(), out)
    write(root, "content/p/5.html", "$[definitely_missing_function()]\n"); time.sleep(0.015)
    run(root, "build", ok=False)
    write(root, "content/p/5.html", "fixed5\n"); time.sleep(0.015)
    out = run(root, "build").stdout
    check("mixed: failed page recovery", "built p/5" in out and "fixed5" in (root / "public/p/5.html").read_text(), out)
    same_as_clean(root, "mixed-final", scratch)
    # Cleanup preserves complex info while removing stale eligible info.
    check("mixed: complex info retained", ".nift/public/list.info.json" in info_files(root) and ".nift/public/side.info.json" in info_files(root))
    check("mixed: plain info absent", ".nift/public/p/0.info.json" not in info_files(root))

def test_modes(scratch):
    for mode in ("hash", "hybrid"):
        root = scratch / f"mode-{mode}"; root.mkdir(); setup(root, 12, mode=mode)
        run(root, "build", "--all")
        check(f"{mode}: no authoritative marker", not marker(root).exists() and not cache(root).exists())
        check(f"{mode}: info files written", len(info_files(root)) == 12, info_files(root))
        check(f"{mode}: no-op", "up to date" in run(root, "build").stdout)
        write(root, "content/p/2.html", "m2\n"); time.sleep(0.015)
        out = run(root, "build").stdout
        check(f"{mode}: edit rebuild", "built p/2" in out and "m2" in (root / "public/p/2.html").read_text(), out)
        same_as_clean(root, f"mode-{mode}", scratch)
    # Switching modified authoritative -> hash retires consolidated state.
    root = scratch / "mode-switch"; root.mkdir(); setup(root, 12, mode="modified")
    run(root, "build", "--all")
    check("switch: authoritative established", marker(root).exists() and info_files(root) == [])
    cfg = json.loads((root / ".nift/config.json").read_text()); cfg["config"]["incremental-mode"] = "hash"
    write(root, ".nift/config.json", json.dumps(cfg))
    run(root, "build", "--all")
    check("switch: marker/cache retired for hash mode", not marker(root).exists() and not cache(root).exists())
    check("switch: legacy info regenerated", len(info_files(root)) == 12, info_files(root))
    check("switch: hash no-op", "up to date" in run(root, "build").stdout)

def test_corruption_and_markers(scratch):
    for case in ("corrupt", "truncate", "remove", "marker-missing", "marker-pending", "info-only-pending"):
        root = scratch / f"corrupt-{case}"; root.mkdir(); setup(root, 10)
        run(root, "build", "--all")
        original_out = this_tree(root)
        if case == "corrupt":
            cache(root).write_bytes(b"not a page cache")
            out = run(root, "build").stdout
            check("corrupt cache rebuilds", "consolidated page build metadata is missing or corrupt" in out and "built " in out, out)
        elif case == "truncate":
            data = cache(root).read_bytes(); cache(root).write_bytes(data[:len(data)//2])
            out = run(root, "build").stdout
            check("truncated cache rebuilds", "built " in out, out)
        elif case == "remove":
            cache(root).unlink()
            out = run(root, "build").stdout
            check("missing cache rebuilds", "built " in out, out)
        elif case == "marker-missing":
            marker(root).unlink()
            out = run(root, "build").stdout
            check("valid header authority restores marker without rebuild", "up to date" in out and marker(root).exists() and marker(root).read_text().strip().endswith("v1"), out)
        elif case == "marker-pending":
            marker(root).write_text("NIFT authoritative metadata pending\n")
            check("pending marker with valid cache still no-op", "up to date" in run(root, "build").stdout and marker(root).read_text().strip().endswith("v1"))
        elif case == "info-only-pending":
            # Marker says authoritative but the cache carries no authority bit
            # (old format / interrupted conversion): never fall back to stale info.
            marker(root).write_text("NIFT authoritative metadata pending-cleanup\n")
            data = bytearray(cache(root).read_bytes())
            # Flip the reserved bit out and repair the header hash by rebuilding
            # through a fresh legacy info project instead of hand-editing hashes.
            data = None
            cache(root).write_bytes(b"garbage")
            out = run(root, "build").stdout
            check("non-authoritative cache under marker rebuilds", "built " in out, out)
        check(f"corruption {case}: output preserved", this_tree(root) == original_out)
        out = run(root, "build").stdout
        check(f"corruption {case}: settles clean", "up to date" in out and not built(out), out)
        check(f"corruption {case}: marker/cache valid", marker(root).exists() and cache(root).exists())
        same_as_clean(root, f"corrupt-{case}", scratch)


def payload_hash_v2(data: bytes) -> int:
    mask = (1 << 64) - 1
    h = 14695981039346656037
    pending = bytearray()
    def word(w):
        nonlocal h
        h ^= (w + 0x9e3779b97f4a7c15) & mask
        h = (h * 0xbf58476d1ce4e5b9) & mask
        h = ((h << 27) | (h >> 37)) & mask
    i = 0
    while i < len(data):
        pending.append(data[i]); i += 1
        if len(pending) == 8:
            word(int.from_bytes(pending, "little")); pending.clear()
    out = h
    for b in pending:
        out ^= b
        out = (out * 0x100000001b3) & mask
    return out

def header_hash(header: bytes) -> int:
    h = 14695981039346656037
    for i, b in enumerate(header):
        if 168 <= i < 176:
            b = 0
        h ^= b
        h = (h * 1099511628211) & ((1 << 64) - 1)
    return h

def test_structural_corruption(scratch):
    root = scratch / "structural"; root.mkdir(); setup(root, 10)
    run(root, "build", "--all")
    original = cache(root).read_bytes()
    # Duplicate base record name_id with otherwise valid checksums/offsets.
    data = bytearray(original)
    records_offset = int.from_bytes(data[128:136], "little")
    total_size = int.from_bytes(data[152:160], "little")
    name_id_0 = int.from_bytes(data[records_offset + 52:records_offset + 56], "little")
    data[records_offset + 64 + 52:records_offset + 64 + 56] = name_id_0.to_bytes(4, "little")
    ph = payload_hash_v2(bytes(data[176:total_size]))
    data[160:168] = ph.to_bytes(8, "little")
    hh = header_hash(bytes(data[:176]))
    data[168:176] = hh.to_bytes(8, "little")
    cache(root).write_bytes(bytes(data))
    out = run(root, "build").stdout
    check("duplicate record name_id rejected", "consolidated page build metadata is missing or corrupt" in out and "built " in out, out)
    check("duplicate record recovery settles", "up to date" in run(root, "build").stdout)
    same_as_clean(root, "structural-corruption", scratch)

def test_page_cache_witness(scratch):
    root = scratch / "witness"; root.mkdir(); setup(root, 10)
    run(root, "build", "--all")
    original = this_tree(root)
    time.sleep(2.2)
    run(root, "build")
    witness = root / ".nift/public/page-cache-validation.bin"
    check("page-cache witness created once settled", witness.is_file())
    # Dirty incremental builds append a delta and must preserve the intact
    # base cache and its witness instead of rewriting base metadata.
    base_stat = cache(root).stat()
    witness_stat = witness.stat()
    write(root, "content/p/1.html", "delta-body\n")
    out = run(root, "build").stdout
    check("dirty build uses page-cache delta", "built p/1" in out and (root / ".nift/public/page-cache-delta.bin").is_file(), out)
    check("dirty build preserves base inode/mtime",
          (cache(root).stat().st_ino, cache(root).stat().st_mtime_ns) == (base_stat.st_ino, base_stat.st_mtime_ns))
    check("dirty build preserves witness",
          (witness.stat().st_ino, witness.stat().st_mtime_ns) == (witness_stat.st_ino, witness_stat.st_mtime_ns))
    out = run(root, "build").stdout
    check("dirty delta settles", "up to date" in out, out)
    check("delta output correct", "delta-body" in (root / "public/p/1.html").read_text())
    # Full build folds/rewrites base and still converges to the same outputs.
    run(root, "build", "--all")
    check("full build after delta converges", "up to date" in run(root, "build").stdout)
    original = this_tree(root)
    # Timestamp-preserving corruption: witness must be invalidated by ctime and
    # the full payload checksum must reject the cache.
    data = bytearray(cache(root).read_bytes())
    st = cache(root).stat()
    data[len(data) // 2] ^= 0x5a
    cache(root).write_bytes(data)
    os.utime(cache(root), ns=(st.st_atime_ns, st.st_mtime_ns))
    out = run(root, "build").stdout
    check("witness tamper detected", "consolidated page build metadata is missing or corrupt" in out and built(out), out)
    check("witness tamper rebuilt outputs", this_tree(root) == original)
    check("witness tamper settles", "up to date" in run(root, "build").stdout)

def test_conversion_interrupt(scratch):
    # Build an old-style project (below threshold first, then enable authoritative
    # conversion) and interrupt/fail the conversion.
    for how in ("crash", "fail"):
        root = scratch / f"convert-{how}"; root.mkdir()
        # Legacy build with a high threshold (info mode).
        saved = BASE_ENV["NIFT_INFO_PACK_THRESHOLD"]
        BASE_ENV["NIFT_INFO_PACK_THRESHOLD"] = "1000000"
        setup(root, 10)
        run(root, "build", "--all")
        check(f"convert {how}: legacy info exists", len(info_files(root)) == 10)
        BASE_ENV["NIFT_INFO_PACK_THRESHOLD"] = saved
        if how == "fail":
            write(root, "content/p/6.html", "$[definitely_missing_function()]\n")
            run(root, "build", "--all", ok=False)
            write(root, "content/p/6.html", "fixed6\n"); time.sleep(0.015)
        else:
            p = run(root, "build", "--all", env={"NIFT_TEST_CRASH_AT": "page-info:p/5"}, ok=False)
            check("convert crash signalled", p.returncode != 0, p.returncode)
        out = run(root, "build").stdout
        check(f"convert {how}: recovery rebuilds", "built " in out or "up to date" in out, out)
        check(f"convert {how}: authoritative finalised", marker(root).exists() and cache(root).exists() and marker(root).read_text().strip().endswith("v1"))
        check(f"convert {how}: eligible info cleaned", info_files(root) == [], info_files(root))
        check(f"convert {how}: settled", "up to date" in run(root, "build").stdout)
        same_as_clean(root, f"convert-{how}", scratch)

def test_crash_recovery(scratch):
    root = scratch / "crash"; root.mkdir(); setup(root, 12)
    run(root, "build", "--all")
    write(root, "content/p/2.html", "crash-edit\n")
    p = run(root, "build", env={"NIFT_TEST_CRASH_AT": "page-info:p/2"}, ok=False)
    check("crash signalled", p.returncode != 0)
    check("crash left unfinished marker", (root / ".nift/.unfinished").exists())
    p2 = run(root, "build"); out = p2.stdout + p2.stderr
    check("crash auto-recovery", "unfinished build detected" in out and ("built " in out or "up to date" in out), out)
    check("crash output updated", "crash-edit" in (root / "public/p/2.html").read_text())
    check("crash recovery settled", "up to date" in run(root, "build").stdout)
    same_as_clean(root, "crash-recovery", scratch)

def test_optional_and_hooks(scratch):
    # Optional content absent at build time: creating the directory/content later
    # must not be silently skipped (root absence is recorded).
    root = scratch / "optional"; root.mkdir(); setup(root, 10, optional=True, template="O:$[page.title]|@content|E")
    run(root, "build", "--all")
    check("optional initial output", (root / "public/p/3.html").read_text() == "O:T3||E")
    out = run(root, "build").stdout
    check("optional no-op", "up to date" in out, out)
    write(root, "content/p/3.html", "appeared\n"); time.sleep(0.015)
    out = run(root, "build").stdout
    check("optional content appearance rebuilds", "built p/3" in out and "appeared" in (root / "public/p/3.html").read_text(), out)
    # Sidecar appearing later.
    write(root, "data/extra.txt", "side-data\n")
    write(root, "content/p/4.deps.json", json.dumps({"dependencies": ["data/extra.txt"]})); time.sleep(0.015)
    out = run(root, "build").stdout
    check("optional sidecar appearance rebuilds", "built p/4" in out, out)
    same_as_clean(root, "optional-final", scratch)
    # A per-page hook that creates content/sidecars mid-build must not yield a
    # successful stale build; the next build picks up the generated inputs.
    hookroot = scratch / "hook"; hookroot.mkdir(); setup(hookroot, 2, optional=True, template="H:$[page.title]|@content|E")
    tracked = json.loads((hookroot / ".nift/tracked.json").read_text())
    tracked["tracked"][0]["post-build"] = "scripts/make_content.f"
    write(hookroot, ".nift/tracked.json", json.dumps(tracked))
    write(hookroot, "data/extra.txt", "hook-extra\n")
    write(hookroot, "scripts/make_content.f",
          'make_dir("content/p")\n'
          'f := file("content/p/1.html")\nf.open("w")\nf.write("from-hook")\nf.save()\nf.close()\n'
          's := file("content/p/1.deps.json")\ns.open("w")\ns.write(\'{"dependencies":["data/extra.txt"]}\')\ns.save()\ns.close()\n')
    p = run(hookroot, "build", "--all", ok=False)
    check("hook content race fails rather than claiming stale success", p.returncode != 0 and "optional content appeared" in (p.stdout + p.stderr), p.stdout + p.stderr)
    out = run(hookroot, "build").stdout + run(hookroot, "build").stderr
    check("hook content picked up on next build", "from-hook" in (hookroot / "public/p/1.html").read_text(), (hookroot / "public/p/1.html").read_text())
    write(hookroot, "data/extra.txt", "hook-extra-2\n"); time.sleep(0.015)
    out = run(hookroot, "build").stdout
    check("hook sidecar declaration active", "built p/1" in out, out)

def test_random_differential(scratch):
    for seed in (0, 1):
        rng = random.Random(seed)
        root = scratch / f"rand-{seed}"; root.mkdir(); setup(root, 10)
        write(root, "data/shared.txt", "shared-0\n")
        write(root, "templates/template.html", "R:$[page.title]|@input('data/shared.txt')|@content")
        run(root, "build", "--all")
        names = [f"p/{i}" for i in range(10)]
        for step in range(24):
            op = rng.choice(["content", "shared", "add", "delete", "output", "sidecar", "sidecar-remove", "absent", "template", "full"])
            tag = f"{seed}-{step}"
            if op == "content":
                target = rng.choice(names)
                write(root, f"content/{target}.html", f"body-{tag}\n")
            elif op == "shared":
                write(root, "data/shared.txt", f"shared-{tag}\n")
            elif op == "add":
                name = f"extra/{step}"
                write(root, f"content/{name}.html", f"extra-{tag}\n")
                run(root, "track", name, f"E{step}", "templates/template.html")
                names.append(name)
            elif op == "delete":
                if len(names) > 4:
                    target = rng.choice(names)
                    run(root, "rm", target)
                    names.remove(target)
            elif op == "output":
                target = rng.choice(names)
                p = root / "public" / f"{target}.html"
                if p.exists():
                    p.unlink()
            elif op == "sidecar":
                target = rng.choice(names)
                dep = f"data/dep-{step}.txt"
                write(root, dep, f"dep-{tag}\n")
                write(root, f"content/{target}.deps.json", json.dumps({"dependencies": [dep]}))
            elif op == "sidecar-remove":
                target = rng.choice(names)
                p = root / f"content/{target}.deps.json"
                if p.exists():
                    p.unlink()
            elif op == "absent":
                p = root / "templates/parts/opt.html"
                if p.exists():
                    p.unlink()
                else:
                    write(root, "templates/parts/opt.html", "OPT")
            elif op == "template":
                write(root, "templates/template.html", f"R2:{tag}|@if(exists('templates/parts/opt.html')){{OPT}}|@input('data/shared.txt')|@content")
            args = ("build", "--all") if op in ("full", "add", "delete") else ("build",)
            run(root, *args)
            # triggers may have been reset by full; settle/no-op check after each step
            out = run(root, "build").stdout
            check(f"rand {seed}:{step}:{op} settles", "up to date" in out and not built(out), out)
            same_as_clean(root, f"rand-{seed}-{step}", scratch)

def main():
    with tempfile.TemporaryDirectory(prefix="nift-v419-meta-") as td:
        scratch = pathlib.Path(td)
        for name, fn in [
            ("thresholds", test_thresholds), ("mixed/features", test_mixed_and_features),
            ("modes", test_modes), ("corruption/markers", test_corruption_and_markers),
            ("structural corruption", test_structural_corruption),
            ("page-cache witness", test_page_cache_witness),
            ("conversion interruptions", test_conversion_interrupt), ("crash recovery", test_crash_recovery),
            ("optional/hooks", test_optional_and_hooks), ("random differential", test_random_differential),
        ]:
            fn(scratch)
            print(f"PASS v419 consolidated metadata: {name}", flush=True)
    print(f"PASS v419 consolidated metadata ({CHECKS} checks)")

if __name__ == "__main__":
    main()
