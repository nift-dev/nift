#!/usr/bin/env python3
"""v4.21 lightweight targeted builds across modified/hash/hybrid modes and fallbacks."""
import argparse, sys, json, os, pathlib, subprocess, tempfile, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--threshold", type=int, default=8)
ARGS = AP.parse_args()
if sys.platform == "win32":
    print("SKIP v421 targeted modes on Windows (POSIX-only targeted fast path)")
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
    p = root / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)

def run(root, *args, ok=True, env=None, timeout=60):
    e = dict(ENV)
    if env: e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0: raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0: raise AssertionError(f"{' '.join(args)} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p

def setup(root, mode="modified", count=12, template="T:$[page.title]|@content"):
    (root / "templates").mkdir(parents=True, exist_ok=True)
    (root / "content" / "p").mkdir(parents=True, exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    write(root, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 2, "incremental-mode": mode}}))
    write(root, "templates/template.html", template)
    tracked = []
    for i in range(count):
        tracked.append({"name": f"p/{i}", "title": f"T{i}", "template": "templates/template.html"})
        write(root, f"content/p/{i}.html", f"body{i}\n")
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))

def page(root, name): return (root / "public" / f"{name}.html").read_text()
def status_clean(root, label):
    out = run(root, "status").stdout
    check(label + ": status clean", "up to date" in out, out)

def same_as_clean(root, scratch, label):
    import shutil
    fresh = scratch / ("oracle-" + label.replace("/", "-"))
    if fresh.exists(): shutil.rmtree(fresh)
    fresh.mkdir()
    for p in root.iterdir():
        if p.name in ("public", ".nift"): continue
        if p.is_dir(): shutil.copytree(p, fresh / p.name)
        else: shutil.copy2(p, fresh / p.name)
    (fresh / ".nift").mkdir(); (fresh / "public").mkdir()
    for n in ("config.json", "tracked.json"):
        shutil.copy2(root / ".nift" / n, fresh / ".nift" / n)
    run(fresh, "build", "--all")
    got = {p.relative_to(root / "public").as_posix(): p.read_bytes() for p in (root / "public").rglob("*") if p.is_file()}
    want = {p.relative_to(fresh / "public").as_posix(): p.read_bytes() for p in (fresh / "public").rglob("*") if p.is_file()}
    check(label + ": clean parity", got == want, f"got={sorted(got)} want={sorted(want)}")

def test_modes(scratch):
    for mode in ("hash", "hybrid"):
        root = scratch / f"mode-{mode}"; root.mkdir(); setup(root, mode=mode)
        run(root, "build", "--all")
        check(f"{mode}: tracked cache", (root / ".nift/public/tracked-cache.bin").is_file())
        check(f"{mode}: no authoritative marker", not (root / ".nift/public/authoritative-metadata").exists())
        write(root, "content/p/1.html", f"edited-{mode}\n")
        out = run(root, "build", "p/1").stdout
        check(f"{mode}: targeted built", "specified files built successfully" in out, out)
        check(f"{mode}: targeted output", page(root, "p/1") == f"T:T1|edited-{mode}", page(root, "p/1"))
        check(f"{mode}: targeted info updated", (root / ".nift/public/p/1.info.json").is_file())
        status_clean(root, f"{mode} targeted")
        # Global incremental edit still works and retains documented semantics.
        write(root, "content/p/2.html", f"global-{mode}\n")
        out = run(root, "build").stdout
        check(f"{mode}: global edit rebuilt", "p/2" in out and page(root, "p/2") == f"T:T2|global-{mode}", out)
        same_as_clean(root, scratch, f"mode-{mode}")
        # Timestamp-only change: hybrid stays conservative (rebuilds); hash
        # verifies content (no-op).
        dep = root / "content/p/3.html"
        st = dep.stat()
        os.utime(dep, ns=(st.st_atime_ns, st.st_mtime_ns + 2_000_000_000))
        out = run(root, "build").stdout
        if mode == "hybrid":
            check("hybrid timestamp change rebuilds", "p/3" in out, out)
        else:
            check("hash timestamp change no-op", "up to date" in out and "p/3" not in out, out)
        os.utime(dep, ns=(st.st_atime_ns, st.st_mtime_ns))
        # Targeted hash/hybrid build with --strict falls back to full open safely.
        write(root, "content/p/4.html", f"strict-{mode}\n")
        out = run(root, "build", "--strict", "p/4").stdout
        check(f"{mode} strict: output", page(root, "p/4") == f"T:T4|strict-{mode}", out)
        status_clean(root, f"{mode} strict")

def test_features(scratch):
    for mode in ("hash", "hybrid"):
        # External dependency recorded by targeted build; global detects change.
        root = scratch / f"ext-{mode}"; root.mkdir(); setup(root, mode=mode)
        write(scratch, f"outside-{mode}.txt", "ext-1\n")
        write(root, "content/p/1.html", f"@input('../outside-{mode}.txt')\n")
        run(root, "build", "--all")
        write(scratch, f"outside-{mode}.txt", "ext-2\n"); time.sleep(0.02)
        out = run(root, "build", "p/1").stdout
        check(f"{mode} external: targeted output", "ext-2" in page(root, "p/1"), out)
        status_clean(root, f"{mode} external targeted")
        write(scratch, f"outside-{mode}.txt", "ext-3\n"); time.sleep(0.02)
        out = run(root, "build").stdout
        check(f"{mode} external: global change", "ext-3" in page(root, "p/1"), out)
        # Per-page sidecar discovered by targeted build.
        side = scratch / f"side-{mode}"; side.mkdir(); setup(side, mode=mode)
        run(side, "build", "--all")
        write(side, "content/p/1.pre-build.f", "f := file('hook.txt')\nf.open('w')\nf.write('ran')\nf.save()\nf.close()\n")
        run(side, "build", "p/1")
        check(f"{mode} sidecar: ran", (side / "hook.txt").is_file() and (side / "hook.txt").read_text() == "ran")
        # Project model access materialises safely in targeted mode.
        proj = scratch / f"proj-{mode}"; proj.mkdir(); setup(proj, mode=mode, template="N:$[project.files.size()]|@content")
        run(proj, "build", "--all")
        write(proj, "content/p/1.html", f"p-{mode}\n")
        run(proj, "build", "p/1")
        check(f"{mode} project: output", page(proj, "p/1") == f"N:12|p-{mode}", page(proj, "p/1"))
        status_clean(proj, f"{mode} project")
        # Watched project falls back to the full loader.
        watch = scratch / f"watch-{mode}"; watch.mkdir(); setup(watch, mode=mode)
        run(watch, "build", "--all")
        run(watch, "watch", "content/p/", ".html", "templates/template.html", ".html")
        write(watch, "content/p/new.html", f"new-{mode}\n")
        run(watch, "build", "p/new")
        check(f"{mode} watch: output", page(watch, "p/new") == f"T:new|new-{mode}", page(watch, "p/new"))
        # Pagination entry makes tracked cache non-cacheable; fallback still correct.
        pag = scratch / f"pag-{mode}"; pag.mkdir(); setup(pag, mode=mode, count=10)
        tracked = json.loads((pag / ".nift/tracked.json").read_text())["tracked"]
        tracked.append({"name": "list", "title": "List", "template": "templates/template.html", "paginate": {"items-per-page": 2}})
        write(pag, ".nift/tracked.json", json.dumps({"tracked": tracked}))
        write(pag, "content/list.html", "@paginate\n@for(x : [1,2,3]){@item{$[x]}}\n")
        write(pag, "content/list.paginate.html", "<p>$[paginate.items]</p>")
        run(pag, "build", "--all")
        write(pag, "content/p/1.html", f"pag-{mode}\n")
        out = run(pag, "build", "p/1").stdout
        check(f"{mode} pagination: output", page(pag, "p/1") == f"T:T1|pag-{mode}", out)
        status_clean(pag, f"{mode} pagination")

def test_switch_and_optional(scratch):
    # Switching an authoritative project to hash/hybrid via a targeted build
    # retires consolidated metadata safely and writes per-page metadata.
    for mode in ("hash", "hybrid"):
        root = scratch / f"switch-{mode}"; root.mkdir(); setup(root, mode="modified")
        run(root, "build", "--all")
        pub = root / ".nift/public"
        check("switch: authoritative initial", (pub/"authoritative-metadata").exists() and (pub/"page-cache.bin").exists())
        cfg = json.loads((root/".nift/config.json").read_text()); cfg["config"]["incremental-mode"]=mode
        write(root, ".nift/config.json", json.dumps(cfg))
        write(root, "content/p/1.html", f"sw-{mode}\n")
        out = run(root, "build", "p/1").stdout
        check(f"switch {mode}: targeted output", page(root,"p/1")==f"T:T1|sw-{mode}", out)
        check(f"switch {mode}: authoritative retired", not (pub/"authoritative-metadata").exists() and not (pub/"page-cache.bin").exists())
        check(f"switch {mode}: target info written", (pub/"p/1.info.json").is_file())
        out = run(root, "build").stdout
        check(f"switch {mode}: full converts", (root/"public/p/1.html").read_text()==f"T:T1|sw-{mode}", out)
        status_clean(root, f"switch {mode}")
    # Optional content root appearing/disappearing is still detected after the
    # fast shared-absent-path cache.
    opt = scratch / "optional"; opt.mkdir(); setup(opt)
    cfg = json.loads((opt/".nift/config.json").read_text()); cfg["config"]["optional-content"]=True
    write(opt, ".nift/config.json", json.dumps(cfg))
    (opt/"content").rename(opt/"content-saved")
    run(opt, "build", "--all")
    status_clean(opt, "optional absent")
    (opt/"content-saved").rename(opt/"content")
    write(opt, "content/p/3.html", "appeared\n")
    st = run(opt, "status").stdout
    check("optional appear: detected", "need rebuilding" in st or "needs rebuilding" in st, st)
    out = run(opt, "build").stdout
    check("optional appear: output includes content", page(opt,"p/3")=="T:T3|appeared", out)
    status_clean(opt, "optional present")
    (opt/"content").rename(opt/"content-gone")
    st = run(opt, "status").stdout
    check("optional disappear: detected", "dependency removed" in st, st)

for fn in (test_modes, test_features, test_switch_and_optional):
    with tempfile.TemporaryDirectory(prefix="nift-v421-modes-") as td:
        fn(pathlib.Path(td))
print(f"PASS v421 targeted modes ({CHECKS} checks)")
