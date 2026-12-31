#!/usr/bin/env python3
"""Paired dedicated-host website certification with wall/CPU/RSS statistics."""
from __future__ import annotations
import argparse, hashlib, json, math, os, pathlib, random, shutil, statistics, subprocess, tempfile, time

MEASURE = os.environ.get("NIFT_MEASURE", "/root/nift_measure")

def parse_time_file(path):
    try:
        parts = pathlib.Path(path).read_text().strip().splitlines()[-1].split()
        return float(parts[0]), float(parts[1]), float(parts[2]), int(parts[3])
    except Exception:
        return 0.0, 0.0, 0.0, 0

def run_once(binary, cwd, args=()):
    tf = tempfile.mktemp(prefix="nift-time-")
    try:
        proc = subprocess.run([MEASURE, tf, binary, *args],
                              cwd=cwd, text=True, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL, timeout=1800)
        wall, user, sys_, rss = parse_time_file(tf)
        return {"rc": proc.returncode, "wall": wall, "user": user, "sys": sys_,
                "cpu": user + sys_, "rss_kib": rss}
    finally:
        try: os.unlink(tf)
        except OSError: pass

def bootstrap_median_ci(values, seed=12345, samples=20000):
    vals = list(values)
    n = len(vals)
    if n == 0: return (0.0, 0.0)
    rng = random.Random(seed)
    meds = []
    for _ in range(samples):
        sample = [vals[rng.randrange(n)] for _ in range(n)]
        meds.append(statistics.median(sample))
    meds.sort()
    return meds[int(0.025 * samples)], meds[int(0.975 * samples)]

def summarize(vals):
    if not vals: return {}
    med = statistics.median(vals)
    lo, hi = bootstrap_median_ci(vals)
    mean = statistics.fmean(vals)
    sd = statistics.stdev(vals) if len(vals) > 1 else 0.0
    half = 1.96 * sd / math.sqrt(len(vals)) if len(vals) > 1 else 0.0
    return {"n": len(vals), "median": round(med, 5), "mean": round(mean, 5),
            "median_ci95": [round(lo, 5), round(hi, 5)],
            "median_ci95_half_pct": round((hi - lo) / 2.0 / med * 100.0, 3) if med else 0.0,
            "mean_ci95_half_pct": round(half / mean * 100.0, 3) if mean else 0.0,
            "min": round(min(vals), 5), "max": round(max(vals), 5)}

def tree_hash(root):
    h = hashlib.sha256()
    files = sorted(p for p in (root / "public").rglob("*") if p.is_file())
    for p in files:
        h.update(p.relative_to(root / "public").as_posix().encode())
        h.update(b"\0"); h.update(p.read_bytes())
    return {"files": len(files), "sha256": h.hexdigest()}

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fixture", required=True)
    ap.add_argument("--candidate", required=True)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--official", default="")
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--noop-blocks", type=int, default=60)
    ap.add_argument("--targeted-blocks", type=int, default=30)
    ap.add_argument("--edit-blocks", type=int, default=30)
    ap.add_argument("--full-blocks", type=int, default=30)
    args = ap.parse_args()
    fixtures = [("candidate", args.candidate), ("baseline", args.baseline)]
    if args.official: fixtures.append(("official", args.official))
    work = pathlib.Path(args.workdir)
    if work.exists(): shutil.rmtree(work)
    work.mkdir(parents=True)
    roots = {}
    for label, binary in fixtures:
        root = work / label
        subprocess.run(["cp", "-a", "--reflink=auto", args.fixture, str(root)], check=True)
        rc = subprocess.run([binary, "build"], cwd=root, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL, timeout=1800).returncode
        if rc != 0: raise SystemExit(f"warm build failed for {label}")
        roots[label] = root
    results = {"meta": {"fixture": args.fixture,
                        "binaries": {label: binary for label, binary in fixtures},
                        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                        "pages": len(json.loads((pathlib.Path(args.fixture) / ".nift/tracked.json").read_text())["tracked"]),
                        "methodology": "ABBA paired blocks; per-run wall, user/sys CPU and peak RSS from /usr/bin/time; median bootstrap 95% CI and mean CI reported; raw samples retained."}}
    def paired(section, commands, blocks):
        # commands: dict label -> (root, args)
        warm = 2
        for label in commands:
            for _ in range(warm):
                root, extra, binary = commands[label]
                run_once(binary, root, extra)
        samples = {label: [] for label in commands}
        block_rows = []
        for block in range(blocks):
            order = list(commands.keys()) + list(commands.keys())[::-1]
            if block % 2: order.reverse()
            for label in order:
                root, extra, binary = commands[label]
                res = run_once(binary, root, extra)
                if res["rc"] != 0: raise SystemExit(f"{label} failed in {section}")
                samples[label].append(res)
            base_mean = statistics.fmean(x["wall"] for x in samples["baseline"][-2:])
            cand_mean = statistics.fmean(x["wall"] for x in samples["candidate"][-2:])
            row = {"block": block, "wall_ratio": cand_mean / base_mean if base_mean else 0}
            for metric in ("wall", "cpu", "rss_kib"):
                bmean = statistics.fmean(x[metric] for x in samples["baseline"][-2:])
                cmean = statistics.fmean(x[metric] for x in samples["candidate"][-2:])
                row[metric + "_ratio"] = cmean / bmean if bmean else 0
            block_rows.append(row)
        out = {"blocks": blocks, "raw": samples,
               "block_ratios": block_rows,
               "summary": {}}
        for label, rows in samples.items():
            out["summary"][label] = {metric: summarize([r[metric] for r in rows])
                                     for metric in ("wall", "cpu", "rss_kib")}
        out["paired"] = {metric: summarize([r[metric + "_ratio"] for r in block_rows])
                         for metric in ("wall", "cpu", "rss_kib")}
        results[section] = out
    base_bin = args.baseline; cand_bin = args.candidate
    def cmds(extra):
        return {label: (str(roots[label]), list(extra), binary) for label, binary in fixtures}
    paired("noop", cmds([]), args.noop_blocks)
    paired("targeted", cmds(["build", "specimens/123"]), args.targeted_blocks)
    counter = {"n": 0}
    edit_samples = {label: [] for label, _ in fixtures}
    edit_blocks = []
    # single edit ABBA blocks with separate files per tree
    for block in range(args.edit_blocks):
        order = [label for label, _ in fixtures] + [label for label, _ in fixtures][::-1]
        if block % 2: order.reverse()
        per_label = {}
        for label in order:
            root, _, binary = (roots[label], [], dict(fixtures)[label])
            counter["n"] += 1
            (root / "content/specimens/50.html").write_text(f"edit-{label}-{counter['n']}-{time.time_ns()}\n")
            res = run_once(binary, root, [])
            if res["rc"] != 0: raise SystemExit("edit failed")
            edit_samples[label].append(res); per_label.setdefault(label, []).append(res)
        row = {"block": block}
        for metric in ("wall", "cpu", "rss_kib"):
            bm = statistics.fmean(x[metric] for x in per_label["baseline"])
            cm = statistics.fmean(x[metric] for x in per_label["candidate"])
            row[metric + "_ratio"] = cm / bm if bm else 0
        edit_blocks.append(row)
    results["single_edit_incremental"] = {
        "blocks": args.edit_blocks, "raw": edit_samples, "block_ratios": edit_blocks,
        "summary": {label: {metric: summarize([r[metric] for r in rows])
                            for metric in ("wall", "cpu", "rss_kib")}
                    for label, rows in edit_samples.items()},
        "paired": {metric: summarize([r[metric + "_ratio"] for r in edit_blocks])
                   for metric in ("wall", "cpu", "rss_kib")}}
    paired("full_build", cmds(["build", "--all"]), args.full_blocks)
    for label, _ in fixtures:
        r = roots[label]
        (r / "content/specimens/50.html").write_text("final-equal\n")
        subprocess.run([dict(fixtures)[label], "build", "--all"], cwd=r,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1800, check=True)
    hashes = {label: tree_hash(roots[label]) for label, _ in fixtures}
    base_hash = hashes["baseline"]["sha256"]
    results["output_tree_equality"] = {label: h for label, h in hashes.items()}
    results["output_tree_equality"]["candidate_equals_baseline"] = hashes["candidate"]["sha256"] == base_hash
    if "official" in hashes:
        results["output_tree_equality"]["official_equals_baseline"] = hashes["official"]["sha256"] == base_hash
    pathlib.Path(args.out).write_text(json.dumps(results, indent=2, sort_keys=True) + "\n")
    print(json.dumps({k: v.get("paired", v) for k, v in results.items() if k in ("noop","targeted","single_edit_incremental","full_build","output_tree_equality")}, indent=2, sort_keys=True))
if __name__ == "__main__":
    main()
