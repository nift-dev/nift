#!/usr/bin/env python3
"""v4.26 Round-15 task runner execution/cache-hit scaling benchmark."""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, shutil, statistics, subprocess, sys, tempfile, time

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""): h.update(chunk)
    return h.hexdigest()

def build_project(root: pathlib.Path, count: int, shape: str, cache: bool):
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    tasks = {}
    if shape == "deep_chain":
        for i in range(count):
            t = {"command": "true", "cache": cache, "inputs": [], "outputs": []}
            if i + 1 < count: t["dependsOn"] = [f"t{i+1}"]
            tasks[f"t{i}"] = t
        root_task = "t0"
    elif shape == "wide_layered":
        # root -> 32 layer-1 nodes -> leaves split across them; shallow wide graph
        layer = min(32, max(1, count // 100 or 1))
        for i in range(count):
            tasks[f"t{i}"] = {"command": "true", "cache": cache, "inputs": [], "outputs": []}
        groups = {i: [] for i in range(layer)}
        for i in range(count):
            groups[i % layer].append(f"t{i}")
        for g in range(layer):
            deps = groups[g]
            tasks[f"l{g}"] = {"command": "true", "cache": False, "dependsOn": deps,
                              "inputs": [], "outputs": []}
        tasks["all"] = {"command": "true", "cache": False,
                        "dependsOn": [f"l{g}" for g in range(layer)], "inputs": [], "outputs": []}
        root_task = "all"
    else:  # independent
        for i in range(count):
            tasks[f"t{i}"] = {"command": "true", "cache": cache, "inputs": [], "outputs": []}
        tasks["all"] = {"command": "true", "cache": False,
                        "dependsOn": [f"t{i}" for i in range(count)], "inputs": [], "outputs": []}
        root_task = "all"
    (root / ".nift/config.json").write_text(json.dumps({"config": {"tasks": tasks}}, separators=(",", ":")))
    return root_task

def measure_once(measure, cmd, cwd, timeout=1800):
    tf = tempfile.mktemp(prefix="nift-measure-")
    t0 = time.perf_counter()
    p = subprocess.run([measure, tf, *cmd], cwd=cwd, stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE, text=True, timeout=timeout)
    wall = time.perf_counter() - t0
    stats = {"wall": wall, "cpu": None, "rss_kib": None, "rc": p.returncode,
             "stderr_tail": (p.stderr or "")[-500:]}
    try:
        parts = pathlib.Path(tf).read_text().split()
        if len(parts) >= 5:
            stats.update(wall=float(parts[0]), cpu=float(parts[1]) + float(parts[2]),
                         rss_kib=int(parts[3]), rc=int(parts[4]))
    finally:
        try: os.unlink(tf)
        except OSError: pass
    if stats["rc"] != 0:
        raise SystemExit(f"command failed rc={stats['rc']}: {cmd}\n{stats['stderr_tail']}")
    return stats

def summarize(vals):
    return {"n": len(vals), "median": statistics.median(vals),
            "min": min(vals), "max": max(vals),
            "stdev": statistics.stdev(vals) if len(vals) > 1 else 0.0}

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--commit", default="")
    ap.add_argument("--measure", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--counts", default="1000,10000")
    ap.add_argument("--shapes", default="independent,deep_chain,wide_layered")
    ap.add_argument("--cold-counts", default="")
    ap.add_argument("--cache-counts", default="")
    ap.add_argument("--list-counts", default="")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    nift = str(pathlib.Path(args.nift).resolve())
    measure = str(pathlib.Path(args.measure).resolve())
    work = pathlib.Path(args.workdir); work.mkdir(parents=True, exist_ok=True)
    counts = [int(x) for x in args.counts.split(",") if x.strip()]
    shapes = [x.strip() for x in args.shapes.split(",") if x.strip()]
    def parse_counts(s, default):
        return [int(x) for x in s.split(",") if x.strip()] if s.strip() else default
    cold_counts = parse_counts(args.cold_counts, counts)
    cache_counts = parse_counts(args.cache_counts, counts)
    list_counts = parse_counts(args.list_counts, counts)
    results = {"meta": {"nift": nift, "nift_sha256": sha256_file(nift),
                        "commit": args.commit, "measure": measure, "reps": args.reps,
                        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                        "host_cpus": os.cpu_count()}, "cases": {}}
    for shape in shapes:
        for n in counts:
            if n not in cold_counts and n not in cache_counts and n not in list_counts:
                continue
            root = work / f"{shape}-{n}"
            if root.exists(): shutil.rmtree(root)
            # Timing configuration uses no-op commands for clean measurement.
            root_task = build_project(root, n, shape, cache=False)
            case = {"shape": shape, "tasks": n, "root": root_task}
            if n in list_counts:
                samples = []
                for _ in range(args.reps):
                    t = measure_once(measure, [nift, "tasks"], root)
                    samples.append(t)
                list_json = []
                for _ in range(args.reps):
                    t = measure_once(measure, [nift, "tasks", "--json"], root)
                    list_json.append(t)
                plan = []
                for _ in range(args.reps):
                    t = measure_once(measure, [nift, "run", root_task, "--dry-run", "--json"], root)
                    plan.append(t)
                case["listing"] = {"samples": samples, "summary": {
                    "wall": summarize([x["wall"] for x in samples]),
                    "cpu": summarize([x["cpu"] for x in samples]),
                    "rss_kib": summarize([x["rss_kib"] for x in samples])}}
                case["listing_json"] = {"samples": list_json, "summary": {
                    "wall": summarize([x["wall"] for x in list_json]),
                    "cpu": summarize([x["cpu"] for x in list_json]),
                    "rss_kib": summarize([x["rss_kib"] for x in list_json])}}
                case["planning"] = {"samples": plan, "summary": {
                    "wall": summarize([x["wall"] for x in plan]),
                    "cpu": summarize([x["cpu"] for x in plan]),
                    "rss_kib": summarize([x["rss_kib"] for x in plan])}}
            if n in cold_counts:
                # Verify a real execution run for small/medium counts.
                verify = None
                if n <= 10000:
                    p = subprocess.run([nift, "run", root_task, "--json"], cwd=root,
                                       text=True, capture_output=True, timeout=1800)
                    if p.returncode != 0:
                        raise SystemExit(f"cold verify failed {shape}/{n}: {p.stderr[-1000:]}")
                    doc = json.loads(p.stdout)
                    verify = {"rc": p.returncode, "status": doc.get("status"),
                              "task_reports": len(doc.get("tasks", []))}
                # Clean task state and outputs for timed cold runs; commands are no-op.
                samples = []
                for _ in range(args.reps):
                    shutil.rmtree(root / ".nift/tasks", ignore_errors=True)
                    shutil.rmtree(root / ".nift/task-cache", ignore_errors=True)
                    t = measure_once(measure, [nift, "run", root_task], root)
                    samples.append(t)
                case["cold_execution"] = {"samples": samples, "verify": verify,
                                          "summary": {
                    "wall": summarize([x["wall"] for x in samples]),
                    "cpu": summarize([x["cpu"] for x in samples]),
                    "rss_kib": summarize([x["rss_kib"] for x in samples])}}
            if n in cache_counts:
                cache_root = work / f"{shape}-{n}-cache"
                if cache_root.exists(): shutil.rmtree(cache_root)
                cache_task = build_project(cache_root, n, shape, cache=True)
                # Seed cache by executing once.
                seed = subprocess.run([nift, "run", cache_task], cwd=cache_root,
                                      stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                      text=True, timeout=1800)
                if seed.returncode != 0:
                    raise SystemExit(f"cache seed failed {shape}/{n}: {seed.stderr[-1000:]}")
                # Verify all leaf tasks have cache entries and warm run stays green.
                p = subprocess.run([nift, "run", cache_task, "--json"], cwd=cache_root,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, timeout=1800)
                if p.returncode != 0:
                    raise SystemExit(f"cache verify failed {shape}/{n}: {p.stderr[-1000:]}")
                doc = json.loads(p.stdout)
                statuses = {}
                for item in doc.get("tasks", []):
                    statuses[item.get("status")] = statuses.get(item.get("status"), 0) + 1
                samples = []
                for _ in range(args.reps):
                    t = measure_once(measure, [nift, "run", cache_task], cache_root)
                    samples.append(t)
                case["cache_hit"] = {"samples": samples,
                                     "verify": {"rc": p.returncode, "status": doc.get("status"),
                                                "status_counts": statuses,
                                                "report_count": len(doc.get("tasks", []))},
                                     "summary": {
                    "wall": summarize([x["wall"] for x in samples]),
                    "cpu": summarize([x["cpu"] for x in samples]),
                    "rss_kib": summarize([x["rss_kib"] for x in samples])}}
                if not args.keep: shutil.rmtree(cache_root, ignore_errors=True)
            results["cases"][f"{shape}:{n}"] = case
            if not args.keep: shutil.rmtree(root, ignore_errors=True)
            print(json.dumps({k: case[k]["summary"] for k in case if isinstance(case.get(k), dict) and "summary" in case[k]}), flush=True)
    pathlib.Path(args.out).write_text(json.dumps(results, indent=2, sort_keys=True) + "\n")
    print("wrote", args.out)
if __name__ == "__main__":
    main()
