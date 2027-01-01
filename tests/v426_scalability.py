#!/usr/bin/env python3
"""Fast deterministic scalability regression guards for v4.26.

These tests assert operation-count bounds and correctness across the indexed
and resource-aware components; large dedicated-host timing lives in
benchmarks/scalability_v426.py.
"""
from __future__ import annotations

import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

NIFT = os.environ.get("NIFT_BIN", "./nift")


class Project:
    def __init__(self, prefix="nift-v426-scale-"):
        self.root = pathlib.Path(tempfile.mkdtemp(prefix=prefix))

    def write(self, rel, text):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        return path

    def config(self, tasks, **extra):
        cfg = {"config": {"tasks": tasks, **extra}}
        self.write(".nift/config.json", json.dumps(cfg, indent=2) + "\n")

    def run(self, args, env=None, timeout=120):
        e = os.environ.copy()
        e["NIFT_BIN"] = NIFT
        if env:
            e.update(env)
        return subprocess.run([NIFT, *args], cwd=self.root, env=e, text=True,
                              capture_output=True, timeout=timeout)

    def json_run(self, args, env=None, timeout=120):
        proc = self.run([*args, "--json"], env=env, timeout=timeout)
        try:
            data = json.loads(proc.stdout)
        except Exception as exc:
            raise AssertionError(f"invalid JSON ({exc}) rc={proc.returncode} "
                                 f"stderr={proc.stderr[:400]} stdout={proc.stdout[:400]}")
        if proc.returncode != 0:
            raise AssertionError(f"command failed rc={proc.returncode}: {proc.stderr[:400]}")
        return proc, data

    def close(self):
        shutil.rmtree(self.root, ignore_errors=True)


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def test_scheduler_resource_reconsideration_bounds():
    p = Project()
    try:
        tasks = {}
        for i in range(120):
            tasks[f"t{i:03d}"] = {
                "command": "true", "exclusive": ["lock"], "cache": False,
                "priority": i % 7,
            }
        p.config(tasks, resources={"lock": 1}, **{"task-workers": 8})
        profile = p.root / "sched-profile.json"
        _, data = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "8",
                              f"--profile={profile}"])
        check(data.get("status") == "ok", f"scheduler contention run failed: {data.get('status')}")
        prof = json.loads(profile.read_text())
        sched = prof.get("scheduler", {})
        n = len(tasks)
        check(sched.get("blocked_enqueues", 0) >= n - 1,
              f"blocked tasks were not accounted for: {sched}")
        check(sched.get("wakeups", 0) <= n * 2,
              f"scheduler woke too many exclusive waiters: {sched}")
        check(sched.get("blocked_reconsiderations", 0) <= n * 4,
              f"scheduler reconsidered blocked tasks quadratically: {sched}")
        check(sched.get("heap_operations", 0) <= n * 30,
              f"scheduler heap operations grew unexpectedly: {sched}")
        check(all(t.get("status") == "executed" for t in data["tasks"]),
              "not all resource-contention tasks executed")
    finally:
        p.close()


def test_shared_input_fingerprints_and_invalidation():
    p = Project()
    try:
        for i in range(250):
            p.write(f"src/d{i % 10}/f{i}.txt", f"content-{i}\n")
        tasks = {}
        for i in range(40):
            tasks[f"shared{i:02d}"] = {
                "command": f"mkdir -p out && printf '%s' {i} > out/{i}.txt",
                "inputs": ["src/**"], "outputs": [f"out/{i}.txt"], "cache": True,
            }
        tasks["overlap"] = {
            "command": "mkdir -p out && printf overlap > out/overlap.txt",
            "inputs": ["src/d0/**", "src/d1/**"], "outputs": ["out/overlap.txt"],
            "cache": True,
        }
        p.config(tasks)
        _, first = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "6"])
        check(all(t.get("status") == "executed" for t in first["tasks"]),
              "first shared-input run did not execute all tasks")
        _, second = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "6"])
        check(all(t.get("status") in ("cache-hit", "up-to-date") for t in second["tasks"]),
              "shared-input cache was not reused across tasks")
        p.write("src/d0/f0.txt", "changed\n")
        _, third = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "6"])
        statuses = {t["task"]: t["status"] for t in third["tasks"]}
        check(all(statuses[f"shared{i:02d}"] == "executed" for i in range(40)),
              f"shared-input invalidation missed a task: {statuses}")
        check(statuses["overlap"] == "executed", "overlapping input change was missed")
        p.write("src/d5/f5.txt", "changed-again\n")
        _, fourth = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "6"])
        statuses = {t["task"]: t["status"] for t in fourth["tasks"]}
        check(statuses["overlap"] in ("cache-hit", "up-to-date"),
              "overlap task was invalidated by unrelated change")
    finally:
        p.close()


def test_lockfile_parsing_cache_and_invalidation():
    p = Project()
    try:
        lock = {
            "name": "app", "lockfileVersion": 3,
            "packages": {
                "": {"name": "app", "dependencies": {"left-pad": "1.0.0"}},
                "node_modules/left-pad": {"version": "1.0.0"},
                "node_modules/unrelated": {"version": "9.9.9"},
            },
        }
        p.write("package-lock.json", json.dumps(lock))
        tasks = {}
        for i in range(24):
            tasks[f"lock{i:02d}"] = {
                "command": f"mkdir -p out && printf '%s' {i} > out/{i}.txt",
                "lockfileInputs": ["package-lock.json"],
                "outputs": [f"out/{i}.txt"], "cache": True,
            }
        p.config(tasks)
        _, first = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "4"])
        check(all(t.get("status") == "executed" for t in first["tasks"]), "lockfile first run")
        _, second = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "4"])
        check(all(t.get("status") in ("cache-hit", "up-to-date") for t in second["tasks"]),
              "lockfile slice cache was not reused")
        lock["packages"]["node_modules/unrelated"]["version"] = "9.9.10"
        p.write("package-lock.json", json.dumps(lock))
        _, third = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "4"])
        check(all(t.get("status") in ("cache-hit", "up-to-date") for t in third["tasks"]),
              "unrelated lockfile change invalidated tasks")
        lock["packages"]["node_modules/left-pad"]["version"] = "1.0.1"
        p.write("package-lock.json", json.dumps(lock))
        _, fourth = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "4"])
        check(all(t.get("status") == "executed" for t in fourth["tasks"]),
              "relevant lockfile change failed to invalidate tasks")
    finally:
        p.close()


def test_incremental_pruning_against_historical_cache():
    p = Project()
    try:
        p.write("src/in", "x")
        tasks = {}
        for i in range(28):
            tasks[f"gen{i:02d}"] = {
                "command": f"mkdir -p out && python3 -c \"open('out/{i}.bin','wb').write(str({i}).encode()*1200)\"",
                "inputs": ["src/in"], "outputs": [f"out/{i}.bin"], "cache": True,
            }
        p.config(tasks, **{"task-workers": 4, "task-cache-max-bytes": 12000})
        _, data = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "4"])
        check(data.get("status") == "ok", "historical cache population failed")
        state = p.root / ".nift/task-cache/v1/auto-prune-state"
        # Single-project cache root may be under .nift/task-cache/v1; locate it.
        if not state.exists():
            candidates = list((p.root / ".nift").rglob("auto-prune-state"))
            check(candidates, "automatic prune did not write accounting state")
            state = candidates[0]
        check(not (state.parent / "cache-dirty").exists(),
              "cache remained dirty after successful automatic prune")
        before = state.read_text()
        before_mtime = state.stat().st_mtime_ns
        time.sleep(0.02)
        # A pure incremental cache-hit/up-to-date run must skip full rescanning.
        _, again = p.json_run(["run", "--roots", *tasks.keys(), "--workers", "4"])
        check(all(t.get("status") in ("cache-hit", "up-to-date") for t in again["tasks"]),
              "incremental cache run unexpectedly executed tasks")
        check(state.stat().st_mtime_ns == before_mtime and state.read_text() == before,
              "clean incremental run unnecessarily rescanned cache for pruning")
        # A new publication marks the cache dirty and must trigger maintenance.
        p.write("src/in", "y")
        _, changed = p.json_run(["run", "--roots", "gen00", "--workers", "1"])
        single = changed.get("tasks", [changed])[0]
        check(single.get("status") == "executed", "cache invalidation failed")
        check(not (state.parent / "cache-dirty").exists(),
              "publication was not followed by automatic cache maintenance")
    finally:
        p.close()


def main():
    tests = [
        ("scheduler resource reconsideration bounds", test_scheduler_resource_reconsideration_bounds),
        ("shared input fingerprints and invalidation", test_shared_input_fingerprints_and_invalidation),
        ("lockfile parsing cache and invalidation", test_lockfile_parsing_cache_and_invalidation),
        ("incremental pruning against historical cache", test_incremental_pruning_against_historical_cache),
    ]
    failures = []
    for name, fn in tests:
        print("===", name, flush=True)
        try:
            fn()
        except Exception as exc:
            failures.append(f"{name}: {exc}")
            print("FAIL", name, exc, flush=True)
    print(f"\nv426 scalability guards: {len(tests) - len(failures)} passed, {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
