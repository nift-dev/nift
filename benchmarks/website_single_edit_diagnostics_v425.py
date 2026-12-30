#!/usr/bin/env python3
"""Diagnose v4.25 vs v4.24 single-edit incremental differences on a large site.

Runs paired ABBA measurements while recording child wall, user and system CPU
times. Optional CPU pinning separates scheduler migration/noise from work inside
the child. Outputs raw samples and paired ratios.
"""
from __future__ import annotations
import argparse
import json
import math
import os
import pathlib
import resource
import shutil
import statistics
import subprocess
import time


def summarize(values):
    n = len(values)
    mean = statistics.fmean(values)
    sd = statistics.stdev(values) if n > 1 else 0.0
    half = 1.96 * sd / math.sqrt(n) if n > 1 else 0.0
    return {"n": n, "mean": round(mean, 6), "median": round(statistics.median(values), 6),
            "sd": round(sd, 6), "ci95_half": round(half, 6),
            "ci95_half_pct": round(half / mean * 100, 3) if mean else 0.0}


def measured(argv, cwd):
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    t0 = time.perf_counter()
    proc = subprocess.run([str(x) for x in argv], cwd=cwd,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1800)
    wall = time.perf_counter() - t0
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    if proc.returncode != 0:
        raise SystemExit(f"command failed rc={proc.returncode}: {argv}")
    return {"wall": wall,
            "user": after.ru_utime - before.ru_utime,
            "sys": after.ru_stime - before.ru_stime}


def paired_metric(a_samples, b_samples, block_ratios, key):
    a = [x[key] for x in a_samples]
    b = [x[key] for x in b_samples]
    ratios = [r[key] for r in block_ratios]
    sa, sb, sr = summarize(a), summarize(b), summarize(ratios)
    rel_ci = sr["ci95_half"] / sr["mean"] * 100 if sr["mean"] else 0.0
    return {"candidate": {k: round(v, 6) if isinstance(v, float) else v for k, v in sa.items()},
            "baseline": {k: round(v, 6) if isinstance(v, float) else v for k, v in sb.items()},
            "paired_ratio": {k: round(v, 6) if isinstance(v, float) else v for k, v in sr.items()},
            "paired_ratio_ci95_pct": round(rel_ci, 3),
            "precision_within_3pct": max(sa["ci95_half_pct"], sb["ci95_half_pct"], rel_ci) <= 3.0,
            "ratio_of_means": round(sa["mean"] / sb["mean"], 6) if sb["mean"] else 0.0,
            "raw_baseline": [round(x, 6) for x in a],
            "raw_candidate": [round(x, 6) for x in b],
            "raw_block_ratios": [round(x, 6) for x in ratios]}


def paired_blocks(a_fn, b_fn, blocks, warmups=1):
    for _ in range(warmups):
        a_fn(); b_fn()
    a, b, block_ratios = [], [], []
    for i in range(blocks):
        order = [("a", a_fn), ("b", b_fn), ("b", b_fn), ("a", a_fn)]
        if i % 2:
            order.reverse()
        ab, bb = [], []
        for label, fn in order:
            sample = fn()
            (ab if label == "a" else bb).append(sample)
            (a if label == "a" else b).append(sample)
        ratio = {}
        for key in ("wall", "user", "sys"):
            am = statistics.fmean(x[key] for x in ab)
            bm = statistics.fmean(x[key] for x in bb)
            ratio[key] = am / bm if bm else 0.0
        block_ratios.append(ratio)
    return a, b, block_ratios


def paired_edit(candidate, baseline, a_root, b_root, blocks, pin_cpu=None):
    old_affinity = os.sched_getaffinity(0)
    if pin_cpu is not None:
        os.sched_setaffinity(0, {pin_cpu})
    counter = {"n": 0}

    def edit_run(binary, root, tag):
        counter["n"] += 1
        value = f"edit-{tag}-{counter['n']}-{time.time_ns()}\n"
        (root / "content/specimens/50.html").write_text(value)
        return measured([binary, "build"], root)

    try:
        a, b, br = paired_blocks(
            lambda: edit_run(candidate, a_root, "a"),
            lambda: edit_run(baseline, b_root, "b"), blocks)
    finally:
        os.sched_setaffinity(0, old_affinity)
    return {"blocks": blocks, "pin_cpu": pin_cpu,
            "wall": paired_metric(a, b, br, "wall"),
            "user": paired_metric(a, b, br, "user"),
            "sys": paired_metric(a, b, br, "sys")}


def paired_noop(candidate, baseline, a_root, b_root, blocks):
    a, b, br = paired_blocks(
        lambda: measured([candidate, "build"], a_root),
        lambda: measured([baseline, "build"], b_root), blocks)
    return {"blocks": blocks,
            "wall": paired_metric(a, b, br, "wall"),
            "user": paired_metric(a, b, br, "user"),
            "sys": paired_metric(a, b, br, "sys")}


def paired_startup(candidate, baseline, blocks):
    a, b, br = paired_blocks(
        lambda: measured([candidate, "--version"], "/"),
        lambda: measured([baseline, "--version"], "/"), blocks, warmups=2)
    return {"blocks": blocks,
            "wall": paired_metric(a, b, br, "wall"),
            "user": paired_metric(a, b, br, "user"),
            "sys": paired_metric(a, b, br, "sys")}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fixture", required=True)
    ap.add_argument("--candidate", required=True)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--edit-blocks", type=int, default=40)
    ap.add_argument("--noop-blocks", type=int, default=30)
    ap.add_argument("--startup-blocks", type=int, default=300)
    ap.add_argument("--pin-cpu", type=int, default=0)
    args = ap.parse_args()
    fixture = pathlib.Path(args.fixture).resolve()
    work = pathlib.Path(args.workdir).resolve()
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    roots = {}
    for label in ("candidate", "baseline"):
        root = work / label
        subprocess.run(["cp", "-a", str(fixture), str(root)], check=True)
        binary = os.path.abspath(args.candidate if label == "candidate" else args.baseline)
        proc = subprocess.run([binary, "build", "--all"], cwd=root,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1800)
        if proc.returncode != 0:
            raise SystemExit(f"warm build failed for {label} rc={proc.returncode}")
        roots[label] = root
    candidate = os.path.abspath(args.candidate)
    baseline = os.path.abspath(args.baseline)
    out = {"meta": {"fixture": str(fixture), "candidate": candidate, "baseline": baseline,
                    "candidate_size": os.path.getsize(candidate),
                    "baseline_size": os.path.getsize(baseline),
                    "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                    "host_cpus": os.cpu_count()},
           "startup_version": paired_startup(candidate, baseline, args.startup_blocks),
           "single_edit_unpinned": paired_edit(candidate, baseline,
                                               roots["candidate"], roots["baseline"],
                                               args.edit_blocks, pin_cpu=None),
           "single_edit_pinned": paired_edit(candidate, baseline,
                                             roots["candidate"], roots["baseline"],
                                             args.edit_blocks, pin_cpu=args.pin_cpu),
           "noop_after_edit": paired_noop(candidate, baseline,
                                                     roots["candidate"], roots["baseline"],
                                                     args.noop_blocks)}
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    for section in ("startup_version", "single_edit_unpinned", "single_edit_pinned",
                    "noop_after_edit"):
        item = out[section]
        for metric in ("wall", "user", "sys"):
            if metric in item:
                m = item[metric]
                print(section, metric, "ratio", m["ratio_of_means"],
                      "paired", m["paired_ratio"]["mean"],
                      "CI%", m["paired_ratio_ci95_pct"],
                      "cand_ms", round(m["candidate"]["mean"] * 1000, 3),
                      "base_ms", round(m["baseline"]["mean"] * 1000, 3))
    shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
