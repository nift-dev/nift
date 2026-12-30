#!/usr/bin/env python3
"""Nift v4.25 task runner benchmark suite.

Measures existing named-task dispatch and website-build overhead against a
baseline Nift binary, plus functional task-runner workloads (graphs, cache
restoration, worktree sharing, deduplication). Raw samples and summary
statistics are written as JSON for preservation and review.

Usage:
  python3 benchmarks/task_runner_v425.py \
      --nift /path/to/v425/nift \
      --baseline /path/to/v424/nift \
      --workdir /path/to/scratch \
      --out evidence.json \
      [--reps 30] [--sections overhead,functional,website,tools]
"""
from __future__ import annotations

import argparse
import concurrent.futures
import json
import math
import os
import pathlib
import shutil
import statistics
import subprocess
import sys
import tempfile
import time


def summarize(samples):
    if not samples:
        return {}
    n = len(samples)
    mean = statistics.fmean(samples)
    sd = statistics.stdev(samples) if n > 1 else 0.0
    half = (1.96 * sd / math.sqrt(n)) if n > 1 else 0.0
    return {
        "n": n,
        "mean_ms": round(mean * 1000.0, 4),
        "median_ms": round(statistics.median(samples) * 1000.0, 4),
        "sd_ms": round(sd * 1000.0, 4),
        "ci95_half_ms": round(half * 1000.0, 4),
        "ci95_half_pct": round((half / mean * 100.0), 3) if mean else 0.0,
        "min_ms": round(min(samples) * 1000.0, 4),
        "max_ms": round(max(samples) * 1000.0, 4),
    }


def run_once(argv, cwd, env=None, timeout=180):
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    t0 = time.perf_counter()
    proc = subprocess.run(argv, cwd=cwd, env=full_env, text=True,
                          capture_output=True, timeout=timeout)
    dt = time.perf_counter() - t0
    return proc, dt


def timed_rss(argv, cwd, env=None, timeout=300):
    """Return (returncode, seconds, max_rss_kib, stdout, stderr)."""
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    time_tool = shutil.which("time") or "/usr/bin/time"
    fd, timefile = tempfile.mkstemp(prefix="nift-bench-time-")
    os.close(fd)
    try:
        t0 = time.perf_counter()
        proc = subprocess.run([time_tool, "-f", "%M", "-o", timefile, "--", *argv],
                              cwd=cwd, env=full_env, text=True,
                              capture_output=True, timeout=timeout)
        dt = time.perf_counter() - t0
        rss_kib = 0
        try:
            rss_kib = int(open(timefile).read().strip().splitlines()[-1])
        except Exception:
            pass
        return proc.returncode, dt, rss_kib, proc.stdout, proc.stderr
    finally:
        try:
            os.unlink(timefile)
        except OSError:
            pass


def paired_abba(a_fn, b_fn, blocks, warmups=2):
    """Interleaved ABBA pairing; returns mean/block-paired ratio statistics."""
    for _ in range(warmups):
        a_fn()
        b_fn()
    a = []
    b = []
    block_ratios = []
    for i in range(blocks):
        order = [("a", a_fn), ("b", b_fn), ("b", b_fn), ("a", a_fn)]
        if i % 2:
            order.reverse()
        a_block = []
        b_block = []
        for label, fn in order:
            _, dt = fn()
            (a_block if label == "a" else b_block).append(dt)
            (a if label == "a" else b).append(dt)
        if statistics.fmean(b_block) > 0:
            block_ratios.append(statistics.fmean(a_block) / statistics.fmean(b_block))
    sa, sb = summarize(a), summarize(b)
    sr = summarize(block_ratios)
    ratio = sa["mean_ms"] / sb["mean_ms"] if sb.get("mean_ms") else 0.0
    ratio_ci_pct = (sr.get("ci95_half_ms", 0.0) / sr.get("mean_ms", 0.0) * 100.0) if sr.get("mean_ms") else 0.0
    precision = max(sa.get("ci95_half_pct", 0.0), sb.get("ci95_half_pct", 0.0), ratio_ci_pct)
    return {
        "baseline": sb,
        "candidate": sa,
        "candidate_over_baseline_mean": round(ratio, 4),
        "paired_block_ratio": sr,
        "paired_ratio_ci95_pct": round(ratio_ci_pct, 3),
        "precision_within_3pct": precision <= 3.0,
        "raw_baseline_ms": [round(x * 1000.0, 4) for x in b],
        "raw_candidate_ms": [round(x * 1000.0, 4) for x in a],
        "raw_block_ratios": [round(x, 6) for x in block_ratios],
    }


def write_json(path, obj):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2, sort_keys=True) + "\n")


def make_task_project(root, config, files=None):
    root = pathlib.Path(root)
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    (root / ".nift" / "config.json").write_text(json.dumps(config, indent=2) + "\n")
    for name, content in (files or {}).items():
        p = root / name
        p.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(content, bytes):
            p.write_bytes(content)
        else:
            p.write_text(content)
    return root


def write_website_project(root, pages):
    root = pathlib.Path(root)
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    (root / "templates").mkdir(parents=True, exist_ok=True)
    (root / "content").mkdir(parents=True, exist_ok=True)
    (root / "templates" / "template.html").write_text(
        "<!doctype html><html><head><title>$[title]</title></head>"
        "<body><main>@content</main></body></html>\n")
    tracked = []
    for i in range(pages):
        name = f"p/{i}"
        content = root / "content" / f"{name}.html"
        content.parent.mkdir(parents=True, exist_ok=True)
        content.write_text(f"<h1>Page {i}</h1>\n<p>body {i}</p>\n")
        tracked.append({"name": name, "title": f"Page {i}", "template": "templates/template.html"})
    (root / ".nift" / "tracked.json").write_text(json.dumps({"tracked": tracked}, indent=2) + "\n")
    (root / ".nift" / "config.json").write_text(json.dumps({
        "config": {
            "content-dir": "content/",
            "content-ext": ".html",
            "output-dir": "public/",
            "output-ext": ".html",
            "default-template": "templates/template.html",
            "build-threads": -1,
            "incremental-mode": "modified",
            "minify-exts": [],
        }
    }, indent=2) + "\n")
    return root


def source_only_copy(src, dst):
    if dst.exists():
        shutil.rmtree(dst)
    dst.mkdir(parents=True)
    for rel in ("content", "templates"):
        shutil.copytree(src / rel, dst / rel)
    (dst / ".nift").mkdir()
    for rel in ("config.json", "tracked.json"):
        shutil.copy2(src / ".nift" / rel, dst / ".nift" / rel)


def bench_overhead(nift, baseline, workdir, blocks):
    results = {}

    simple = make_task_project(
        workdir / "overhead_simple",
        {"config": {"tasks": {"hello": "printf hi"}}})
    results["simple_dispatch"] = paired_abba(
        lambda: run_once([nift, "run", "hello"], simple),
        lambda: run_once([baseline, "run", "hello"], simple),
        blocks)

    inc = make_task_project(
        workdir / "overhead_structured",
        {"config": {"tasks": {"build": {
            "command": "mkdir -p out && printf payload > out/a.txt",
            "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}}}},
        {"src/in.txt": "data"})
    run_once([nift, "run", "build"], inc)
    results["structured_no_change"] = summarize(
        [run_once([nift, "run", "build"], inc)[1] for _ in range(max(20, blocks * 2))])

    dry = make_task_project(
        workdir / "overhead_dry_run",
        {"config": {"tasks": {"t": {
            "command": "true", "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}}}},
        {"src/in.txt": "data"})
    results["structured_dry_run"] = summarize(
        [run_once([nift, "run", "t", "--dry-run"], dry)[1] for _ in range(max(20, blocks * 2))])
    return results


def bench_functional(nift, workdir, blocks):
    results = {}

    # 1000-node dependency chain dry-run and no-change outputless graph.
    chain = make_task_project(workdir / "graph_chain_1000", {"config": {"tasks": {"n0": {"command": "true"}}}})
    tasks = {"n0": {"command": "true"}}
    for i in range(1, 1000):
        tasks[f"n{i}"] = {"command": "true", "dependsOn": [f"n{i-1}"]}
    make_task_project(chain, {"config": {"tasks": tasks}})
    chain_times = []
    for _ in range(30):
        proc, dt = run_once([nift, "run", "n999", "--dry-run", "--json"], chain)
        chain_times.append(dt)
    results["graph_1000_chain_dry_run"] = summarize(chain_times)

    # 1000 independent outputless tasks: cold dirty execution, then no-change skip.
    dirty_tasks = {f"t{i}": {"command": "true", "cache": True} for i in range(1000)}
    dirty = make_task_project(workdir / "graph_1000_independent", {"config": {"tasks": dirty_tasks}})
    names = [f"t{i}" for i in range(1000)]
    p, dirty_dt = run_once([nift, "run", *names, "--jobs", "16"], dirty, timeout=300)
    results["graph_1000_dirty"] = {
        "returncode": p.returncode,
        "seconds": round(dirty_dt, 4),
    }
    p, noop_dt = run_once([nift, "run", *names, "--jobs", "16"], dirty, timeout=300)
    results["graph_1000_no_change"] = {
        "returncode": p.returncode,
        "seconds": round(noop_dt, 4),
    }

    # Outputless cache hit from a fresh worktree/root.
    shared = workdir / "shared_cache_functional"
    cache_env = {"NIFT_TASK_CACHE_DIR": str(shared)}
    src = make_task_project(
        workdir / "cache_src",
        {"config": {"task-cache-namespace": "bench-outputless", "tasks": {
            "check": {"command": "python3 -c 'import time; time.sleep(0.15)'",
                      "inputs": ["src.txt"], "cache": True},
            "artifact": {"command": "cat input.bin > output.bin",
                         "inputs": ["input.bin"], "outputs": ["output.bin"],
                         "cache": True},
        }}}, {"src.txt": "v1", "input.bin": b"A" * (8 * 1024 * 1024)})
    p, _ = run_once([nift, "run", "check", "--json"], src, env=cache_env)
    fresh = make_task_project(
        workdir / "cache_fresh",
        {"config": {"task-cache-namespace": "bench-outputless", "tasks": {
            "check": {"command": "python3 -c 'import time; time.sleep(0.15)'",
                      "inputs": ["src.txt"], "cache": True}}}}, {"src.txt": "v1"})
    p, dt = run_once([nift, "run", "check", "--json"], fresh, env=cache_env)
    try:
        report = json.loads(p.stdout)
    except Exception:
        report = {}
    results["outputless_cache_hit"] = {
        "seconds": round(dt, 4),
        "status": report.get("status"),
        "original_duration_ms": report.get("original_duration_ms"),
    }

    # A -> B -> A artifact restoration for an 8 MiB file.
    p, _ = run_once([nift, "run", "artifact", "--json"], src, env=cache_env)
    (src / "input.bin").write_bytes(b"B" * (8 * 1024 * 1024))
    p, dt_b = run_once([nift, "run", "artifact", "--json"], src, env=cache_env)
    (src / "input.bin").write_bytes(b"A" * (8 * 1024 * 1024))
    p, dt_a_restore = run_once([nift, "run", "artifact", "--json"], src, env=cache_env)
    try:
        report = json.loads(p.stdout)
    except Exception:
        report = {}
    results["artifact_8mib_a_b_a_restore"] = {
        "restore_seconds": round(dt_a_restore, 4),
        "status": report.get("status"),
        "artifacts_restored": report.get("artifacts_restored"),
        "bytes_written": report.get("bytes_written"),
        "original_b_seconds": round(dt_b, 4),
    }

    # Shared cache across linked Git worktrees.
    if shutil.which("git"):
        wtbase = workdir / "worktree_shared"
        main = wtbase / "repo"
        main.mkdir(parents=True)
        env = os.environ.copy()
        env.update({"GIT_AUTHOR_NAME": "bench", "GIT_AUTHOR_EMAIL": "bench@example.invalid",
                    "GIT_COMMITTER_NAME": "bench", "GIT_COMMITTER_EMAIL": "bench@example.invalid"})
        subprocess.run(["git", "init", "-q"], cwd=main, env=env, check=True)
        make_task_project(main, {"config": {"tasks": {
            "wt": {"command": "printf wt > out.txt", "inputs": ["in.txt"],
                   "outputs": ["out.txt"], "cache": True, "portable": True}}}}, {"in.txt": "1"})
        subprocess.run(["git", "add", "."], cwd=main, env=env, check=True)
        subprocess.run(["git", "commit", "-qm", "init"], cwd=main, env=env, check=True)
        wt = wtbase / "worktree2"
        subprocess.run(["git", "worktree", "add", "-q", str(wt)], cwd=main, env=env, check=True)
        wt_cache = wtbase / "cache"
        wt_env = {"NIFT_TASK_CACHE_DIR": str(wt_cache)}
        p, dt1 = run_once([nift, "run", "wt", "--json"], main, env=wt_env)
        p, dt2 = run_once([nift, "run", "wt", "--json"], wt, env=wt_env)
        try:
            report = json.loads(p.stdout)
        except Exception:
            report = {}
        results["git_worktree_shared_restore"] = {
            "first_seconds": round(dt1, 4),
            "restore_seconds": round(dt2, 4),
            "status": report.get("status"),
            "source": report.get("source"),
        }

    # Concurrent identical cacheable task: 8 processes, one producer.
    conc = make_task_project(workdir / "dedup_concurrent", {"config": {"tasks": {
        "slow": {"command": "printf x >> runs && sleep 0.5 && printf done > out.txt",
                 "inputs": ["in.txt"], "outputs": ["out.txt"], "cache": True}}}}, {"in.txt": "1"})
    conc_env = {"NIFT_TASK_CACHE_DIR": str(workdir / "dedup_cache")}

    def one_consumer(_):
        return run_once([nift, "run", "slow", "--json"], conc, env=conc_env)

    t0 = time.perf_counter()
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        consumers = list(ex.map(one_consumer, range(8)))
    wall = time.perf_counter() - t0
    runs = (conc / "runs").read_text() if (conc / "runs").exists() else ""
    statuses = []
    for proc, _ in consumers:
        try:
            statuses.append(json.loads(proc.stdout).get("status"))
        except Exception:
            statuses.append(None)
    results["concurrent_dedup_8"] = {
        "wall_seconds": round(wall, 4),
        "producer_executions": len(runs),
        "statuses": sorted(str(s) for s in statuses),
        "returncodes": [p.returncode for p, _ in consumers],
    }

    # Realistic C++ incremental build workflow: compile/link/test with caching.
    cpp = workdir / "cpp_workflow"
    cpp_files = {}
    for i in range(12):
        cpp_files[f"src/unit{i}.h"] = f"#pragma once\nint unit{i}(int x);\n"
        cpp_files[f"src/unit{i}.cpp"] = (
            f'#include "unit{i}.h"\n'
            f"int unit{i}(int x) {{ return x + {i}; }}\n")
    cpp_files["src/main.cpp"] = '#include <cstdio>\n' + ''.join(
        f'#include "unit{i}.h"\n' for i in range(12)) + (
        "int main(){int s=0;" + ''.join(f"s+=unit{i}(1);" for i in range(12)) +
        'std::printf("%d\\n", s); return 0;}\n')
    cpp_tasks = {}
    for i in range(12):
        cpp_tasks[f"obj{i}"] = {
            "command": f"mkdir -p build && g++ -O2 -Isrc -c src/unit{i}.cpp -o build/unit{i}.o",
            "inputs": [f"src/unit{i}.cpp", f"src/unit{i}.h"],
            "outputs": [f"build/unit{i}.o"], "cache": True}
    deps = [f"obj{i}" for i in range(12)]
    cpp_tasks["link"] = {
        "command": "g++ -O2 build/unit*.o src/main.cpp -o build/app",
        "dependsOn": deps,
        "inputs": ["src/main.cpp", "build/unit*.o"],
        "outputs": ["build/app"], "cache": True}
    cpp_tasks["test"] = {
        "command": "test \"$(./build/app)\" = \"78\" && printf 'tests ok\\n'",
        "dependsOn": ["link"], "inputs": ["build/app"], "cache": True}
    cpp_root = make_task_project(cpp, {"config": {"tasks": cpp_tasks}}, cpp_files)
    cpp_env = {"NIFT_TASK_CACHE_DIR": str(workdir / "cpp_cache")}
    p, cpp_cold = run_once([nift, "run", "test", "--json"], cpp_root, env=cpp_env, timeout=300)
    p2, cpp_warm = run_once([nift, "run", "test", "--json"], cpp_root, env=cpp_env, timeout=300)
    shutil.rmtree(cpp_root / "build", ignore_errors=True)
    p3, cpp_restore = run_once([nift, "run", "test", "--json"], cpp_root, env=cpp_env, timeout=300)
    results["cpp_build_test_workflow"] = {
        "cold_returncode": p.returncode,
        "cold_seconds": round(cpp_cold, 4),
        "warm_returncode": p2.returncode,
        "warm_seconds": round(cpp_warm, 4),
        "restore_returncode": p3.returncode,
        "restore_seconds": round(cpp_restore, 4),
    }
    return results


def bench_website(nift, baseline, workdir, blocks):
    results = {}
    pages = 1000
    source = write_website_project(workdir / "website_source", pages)
    # Warm metadata with baseline in the source, then create independent copies.
    warm = workdir / "website_warm_tmp"
    if warm.exists():
        shutil.rmtree(warm)
    shutil.copytree(source, warm)
    subprocess.run([baseline, "build", "--all"], cwd=warm, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    a = workdir / "website_candidate"
    b = workdir / "website_baseline"
    for dst in (a, b):
        if dst.exists():
            shutil.rmtree(dst)
        shutil.copytree(warm, dst)
    results["incremental_noop_1000"] = paired_abba(
        lambda: run_once([nift, "build"], a),
        lambda: run_once([baseline, "build"], b),
        blocks, warmups=1)
    results["targeted_single_page_1000"] = paired_abba(
        lambda: run_once([nift, "build", "p/500"], a),
        lambda: run_once([baseline, "build", "p/500"], b),
        max(10, blocks // 2), warmups=1)

    # Full build timing and peak RSS on a fresh 1000-page project (interleaved).
    def full_run(binary, root):
        if root.exists():
            shutil.rmtree(root)
        source_only_copy(source, root)
        os.sync()
        result = timed_rss([binary, "build", "--all"], root, timeout=300)
        os.sync()
        return result

    full_a = []
    full_b = []
    full_blocks = max(6, blocks // 2)
    for i in range(full_blocks):
        order = [("a", nift, "full_a"), ("b", baseline, "full_b"),
                 ("b", baseline, "full_b"), ("a", nift, "full_a")]
        if i % 2:
            order.reverse()
        for label, binary, dirname in order:
            rc, dt, rss, _, err = full_run(binary, workdir / f"website_{dirname}")
            entry = {"seconds": round(dt, 4), "rss_kib": rss, "returncode": rc}
            (full_a if label == "a" else full_b).append(entry)
    results["full_build_1000"] = {
        "candidate": {
            "seconds": summarize([x["seconds"] for x in full_a]),
            "rss_kib": summarize([x["rss_kib"] / 1000.0 for x in full_a]) if False else
            round(statistics.fmean(x["rss_kib"] for x in full_a), 1),
            "raw": full_a,
        },
        "baseline": {
            "seconds": summarize([x["seconds"] for x in full_b]),
            "rss_kib": round(statistics.fmean(x["rss_kib"] for x in full_b), 1),
            "raw": full_b,
        },
    }
    root = results["full_build_1000"]
    bm = root["baseline"]["seconds"]["mean_ms"]
    cm = root["candidate"]["seconds"]["mean_ms"]
    root["candidate_over_baseline_mean"] = round(cm / bm, 4) if bm else 0.0
    return results


def bench_tools(nift, workdir, blocks):
    results = {}
    root = workdir / "tools_compare"
    make_task_project(root, {"config": {"tasks": {
        "hello": "printf hi",
        "inc": {"command": "printf payload > out.txt", "inputs": ["in.txt"],
                "outputs": ["out.txt"], "cache": True}}}}, {"in.txt": "1"})
    (root / "Makefile").write_text(
        ".PHONY: hello\nhello:\n\t@printf hi\n\nout.txt: in.txt\n\t@printf payload > out.txt\n")
    (root / "build.ninja").write_text(
        "rule hello\n  command = printf hi\nbuild hello: hello\n"
        "rule gen\n  command = printf payload > out.txt\n"
        "build out.txt: gen in.txt\n")
    tools = {}
    if shutil.which("make"):
        tools["make"] = ["make", "-s"]
    if shutil.which("ninja"):
        tools["ninja"] = ["ninja", "-q"] if False else ["ninja"]
    results["simple_dispatch"] = {}
    for name, cmd in tools.items():
        target = "hello"
        results["simple_dispatch"][name] = summarize(
            [run_once(cmd + [target], root, timeout=60)[1] for _ in range(blocks * 2)])
    results["simple_dispatch"]["nift"] = summarize(
        [run_once([nift, "run", "hello"], root, timeout=60)[1] for _ in range(blocks * 2)])
    results["simple_dispatch"]["sh"] = summarize(
        [run_once(["/bin/sh", "-c", "printf hi"], root, timeout=60)[1] for _ in range(blocks * 2)])

    # Incremental no-change: warm outputs first, then measure.
    if shutil.which("make"):
        run_once(["make", "-s", "out.txt"], root)
        results["no_change_target"] = {
            "make": summarize([run_once(["make", "-s", "out.txt"], root)[1]
                               for _ in range(blocks * 2)])}
    if shutil.which("ninja"):
        run_once(["ninja"], root)
        results.setdefault("no_change_target", {})["ninja"] = summarize(
            [run_once(["ninja"], root)[1] for _ in range(blocks * 2)])
    run_once([nift, "run", "inc"], root)
    results.setdefault("no_change_target", {})["nift"] = summarize(
        [run_once([nift, "run", "inc"], root)[1] for _ in range(blocks * 2)])
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", required=True)
    parser.add_argument("--baseline")
    parser.add_argument("--workdir")
    parser.add_argument("--out")
    parser.add_argument("--reps", type=int, default=20)
    parser.add_argument("--sections", default="overhead,functional,website,tools")
    args = parser.parse_args()

    nift = os.path.abspath(args.nift)
    baseline = os.path.abspath(args.baseline) if args.baseline else None
    sections = set(x.strip() for x in args.sections.split(",") if x.strip())
    owned = None
    if not args.workdir:
        owned = tempfile.TemporaryDirectory(prefix="nift-v425-bench-")
        workdir = pathlib.Path(owned.name)
    else:
        workdir = pathlib.Path(args.workdir).resolve()
        workdir.mkdir(parents=True, exist_ok=True)

    out = {
        "meta": {
            "nift": nift,
            "baseline": baseline,
            "reps": args.reps,
            "platform": os.uname().sysname + " " + os.uname().machine if hasattr(os, "uname") else sys.platform,
            "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        }
    }
    if "overhead" in sections and baseline:
        out["overhead"] = bench_overhead(nift, baseline, workdir, args.reps)
    if "functional" in sections:
        out["functional"] = bench_functional(nift, workdir, args.reps)
    if "website" in sections and baseline:
        out["website"] = bench_website(nift, baseline, workdir, args.reps)
    if "tools" in sections:
        out["tools"] = bench_tools(nift, workdir, args.reps)

    text = json.dumps(out, indent=2, sort_keys=True) + "\n"
    if args.out:
        pathlib.Path(args.out).parent.mkdir(parents=True, exist_ok=True)
        pathlib.Path(args.out).write_text(text)
    print(text)
    if owned:
        owned.cleanup()


if __name__ == "__main__":
    main()
