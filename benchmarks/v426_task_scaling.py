#!/usr/bin/env python3
"""v4.26 task graph scaling benchmark: listing and single-root dry-run."""
from __future__ import annotations
import argparse, json, pathlib, statistics, subprocess, time

def run_once(argv, cwd, env=None):
    import os
    e = os.environ.copy()
    if env: e.update(env)
    t0 = time.perf_counter()
    p = subprocess.run(argv, cwd=cwd, env=e, text=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=600)
    if p.returncode != 0:
        raise SystemExit(f"command failed {argv}: {p.stderr[-500:]}")
    return time.perf_counter() - t0

def summarize(samples):
    return {"n": len(samples), "median_ms": round(statistics.median(samples)*1000, 2),
            "min_ms": round(min(samples)*1000, 2), "max_ms": round(max(samples)*1000, 2),
            "stdev_ms": round(statistics.stdev(samples)*1000, 2) if len(samples)>1 else 0.0}

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--counts", default="1000,10000,50000,100000,500000")
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    nift = str(pathlib.Path(args.nift).resolve())
    work = pathlib.Path(args.workdir); work.mkdir(parents=True, exist_ok=True)
    results = {}
    for count in [int(x) for x in args.counts.split(",") if x.strip()]:
        project = work / str(count)
        cfg = project / ".nift" / "config.json"
        if not cfg.exists():
            cfg.parent.mkdir(parents=True, exist_ok=True)
            with open(cfg, "w") as f:
                f.write('{"config":{"tasks":{')
                for i in range(count):
                    if i: f.write(",")
                    f.write(f'"t{i}":{{"command":"true","cache":false}}')
                f.write("}}}")
        list_samples, plan_samples = [], []
        for _ in range(args.reps):
            list_samples.append(run_once([nift, "tasks", "--json"], project))
            plan_samples.append(run_once([nift, "run", "t0", "--dry-run", "--json"], project))
        results[str(count)] = {"listing": summarize(list_samples), "planning": summarize(plan_samples)}
    pathlib.Path(args.out).write_text(json.dumps(results, indent=2, sort_keys=True) + "\n")
    print(json.dumps(results, indent=2, sort_keys=True))
if __name__ == "__main__":
    main()
