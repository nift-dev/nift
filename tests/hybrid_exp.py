#!/usr/bin/env python3
"""Experimental metadata-filtered hybrid mode (hybrid-exp) contracts.

Compares existing modes with the experimental candidate and exercises local
metadata filtering, hash reconciliation, metadata refresh without rebuilding,
relocation portability, mode switching and recovery.
"""
import argparse, json, os, pathlib, re, shutil, subprocess, sys, tempfile, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--threshold", type=int, default=8)
ARGS = AP.parse_args()
if sys.platform == "win32":
    print("SKIP hybrid-exp on Windows (POSIX metadata contracts)")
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

def run(root, *args, ok=True, env=None, timeout=60):
    e = dict(ENV)
    if env:
        e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0:
        raise AssertionError(f"{' '.join(args)} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p

def stats(stderr):
    m = re.search(r"NIFT_HYBRID_STATS hashes=(\d+) bytes=(\d+) metadata-refreshes=(\d+) metadata-bytes=(\d+)", stderr)
    if not m:
        return None
    return tuple(int(x) for x in m.groups())

def setup(root, mode="hybrid-exp", count=12):
    (root / "templates").mkdir(parents=True, exist_ok=True)
    (root / "content" / "p").mkdir(parents=True, exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    write(root, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 2, "incremental-mode": mode}}))
    write(root, "templates/template.html", "T:$[page.title]|@content\n")
    tracked = []
    for i in range(count):
        tracked.append({"name": f"p/{i}", "title": f"T{i}", "template": "templates/template.html"})
        write(root, f"content/p/{i}.html", f"body{i}\n")
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))

def page(root, name):
    return (root / "public" / f"{name}.html").read_text()

def info(root, name):
    return root / ".nift/public" / f"{name}.info.json"

def output_times(root):
    return {p.relative_to(root / "public").as_posix(): p.stat().st_mtime_ns
            for p in (root / "public").rglob("*") if p.is_file()}

def tree(root):
    return {p.relative_to(root / "public").as_posix(): p.read_bytes()
            for p in (root / "public").rglob("*") if p.is_file()}

def local_matrix(scratch):
    info_sizes = {}
    for mode in ("modified", "hash", "hybrid", "hybrid-exp"):
        root = scratch / f"m-{mode}"; root.mkdir(); setup(root, mode)
        run(root, "build", "--all")
        if info(root, "p/0").exists():
            info_sizes[mode] = info(root, "p/0").stat().st_size
        check(f"{mode}: baseline clean", "up to date" in run(root, "status").stdout)
        if mode == "hybrid-exp":
            doc = json.loads(info(root, "p/0").read_text())
            tokens = doc["hybrid-stamps"].split(";")
            check("hybrid-exp: compact 16-char stamp tokens",
                  len(tokens) == 2 and all(len(t) == 16 and all(c.isalnum() or c in "-_" for c in t) for t in tokens), tokens)
        # Touch newer, identical content.
        info_before = info(root, "p/0").stat().st_mtime_ns if mode == "hybrid-exp" else 0
        f = root / "content/p/0.html"; os.utime(f, None); time.sleep(0.01)
        out = run(root, "build", env={"NIFT_HYBRID_STATS": "1"})
        if mode == "hybrid-exp":
            check("hybrid-exp: touch identical skips rebuild", "built " not in out.stdout, out.stdout)
            st = stats(out.stderr)
            check("hybrid-exp: touch hashes changed dependency", st and st[0] >= 1 and st[2] == 1, st)
            before = info(root, "p/0").stat().st_mtime_ns
            check("hybrid-exp: refresh keeps page-info files immutable", before == info_before)
            check("hybrid-exp: refresh uses compact consolidated bytes", st and st[3] < 400, st)
            check("hybrid-exp: consolidated overlay exists", (root / ".nift/public/hybrid-refresh.bin").is_file())
            overlay_bytes = (root / ".nift/public/hybrid-refresh.bin").read_bytes()
            check("hybrid-exp: v2 shared-stamp overlay", overlay_bytes.startswith(b"NIFTHYOV2"))
            check("hybrid-exp: shared dependency stamp dedup bounds overlay", len(overlay_bytes) <= 850,
                  len(overlay_bytes))
            out2 = run(root, "build", env={"NIFT_HYBRID_STATS": "1"})
            st2 = stats(out2.stderr)
            check("hybrid-exp: subsequent no-op hashes zero", st2 and st2[0] == 0 and st2[2] == 0, st2)
            check("hybrid-exp: subsequent no-op does not rewrite metadata", info(root, "p/0").stat().st_mtime_ns == before)
            check("hybrid-exp: touch preserves output", page(root, "p/0") == "T:T0|body0\n")
        elif mode == "hash":
            check("hash: touch identical skips", "built " not in out.stdout, out.stdout)
        else:
            check(f"{mode}: touch identical rebuilds", "built p/0" in out.stdout, out.stdout)
        # Content change with new mtime.
        write(root, "content/p/1.html", "changed1\n")
        out = run(root, "build")
        check(f"{mode}: content edit rebuilds", "built p/1" in out.stdout and page(root, "p/1") == "T:T1|changed1\n", out.stdout)
        # Preserved mtime content change (ctime changes on POSIX).
        f = root / "content/p/2.html"; st0 = f.stat(); f.write_text("bodyX\n"); os.utime(f, ns=(st0.st_atime_ns, st0.st_mtime_ns))
        out = run(root, "build")
        if mode == "modified":
            check("modified: preserved mtime not detected", "built p/2" not in out.stdout, out.stdout)
        elif mode == "hybrid-exp":
            # ctime changed, so metadata differs; hash detects content change.
            check("hybrid-exp: ctime catches preserved-mtime edit", "built p/2" in out.stdout and page(root, "p/2") == "T:T2|bodyX\n", out.stdout)
        else:
            check(f"{mode}: preserved-mtime edit rebuilds", "built p/2" in out.stdout, out.stdout)
        # Backdated timestamp, changed content.
        f = root / "content/p/3.html"; st0 = f.stat(); f.write_text("back3\n"); os.utime(f, ns=(st0.st_atime_ns, st0.st_mtime_ns - 5_000_000_000))
        out = run(root, "build")
        if mode == "modified":
            check("modified: backdated change missed", "built p/3" not in out.stdout, out.stdout)
        else:
            check(f"{mode}: backdated change rebuilt", "built p/3" in out.stdout and page(root, "p/3") == "T:T3|back3\n", out.stdout)
        # Missing output always rebuilds.
        (root / "public/p/4.html").unlink()
        out = run(root, "build")
        check(f"{mode}: missing output rebuilds", "built p/4" in out.stdout and page(root, "p/4") == "T:T4|body4\n", out.stdout)
        # Corrupted page metadata recovers.
        if mode == "modified":
            # Large modified projects use the consolidated page-cache.
            pc = root / ".nift/public/page-cache.bin"
            raw = bytearray(pc.read_bytes()); raw[len(raw)//2] ^= 0x5a; pc.write_bytes(bytes(raw))
        else:
            target = info(root, "p/5"); target.chmod(0o600); target.write_text("{broken")
        out = run(root, "build")
        check(f"{mode}: corrupt metadata recovers", page(root, "p/5") == "T:T5|body5\n" and "rebuilt successfully" in out.stdout, out.stdout)
        check(f"{mode}: clean after recovery", "up to date" in run(root, "status").stdout)

    check("hybrid-exp: compact metadata overhead bounded",
          info_sizes["hybrid-exp"] - info_sizes["hybrid"] <= 80,
          info_sizes)

def legacy_stamp_upgrade(scratch):
    root = scratch / "legacy-stamps"; root.mkdir(); setup(root)
    run(root, "build", "--all")
    target = info(root, "p/0")
    original = target.read_text()
    parsed = json.loads(original)
    parsed["hybrid-stamps"] = "1798208509.34851366:6:1798208509.34851366:48:106989871;" \
                              "1798208509.34836152:25:1798208509.34836152:48:106989870"
    target.chmod(0o600); target.write_text(json.dumps(parsed))
    out = run(root, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("legacy stamps: upgrade reconciles by hash without rebuilding", "built " not in out.stdout, out.stdout)
    st = stats(out.stderr)
    check("legacy stamps: hashed and refreshed metadata", st and st[0] >= 1 and st[2] >= 1, st)
    upgraded = json.loads(target.read_text())
    tokens = upgraded["hybrid-stamps"].split(";")
    check("legacy stamps: rewritten compact", len(tokens) == 2 and all(len(t) == 16 for t in tokens), tokens)
    out2 = run(root, "build", env={"NIFT_HYBRID_STATS": "1"})
    st2 = stats(out2.stderr)
    check("legacy stamps: subsequent no-op hashes zero", st2 and st2[0] == 0 and st2[2] == 0, st2)

def relocation(scratch):
    root = scratch / "reloc-src"; root.mkdir(); setup(root)
    run(root, "build", "--all")
    # Ensure source stamps are settled relative to cache generation.
    src = root / ".nift/tracked.json"; old = src.stat(); os.utime(src, ns=(old.st_atime_ns, old.st_mtime_ns - 5_000_000_000))
    run(root, "build", "--all")  # cache generation is now after settled source
    before = tree(root)
    times = output_times(root)
    # New checkout path and changed timestamps/inodes/ctimes.
    dst = scratch / "reloc-dst"; shutil.copytree(root, dst, copy_function=shutil.copy)
    for p in list((dst / "content").rglob("*.html")) + [dst / "templates/template.html", dst / ".nift/tracked.json"]:
        os.utime(p, None)
    dst_times = output_times(dst)
    # Status hashes but never mutates outputs/metadata.
    st = run(dst, "status").stdout
    check("reloc: status up to date after timestamp changes", "up to date" in st, st)
    # First build reconciles metadata without regenerating pages.
    out = run(dst, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("reloc: reconciliation does not rebuild pages", "built " not in out.stdout, out.stdout)
    check("reloc: outputs unchanged", tree(dst) == before and output_times(dst) == dst_times)
    st = stats(out.stderr)
    check("reloc: reconciliation hashed dependencies and refreshed metadata", st and st[0] > 0 and st[2] > 0, st)
    stamps_before = {n: info(dst, n).read_bytes() for n in ("p/0", "p/1", "p/2")}
    # Subsequent no-op uses metadata only and does not rewrite metadata.
    out2 = run(dst, "build", env={"NIFT_HYBRID_STATS": "1"})
    st2 = stats(out2.stderr)
    check("reloc: subsequent no-op hashes zero", st2 and st2[0] == 0 and st2[2] == 0, st2)
    check("reloc: subsequent no-op leaves metadata stable",
          all(info(dst, n).read_bytes() == b for n, b in stamps_before.items()))
    # One changed file after relocation rebuilds only that page.
    write(dst, "content/p/1.html", "post-reloc\n")
    out3 = run(dst, "build")
    check("reloc: one edit rebuilds only one page",
          "built p/1" in out3.stdout and "built p/0" not in out3.stdout, out3.stdout)
    check("reloc: edited output correct", page(dst, "p/1") == "T:T1|post-reloc\n")
    # Shared template change rebuilds all pages.
    write(dst, "templates/template.html", "U:$[page.title]|@content\n")
    out4 = run(dst, "build")
    check("reloc: shared template rebuilds all", "12 files rebuilt successfully" in out4.stdout, out4.stdout)
    check("reloc: shared template output correct", page(dst, "p/0") == "U:T0|body0\n")
    # Preserved-timestamp copy: ctime/inode still differ, reconcile without rebuild.
    kept = scratch / "reloc-kept"; shutil.copytree(root, kept, copy_function=shutil.copy2)
    out5 = run(kept, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("reloc preserved: no rebuild", "built " not in out5.stdout, out5.stdout)
    check("reloc preserved: output parity", tree(kept) == before)

def targeted_then_global(scratch):
    root = scratch / "targeted-src"; root.mkdir(); setup(root)
    run(root, "build", "--all")
    dst = scratch / "targeted-dst"; shutil.copytree(root, dst, copy_function=shutil.copy)
    for p in (dst / "content").rglob("*.html"):
        os.utime(p, None)
    out = run(dst, "build", "p/1")
    check("targeted: requested page built", "all 1 specified files built successfully" in out.stdout, out.stdout)
    check("targeted: output correct", page(dst, "p/1") == "T:T1|body1\n")
    before = output_times(dst)
    out2 = run(dst, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("targeted->global: no extra page rebuilds", "built " not in out2.stdout, out2.stdout)
    st = stats(out2.stderr)
    check("targeted->global: remaining metadata reconciled", st and st[2] >= 1, st)
    # All pages' metadata should now be on the fast path.
    out3 = run(dst, "build", env={"NIFT_HYBRID_STATS": "1"})
    st3 = stats(out3.stderr)
    check("targeted->global: steady no-op hashes zero", st3 and st3[0] == 0 and st3[2] == 0, st3)
    check("targeted->global: outputs unchanged", output_times(dst) == before)

def modes_and_recovery(scratch):
    # Switch hash -> hybrid-exp: old metadata has no stamps, rebuilds once safely.
    root = scratch / "switch"; root.mkdir(); setup(root, "hash")
    run(root, "build", "--all")
    cfg = json.loads((root / ".nift/config.json").read_text())
    cfg["config"]["incremental-mode"] = "hybrid-exp"
    write(root, ".nift/config.json", json.dumps(cfg))
    out = run(root, "build")
    check("switch: one safe rebuild", "12 files rebuilt successfully" in out.stdout, out.stdout)
    check("switch: new stamps written", "hybrid-stamps" in info(root, "p/0").read_text())
    # Switch back to hash: compatible numeric hashes remain valid.
    cfg["config"]["incremental-mode"] = "hash"
    write(root, ".nift/config.json", json.dumps(cfg))
    out = run(root, "build")
    check("switch back: clean", "up to date" in out.stdout, out.stdout)
    # Corrupt/remove witness and cache recovery stays safe.
    w = root / ".nift/public/tracked-validation.bin"
    if w.exists(): w.write_bytes(b"garbage")
    write(root, "content/p/0.html", "after-witness\n")
    out = run(root, "build")
    check("witness corrupt: edit detected", "built p/0" in out.stdout and page(root, "p/0") == "T:T0|after-witness\n", out.stdout)
    # Corrupt refresh overlay is ignored and compacted safely on the next refresh.
    oc = scratch / "overlay-corrupt"; oc.mkdir(); setup(oc)
    run(oc, "build", "--all")
    os.utime(oc / "templates/template.html", None); time.sleep(0.01)
    run(oc, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("overlay corrupt: overlay created", (oc / ".nift/public/hybrid-refresh.bin").is_file())
    (oc / ".nift/public/hybrid-refresh.bin").write_bytes(b"garbage")
    os.utime(oc / "templates/template.html", None); time.sleep(0.01)
    out = run(oc, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("overlay corrupt: metadata reconciled without rebuild", "built " not in out.stdout, out.stdout)
    repaired = (oc / ".nift/public/hybrid-refresh.bin").read_bytes()
    check("overlay corrupt: rewritten v2", repaired.startswith(b"NIFTHYOV2") and len(repaired) > 24, repaired[:24])
    st = stats(out.stderr)
    check("overlay corrupt: reconciliation refreshed metadata", st and st[2] >= 1, st)
    out = run(oc, "build", env={"NIFT_HYBRID_STATS": "1"})
    st = stats(out.stderr)
    check("overlay corrupt: repaired overlay no-op zero work", st and st[0] == 0 and st[2] == 0, st)
    # Missing overlay rebuilds on refresh without regenerating pages.
    om = scratch / "overlay-missing"; om.mkdir(); setup(om)
    run(om, "build", "--all")
    os.utime(om / "templates/template.html", None); time.sleep(0.01)
    run(om, "build", env={"NIFT_HYBRID_STATS": "1"})
    (om / ".nift/public/hybrid-refresh.bin").unlink()
    os.utime(om / "templates/template.html", None); time.sleep(0.01)
    out = run(om, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("overlay missing: refresh without rebuild", "built " not in out.stdout, out.stdout)
    repaired = (om / ".nift/public/hybrid-refresh.bin").read_bytes()
    check("overlay missing: recreated v2", repaired.startswith(b"NIFTHYOV2") and len(repaired) > 24, repaired[:24])
    out = run(om, "build", env={"NIFT_HYBRID_STATS": "1"})
    st = stats(out.stderr)
    check("overlay missing: subsequent no-op zero work", st and st[0] == 0 and st[2] == 0, st)
    # A torn trailing append is detected, ignored and compacted away on refresh.
    torn = scratch / "overlay-torn"; torn.mkdir(); setup(torn)
    run(torn, "build", "--all")
    os.utime(torn / "templates/template.html", None); time.sleep(0.01)
    run(torn, "build", env={"NIFT_HYBRID_STATS": "1"})
    ov = torn / ".nift/public/hybrid-refresh.bin"
    ov.write_bytes(ov.read_bytes() + b"\x02\x10\x00\x00\x00partial")
    os.utime(torn / "templates/template.html", None); time.sleep(0.01)
    out = run(torn, "build", env={"NIFT_HYBRID_STATS": "1"})
    check("overlay torn: metadata reconciled without rebuild", "built " not in out.stdout, out.stdout)
    repaired = ov.read_bytes()
    check("overlay torn: rewritten clean v2", repaired.startswith(b"NIFTHYOV2"), repaired[:24])
    out = run(torn, "build", env={"NIFT_HYBRID_STATS": "1"})
    st = stats(out.stderr)
    check("overlay torn: subsequent no-op zero work", st and st[0] == 0 and st[2] == 0, st)
    check("overlay torn: outputs preserved", page(torn, "p/0") == "T:T0|body0\n")
    # Dependency removal/addition via sidecar.
    side = scratch / "side"; side.mkdir(); setup(side)
    run(side, "build", "--all")
    write(side, "content/p/0.deps.json", json.dumps({"dependencies": ["extra.txt"]}))
    write(side, "extra.txt", "one\n")
    out = run(side, "build")
    check("sidecar add: affected page rebuilds", "built p/0" in out.stdout, out.stdout)
    write(side, "extra.txt", "two\n")
    out = run(side, "build")
    check("sidecar change: affected page rebuilds", "built p/0" in out.stdout, out.stdout)
    (side / "extra.txt").unlink()
    out = run(side, "build", ok=False)
    check("sidecar missing dependency fails", out.returncode != 0 and "extra.txt" in (out.stdout + out.stderr), out.stdout + out.stderr)

with tempfile.TemporaryDirectory(prefix="nift-hybrid-exp-") as td:
    scratch = pathlib.Path(td)
    local_matrix(scratch)
    legacy_stamp_upgrade(scratch)
    relocation(scratch)
    targeted_then_global(scratch)
    modes_and_recovery(scratch)
print(f"PASS hybrid-exp ({CHECKS} checks)")
