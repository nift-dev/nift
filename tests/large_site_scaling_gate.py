#!/usr/bin/env python3
"""Permanent large-site incremental scaling gates.

1. Hierarchy-consumer no-op/status scaling: catches O(N^2) hierarchy
   fingerprint recomputation across pages (N vs 4N pages; linear ~4x, old
   quadratic ~16x).
2. Fully dirty incremental lifecycle: T_dirty must stay close to
   T_noop + T_forced and output must equal a forced full build, including
   shared templates/partials/assets, nested dependencies and hierarchy use.
3. Single-page update equivalence and bounded overhead.
"""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, shutil, statistics, subprocess, sys, tempfile, time

ap = argparse.ArgumentParser()
ap.add_argument("--nift", required=True)
ap.add_argument("--small", type=int, default=2000)
ap.add_argument("--large", type=int, default=8000)
ap.add_argument("--runs", type=int, default=3)
ap.add_argument("--out", default=None)
args = ap.parse_args()
NIFT = str(pathlib.Path(args.nift).resolve())

def run(root, *cmd, timeout=120):
    t = time.perf_counter()
    p = subprocess.run([NIFT, *cmd], cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=timeout)
    if p.returncode:
        raise SystemExit(f"nift {' '.join(cmd)} failed: {p.stderr.decode(errors='replace')[-2000:]}")
    return time.perf_counter() - t

def median_run(root, cmd, runs):
    return statistics.median([run(root, *cmd) for _ in range(runs)])

def hierarchy_fixture(root, n):
    (root/".nift").mkdir(parents=True); (root/"content").mkdir(); (root/"templates").mkdir(); (root/"public").mkdir()
    (root/".nift/config.json").write_text(json.dumps({"config":{
        "content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html",
        "default-template":"templates/template.html","build-threads":-1,"incremental-mode":"modified","minify-exts":[]}}))
    tracked = [{"name":"/","title":"Home","template":"templates/template.html"}]
    (root/"content/index.html").write_text("home")
    for i in range(n):
        name = f"s{i % 20}/g{i % 20}/p{i}"
        tracked.append({"name":name,"title":f"T{i}","template":"templates/template.html"})
        p = root/"content"/f"{name}.html"; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(f"<p>{i}</p>")
    (root/".nift/tracked.json").write_text(json.dumps({"tracked":tracked}, separators=(",", ":")))
    (root/"templates/template.html").write_text("P:$[page.name]|@content")

def realistic_fixture(root, n):
    for d in (root/".nift", root/"content", root/"templates/partials", root/"data", root/"public/assets"):
        d.mkdir(parents=True, exist_ok=True)
    (root/".nift/config.json").write_text(json.dumps({"config":{
        "content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html",
        "default-template":"templates/f0.html","build-threads":-1,"incremental-mode":"modified","minify-exts":[]}}))
    (root/"data/shared.json").write_text('{"v":"1"}')
    (root/"public/assets/shared.css").write_text("body{}\n")
    (root/"templates/partials/nested.html").write_text("<span>nested</span>")
    (root/"templates/partials/meta.html").write_text('@input("templates/partials/nested.html")')
    (root/"templates/partials/head.html").write_text('<link rel="stylesheet" href="@path(\'public/assets/shared.css\')">@input("templates/partials/meta.html")')
    for f in range(4):
        (root/f"templates/f{f}.html").write_text('@json(shared, "data/shared.json")<!doctype html><html><head>@input("templates/partials/head.html")</head><body>$[page.name] $[shared.v] @content</body></html>')
    tracked = []
    for i in range(n):
        name = "/" if i == 0 else f"s{i % 32}/g{i % 16}/p{i}"
        tracked.append({"name":name,"title":f"P{i}","template":f"templates/f{i % 4}.html"})
        p = root/"content"/( "index.html" if i == 0 else f"{name}.html")
        p.parent.mkdir(parents=True, exist_ok=True); p.write_text(f"<h1>{i}</h1>")
    (root/".nift/tracked.json").write_text(json.dumps({"tracked":tracked}, separators=(",", ":")))

def manifest(root):
    h = hashlib.sha256(); count = 0
    for p in sorted((root/"public").rglob("*")):
        if p.is_file():
            count += 1
            h.update(str(p.relative_to(root)).encode()); h.update(b"\0"); h.update(p.read_bytes()); h.update(b"\0")
    return count, h.hexdigest()

def bump(path, stamp=None):
    t = time.time() if stamp is None else stamp
    os.utime(path, ns=(int(t*1e9), int(t*1e9)))

results = {}
with tempfile.TemporaryDirectory(prefix="nift-scale-gate-") as td:
    base = pathlib.Path(td)
    # 1. hierarchy no-op/status scaling
    hs, hl = base/"hier-small", base/"hier-large"
    hierarchy_fixture(hs, args.small); hierarchy_fixture(hl, args.large)
    for root in (hs, hl):
        run(root, "build", "--all")
        median_run(root, ("build",), 2)
    s_noop = median_run(hs, ("build",), args.runs); l_noop = median_run(hl, ("build",), args.runs)
    s_status = median_run(hs, ("status",), args.runs); l_status = median_run(hl, ("status",), args.runs)
    ratio = l_noop / s_noop if s_noop else 0
    results["hierarchy"] = {"small_pages": args.small, "large_pages": args.large,
                            "small_noop": s_noop, "large_noop": l_noop, "ratio": ratio,
                            "small_status": s_status, "large_status": l_status}
    print(f"hierarchy no-op: {args.small}={s_noop:.4f}s {args.large}={l_noop:.4f}s ratio={ratio:.2f}x (limit 8.0x)")
    if ratio > 8.0:
        raise SystemExit(f"FAIL: hierarchy no-op scaling superlinear ({ratio:.2f}x)")

    # 2. fully dirty incremental lifecycle + output equivalence
    root = base/"dirty"; n = max(4000, min(args.large, 8000))
    realistic_fixture(root, n)
    run(root, "build", "--all")
    noop = median_run(root, ("build",), args.runs)
    forced = median_run(root, ("build", "--all"), args.runs)
    content = sorted((root/"content").rglob("*.html"))
    originals = {p: p.read_text() for p in content}
    dirty_samples = []
    for run_index in range(args.runs):
        time.sleep(0.01); stamp = time.time()
        for p in content:
            p.write_text(originals[p] + f"<!-- dirty-all-{run_index} -->\n")
            bump(p, stamp)
        dirty_samples.append(run(root, "build"))
    dirty = statistics.median(dirty_samples)
    dirty_manifest = manifest(root)
    run(root, "build", "--all")
    full_manifest = manifest(root)
    ratio = dirty / (noop + forced) if noop + forced else 0
    results["dirty"] = {"pages": n, "noop": noop, "forced_full": forced, "dirty_all": dirty,
                        "sum": noop + forced, "overhead_ratio": ratio,
                        "output_equal": dirty_manifest == full_manifest,
                        "dirty_manifest": dirty_manifest, "full_manifest": full_manifest}
    print(f"dirty lifecycle ({n} pages): noop={noop:.4f}s forced={forced:.4f}s dirty={dirty:.4f}s ratio={ratio:.3f} (limit 1.35) equal={dirty_manifest == full_manifest}")
    if dirty_manifest != full_manifest:
        raise SystemExit("FAIL: fully dirty incremental output differs from forced full build")
    if ratio > 1.35:
        raise SystemExit(f"FAIL: full incremental rebuild overhead ratio {ratio:.3f} > 1.35")

    # 3. single-page update + equivalence
    leaf = content[len(content)//2]
    leaf_original = originals[leaf]
    single_samples = []
    for run_index in range(args.runs):
        time.sleep(0.01); stamp = time.time()
        leaf.write_text(leaf_original + f"<!-- single-{run_index} -->\n")
        bump(leaf, stamp)
        single_samples.append(run(root, "build"))
    single = statistics.median(single_samples)
    single_manifest = manifest(root)
    run(root, "build", "--all")
    full_manifest2 = manifest(root)
    results["single"] = {"single": single, "noop": noop, "output_equal": single_manifest == full_manifest2}
    print(f"single update: {single:.4f}s noop={noop:.4f}s equal={single_manifest == full_manifest2}")
    if single_manifest != full_manifest2:
        raise SystemExit("FAIL: single-page incremental output differs from full build")

if args.out:
    pathlib.Path(args.out).write_text(json.dumps(results, indent=2) + "\n")
print("PASS: large-site incremental scaling gates")
