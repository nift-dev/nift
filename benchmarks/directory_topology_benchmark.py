#!/usr/bin/env python3
"""Directory-topology scaling benchmark for large Nift projects.

Generates equivalent tiny pages under different directory layouts so directory
structure is the independent variable. Measures forced full build, immediate
post-full no-op, warm no-op, status and single-page edit time, plus RSS, output
correctness and directory counts. Intended to run on a dedicated benchmark host.
"""
from __future__ import annotations
import argparse, hashlib, json, os, random, shutil, statistics, subprocess, sys, tempfile, time
from pathlib import Path

TOPOLOGIES = ("flat", "shallow", "sharded", "deep", "directory_heavy", "artic_like", "fitz_like")

def page_name(topo: str, i: int) -> str:
    if topo == "flat":
        return f"p{i}"
    if topo == "shallow":
        return f"g{i % 16}/p{i}"
    if topo == "sharded":
        return f"s{i % 1000}/p{i}"
    if topo == "deep":
        return f"l1/l2/l3/l4/g{i % 64}/p{i}"
    if topo == "directory_heavy":
        return f"d{i}/p{i}"
    if topo == "artic_like":
        return f"artworks/{i}/page-{i}"
    if topo == "fitz_like":
        family = ("object", "agent", "image", "iiif", "terminology", "exhibition", "publication", "places")[i % 8]
        return f"id/{family}/{i}"
    raise ValueError(topo)

def create_project(root: Path, topo: str, pages: int, threshold: int) -> None:
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    (root / "content").mkdir(parents=True, exist_ok=True)
    (root / "templates").mkdir(parents=True, exist_ok=True)
    (root / "public").mkdir(parents=True, exist_ok=True)
    (root / ".nift" / "config.json").write_text(json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html",
        "output-dir": "public/", "output-ext": ".html",
        "default-template": "templates/template.html",
        "build-threads": -1, "incremental-mode": "modified", "minify-exts": []}}))
    (root / "templates" / "template.html").write_text("T:$[page.title]|@content")
    os.environ["NIFT_INFO_PACK_THRESHOLD"] = str(threshold)
    tracked = []
    for i in range(pages):
        name = page_name(topo, i)
        path = root / "content" / (name + ".html")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f"body{i}\n")
        tracked.append([name, f"T{i}"])
    # Stream tracked.json to avoid a giant in-memory JSON list at million-page sizes.
    tp = root / ".nift" / "tracked.json"
    with tp.open("w") as f:
        f.write('{"tracked":[')
        for i, (name, title) in enumerate(tracked):
            if i: f.write(',')
            f.write(json.dumps({"name": name, "title": title, "template": "templates/template.html"}, separators=(",", ":")))
        f.write("]}\n")

def timed_run(nift: str, root: Path, args: list[str], env: dict[str, str], timeout: int):
    tfile = root / ".bench-time.txt"
    cmd = ["/usr/bin/time", "-f", "%e %U %S %M", "-o", str(tfile), nift, *args]
    t0 = time.perf_counter()
    p = subprocess.run(cmd, cwd=root, env=env, capture_output=True, text=True, timeout=timeout)
    wall = time.perf_counter() - t0
    raw = tfile.read_text().strip().splitlines()[-1].split() if tfile.exists() else []
    if p.returncode != 0:
        raise RuntimeError(f"{args} failed rc={p.returncode}\n{p.stdout[-2000:]}\n{p.stderr[-2000:]}")
    values = [float(x) for x in raw] if len(raw) == 4 else [0, 0, 0, 0]
    nift_internal = None
    marker = "time taken: "
    for line in p.stdout.splitlines():
        if marker in line:
            try: nift_internal = float(line.split(marker, 1)[1].split()[0])
            except Exception: pass
    return {"wall_s": round(wall, 4), "nift_internal_s": round(nift_internal, 4) if nift_internal is not None else None,
            "user_s": round(values[1], 4), "sys_s": round(values[2], 4),
            "peak_rss_mib": round(values[3] / 1024.0, 2), "stdout_tail": p.stdout[-500:]}

def count_dirs(root: Path, rel: str) -> int:
    base = root / rel
    dirs = set()
    for p in base.rglob("*"):
        if p.is_file(): dirs.add(str(p.parent))
    return len(dirs)

def run_one(nift: str, workdir: Path, topo: str, pages: int, samples: int, warmups: int,
            threshold: int, timeout: int, keep: bool) -> dict:
    root = workdir / f"{topo}-{pages}"
    if root.exists(): shutil.rmtree(root)
    root.mkdir(parents=True)
    create_project(root, topo, pages, threshold)
    env = os.environ.copy(); env["NIFT_INFO_PACK_THRESHOLD"] = str(threshold)
    result = {"topology": topo, "pages": pages, "threshold": threshold}
    result["full"] = timed_run(nift, root, ["build", "--all"], env, timeout)
    result["dirs"] = {"content": count_dirs(root, "content"), "public": count_dirs(root, "public"),
                      "metadata": count_dirs(root, ".nift/public")}
    result["immediate_post_full_noop"] = timed_run(nift, root, ["build"], env, timeout)
    for _ in range(warmups):
        timed_run(nift, root, ["build"], env, timeout)
    noops = [timed_run(nift, root, ["build"], env, timeout) for _ in range(samples)]
    result["warm_noop"] = {
        "samples": noops,
        "median_wall_s": round(statistics.median(x["wall_s"] for x in noops), 4),
        "min_wall_s": round(min(x["wall_s"] for x in noops), 4),
        "max_wall_s": round(max(x["wall_s"] for x in noops), 4),
        "median_peak_rss_mib": round(statistics.median(x["peak_rss_mib"] for x in noops), 2),
    }
    statuses = [timed_run(nift, root, ["status"], env, timeout) for _ in range(max(1, samples))]
    result["status"] = {"median_wall_s": round(statistics.median(x["wall_s"] for x in statuses), 4),
                        "min_wall_s": round(min(x["wall_s"] for x in statuses), 4),
                        "max_wall_s": round(max(x["wall_s"] for x in statuses), 4)}
    # Single-page edit and correctness.
    edit_name = page_name(topo, 0)
    edit_content = root / "content" / (edit_name + ".html")
    original = edit_content.read_text()
    edit_content.write_text("edited0\n")
    result["single_edit"] = timed_run(nift, root, ["build"], env, timeout)
    edit_output = root / "public" / (edit_name + ".html")
    if not edit_output.is_file() or edit_output.read_text() != "T:T0|edited0":
        raise AssertionError(f"edited output mismatch for {topo}/{pages}")
    edit_content.write_text(original)
    timed_run(nift, root, ["build"], env, timeout)
    if not keep: shutil.rmtree(root)
    return result

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--sizes", default="1000,10000")
    ap.add_argument("--topologies", default=",".join(TOPOLOGIES))
    ap.add_argument("--samples", type=int, default=3)
    ap.add_argument("--warmups", type=int, default=1)
    ap.add_argument("--threshold", type=int, default=10)
    ap.add_argument("--timeout", type=int, default=3600)
    ap.add_argument("--workdir", default="")
    ap.add_argument("--output", default="")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    sizes = [int(x) for x in a.sizes.split(",") if x]
    topos = [x for x in a.topologies.split(",") if x]
    nift = str(Path(a.nift).resolve())
    work = Path(a.workdir) if a.workdir else Path(tempfile.mkdtemp(prefix="nift-topology-"))
    work.mkdir(parents=True, exist_ok=True)
    all_results = []
    for topo in topos:
        for pages in sizes:
            print(f"[run] {topo} {pages} pages", flush=True)
            r = run_one(nift, work, topo, pages, a.samples, a.warmups, a.threshold, a.timeout, a.keep)
            all_results.append(r)
            print(json.dumps({k: r[k] for k in ("topology", "pages", "dirs", "full", "immediate_post_full_noop", "warm_noop", "status", "single_edit")}, indent=2), flush=True)
    out = {"nift": nift, "sizes": sizes, "topologies": topos, "results": all_results}
    text = json.dumps(out, indent=2)
    if a.output: Path(a.output).write_text(text + "\n")
    print("DONE", len(all_results), "cells")
if __name__ == "__main__": main()
