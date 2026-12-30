#!/usr/bin/env python3
"""Paired v4.25 vs v4.24 website-generator regression comparison on a fixture."""
from __future__ import annotations
import argparse
import hashlib
import json
import math
import os
import pathlib
import shutil
import statistics
import subprocess
import time


def summarize(samples):
    if not samples: return {}
    n = len(samples); mean = statistics.fmean(samples)
    sd = statistics.stdev(samples) if n > 1 else 0.0
    half = 1.96 * sd / math.sqrt(n) if n > 1 else 0.0
    return {"n": n, "mean_ms": round(mean * 1000, 3), "median_ms": round(statistics.median(samples) * 1000, 3),
            "sd_ms": round(sd * 1000, 3), "ci95_half_ms": round(half * 1000, 3),
            "ci95_half_pct": round(half / mean * 100, 3) if mean else 0.0}


def run_once(argv, cwd, timeout=600):
    t0 = time.perf_counter()
    p = subprocess.run([str(x) for x in argv], cwd=cwd, text=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout)
    return p.returncode, time.perf_counter() - t0


def run_rss(argv, cwd, timeout=1200):
    tf = "/tmp/nift-web-rss-time"
    if os.path.exists(tf): os.unlink(tf)
    t0 = time.perf_counter()
    p = subprocess.run(["/usr/bin/time", "-f", "%M", "-o", tf, "--", *[str(x) for x in argv]],
                       cwd=cwd, text=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout)
    dt = time.perf_counter() - t0
    rss = 0
    try: rss = int(open(tf).read().strip().splitlines()[-1])
    except Exception: pass
    try: os.unlink(tf)
    except OSError: pass
    return {"rc": p.returncode, "seconds": round(dt, 4), "rss_kib": rss}


def paired(a_fn, b_fn, blocks, warmups=1):
    for _ in range(warmups):
        a_fn(); b_fn()
    a, b, ratios = [], [], []
    for i in range(blocks):
        order = [("a", a_fn), ("b", b_fn), ("b", b_fn), ("a", a_fn)]
        if i % 2: order.reverse()
        ab, bb = [], []
        for label, fn in order:
            _, dt = fn()
            (ab if label == "a" else bb).append(dt)
            (a if label == "a" else b).append(dt)
        if statistics.fmean(bb) > 0: ratios.append(statistics.fmean(ab) / statistics.fmean(bb))
    sa, sb, sr = summarize(a), summarize(b), summarize(ratios)
    ratio = sa["mean_ms"] / sb["mean_ms"] if sb.get("mean_ms") else 0
    rci = sr.get("ci95_half_ms", 0) / sr.get("mean_ms", 0) * 100 if sr.get("mean_ms") else 0
    return {"baseline": sb, "candidate": sa,
            "candidate_over_baseline": round(ratio, 4),
            "paired_ratio": sr,
            "paired_ratio_ci95_pct": round(rci, 3),
            "precision_within_3pct": max(sa.get("ci95_half_pct", 0), sb.get("ci95_half_pct", 0), rci) <= 3.0,
            "raw_baseline_ms": [round(x * 1000, 3) for x in b],
            "raw_candidate_ms": [round(x * 1000, 3) for x in a],
            "raw_block_ratios": [round(x, 6) for x in ratios]}


def tree_hash(root):
    h = hashlib.sha256()
    files = sorted(p for p in (root / "public").rglob("*") if p.is_file())
    for p in files:
        h.update(p.relative_to(root / "public").as_posix().encode())
        h.update(b"\0")
        h.update(p.read_bytes())
    return {"files": len(files), "sha256": h.hexdigest()}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fixture", required=True)
    ap.add_argument("--candidate", required=True)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--noop-blocks", type=int, default=10)
    ap.add_argument("--targeted-blocks", type=int, default=6)
    ap.add_argument("--edit-blocks", type=int, default=6)
    ap.add_argument("--full-blocks", type=int, default=3)
    ap.add_argument("--sections", default="noop,targeted,single_edit_incremental,full_build")
    args = ap.parse_args()
    sections = {s.strip() for s in args.sections.split(",") if s.strip()}
    fixture = pathlib.Path(args.fixture).resolve()
    work = pathlib.Path(args.workdir).resolve()
    if work.exists(): shutil.rmtree(work)
    work.mkdir(parents=True)
    a_root = work / "candidate"; b_root = work / "baseline"
    subprocess.run(["cp", "-a", "--reflink=auto", str(fixture), str(a_root)], check=True)
    subprocess.run(["cp", "-a", "--reflink=auto", str(fixture), str(b_root)], check=True)
    candidate = os.path.abspath(args.candidate); baseline = os.path.abspath(args.baseline)
    # Warm caches/metadata and confirm both binaries accept the fixture.
    for binary, root in ((candidate, a_root), (baseline, b_root)):
        rc, _ = run_once([binary, "build"], root, timeout=1200)
        if rc != 0: raise SystemExit(f"warm build failed for {binary}: rc={rc}")
    out = {"meta": {"fixture": str(fixture), "candidate": candidate, "baseline": baseline,
                    "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                    "pages": len(json.loads((fixture / ".nift/tracked.json").read_text())["tracked"])}}
    if "noop" in sections:
        out["noop"] = paired(lambda: run_once([candidate, "build"], a_root),
                             lambda: run_once([baseline, "build"], b_root), args.noop_blocks)
    if "targeted" in sections:
        out["targeted"] = paired(lambda: run_once([candidate, "build", "specimens/123"], a_root),
                                 lambda: run_once([baseline, "build", "specimens/123"], b_root),
                                 args.targeted_blocks)
    if "single_edit_incremental" in sections:
        counter = {"n": 0}
        def edit_run(binary, root, tag):
            counter["n"] += 1
            value = f"edit-{tag}-{counter['n']}-{time.time_ns()}\n"
            (root / "content/specimens/50.html").write_text(value)
            return run_once([binary, "build"], root)
        out["single_edit_incremental"] = paired(
            lambda: edit_run(candidate, a_root, "a"),
            lambda: edit_run(baseline, b_root, "b"), args.edit_blocks)
    if "full_build" in sections:
        out["full_build"] = paired(lambda: run_once([candidate, "build", "--all"], a_root, timeout=1800),
                                   lambda: run_once([baseline, "build", "--all"], b_root, timeout=1800),
                                   args.full_blocks)
        out["full_build_rss"] = {
            "candidate": run_rss([candidate, "build", "--all"], a_root, timeout=1800),
            "baseline": run_rss([baseline, "build", "--all"], b_root, timeout=1800),
        }
    # Align the edited source and perform one final full build in both trees
    # before comparing generated public bytes.
    (a_root / "content/specimens/50.html").write_text("final-equal\n")
    (b_root / "content/specimens/50.html").write_text("final-equal\n")
    run_once([candidate, "build", "--all"], a_root, timeout=1800)
    run_once([baseline, "build", "--all"], b_root, timeout=1800)
    out["output_tree_equality"] = {
        "candidate": tree_hash(a_root), "baseline": tree_hash(b_root),
    }
    out["output_tree_equality"]["equal"] = (
        out["output_tree_equality"]["candidate"]["sha256"] ==
        out["output_tree_equality"]["baseline"]["sha256"])
    out["meta"]["sections"] = sorted(sections)
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print(json.dumps(out, indent=2, sort_keys=True))
    shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
