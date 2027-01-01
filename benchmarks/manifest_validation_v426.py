#!/usr/bin/env python3
"""Run the v4.26 manifest validation differential/benchmark matrix."""
from __future__ import annotations
import argparse, json, platform, pathlib, subprocess, sys, time

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--sizes", default="100,1000,10000,100000,1000000")
    ap.add_argument("--workloads", default="ordinary,wide,deep,adversarial,mixed,duplicate,ancestor,traversal")
    ap.add_argument("--operations", default="parse,validate,total")
    ap.add_argument("--impls", default="new")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--timeout", type=float, default=300.0)
    args = ap.parse_args()
    sizes = [int(x) for x in args.sizes.split(",") if x.strip()]
    workloads = [x for x in args.workloads.split(",") if x]
    operations = [x for x in args.operations.split(",") if x]
    impls = [x for x in args.impls.split(",") if x]
    results = []
    for entries in sizes:
        for workload in workloads:
            for operation in operations:
                for impl in impls:
                    if operation == "parse" and impl != impls[0]:
                        continue
                    cmd = [args.binary, "--bench", "--workload", workload,
                           "--entries", str(entries), "--impl", impl,
                           "--operation", operation, "--reps", str(args.reps)]
                    started = time.time()
                    try:
                        p = subprocess.run(cmd, text=True, capture_output=True,
                                           timeout=args.timeout)
                    except subprocess.TimeoutExpired:
                        rec = {"workload": workload, "entries": entries,
                               "operation": operation, "impl": impl,
                               "timeout": True, "timeout_seconds": args.timeout,
                               "elapsed_seconds": round(time.time() - started, 3)}
                        results.append(rec); print("TIMEOUT", workload, entries, operation, impl, flush=True)
                        continue
                    elapsed = round(time.time() - started, 3)
                    if p.returncode != 0:
                        rec = {"workload": workload, "entries": entries,
                               "operation": operation, "impl": impl,
                               "timeout": False, "error": (p.stderr or p.stdout)[-1000:],
                               "elapsed_seconds": elapsed}
                        results.append(rec); print("ERROR", workload, entries, operation, impl, p.stderr[-200:], flush=True)
                        continue
                    try:
                        rec = json.loads(p.stdout)
                    except Exception as exc:
                        rec = {"error": f"invalid JSON: {exc}", "stdout": p.stdout[-500:]}
                    rec["elapsed_seconds"] = elapsed
                    results.append(rec)
                    print(workload, entries, operation, impl,
                          f"wall={rec.get('wall_ms_median',0):.3f}ms",
                          f"cpu={rec.get('cpu_ms_total',0):.3f}ms",
                          f"rss={rec.get('peak_rss_kib',0)}KiB",
                          f"acc={rec.get('accepted')}", flush=True)
    out = {
        "schema": "nift-manifest-validation-benchmark-v1",
        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "host": {"platform": platform.platform(), "machine": platform.machine(),
                 "cpu_count": __import__("os").cpu_count()},
        "binary": str(pathlib.Path(args.binary).resolve()),
        "reps": args.reps,
        "timeout_seconds": args.timeout,
        "results": results,
    }
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print("wrote", args.out, "records", len(results))
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
