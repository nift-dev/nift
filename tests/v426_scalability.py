#!/usr/bin/env python3
"""Fast deterministic scalability regression guards for v4.26.

These tests assert operation-count bounds and correctness across the indexed
and resource-aware components; large dedicated-host timing lives in
benchmarks/scalability_v426.py.
"""
from __future__ import annotations

import hashlib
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
        states = list((p.root / ".nift").rglob("auto-prune-state-*"))
        check(states, "automatic prune did not write namespace accounting state")
        state = states[0]
        dirty = [q for q in state.parent.glob("cache-dirty-*")]
        check(not dirty, "namespace cache remained dirty after successful automatic prune")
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
        check(not list(state.parent.glob("cache-dirty-*")),
              "publication was not followed by automatic cache maintenance")
    finally:
        p.close()



def cache_namespace_usage(shared_root, namespace_filter=None):
    """Independently calculate entry + unique-object bytes per namespace."""
    v1 = pathlib.Path(shared_root) / "v1"
    usage = {}
    if not v1.is_dir():
        return usage
    for ns_dir in sorted(q for q in v1.iterdir() if q.is_dir() and
                         q.name not in ("objects", "locks", "tmp")):
        if namespace_filter and ns_dir.name != namespace_filter:
            continue
        total = 0
        objects = set()
        for manifest in (ns_dir / "entries").rglob("*.json") if (ns_dir / "entries").exists() else []:
            if not manifest.is_file():
                continue
            total += manifest.stat().st_size
            try:
                doc = json.loads(manifest.read_text())
            except Exception:
                continue
            for item in doc.get("outputs", []) if isinstance(doc, dict) else []:
                if isinstance(item, dict) and item.get("type") == "file" and item.get("sha256"):
                    objects.add(item["sha256"])
        for sha in objects:
            obj = v1 / "objects" / sha[:2] / sha
            if obj.is_file():
                total += obj.stat().st_size
        usage[ns_dir.name] = {"bytes": total, "objects": len(objects)}
    return usage


def test_cache_namespace_isolation():
    root = pathlib.Path(tempfile.mkdtemp(prefix="nift-v426-ns-cache-"))
    try:
        shared = root / "shared-cache"
        def project(name, ns, limit, task_name, data_size, failing=False):
            p = Project()
            (p.root / "src").mkdir()
            (p.root / "src/in").write_text("in")
            tasks = {
                task_name: {
                    "command": "mkdir -p out && python3 -c \"open('out/data.bin','wb').write(b'x'*" + str(data_size) + ")\"",
                    "inputs": ["src/**"], "outputs": ["out/data.bin"], "cache": True,
                }
            }
            if failing:
                tasks["fail"] = {"command": "false", "cache": False}
            p.config(tasks, **{"task-cache-dir": str(shared), "task-cache-namespace": ns,
                               "task-cache-max-bytes": limit})
            return p
        def ns_id(configured):
            return "ns-" + hashlib.sha256(configured.encode()).hexdigest()[:16]
        alpha_ns = ns_id("ns-alpha")
        beta_ns = ns_id("ns-beta")
        def ns_dirs():
            v1 = shared / "v1"
            if not v1.exists():
                return []
            return sorted(q.name for q in v1.iterdir() if q.is_dir() and
                          q.name not in ("objects", "locks", "tmp"))
        # Namespace alpha publishes over budget, but its run fails overall so
        # automatic pruning is intentionally deferred. Namespace beta then runs
        # successfully with the same limit. Beta's maintenance must not clear
        # alpha's pending dirty state.
        a = project("alpha", "ns-alpha", 1000, "a", 3000, failing=True)
        b = project("beta", "ns-beta", 1000, "b", 100)
        try:
            r = a.run(["run", "--roots", "a", "fail", "--json"])
            check(r.returncode != 0, "alpha failing run unexpectedly succeeded")
            # Verify independent cache bytes exceed alpha's configured budget.
            before_dirs = ns_dirs()
            check(len(before_dirs) >= 1, "alpha did not create a namespace cache")
            alpha_usage = cache_namespace_usage(shared, alpha_ns)
            check(alpha_ns in alpha_usage and alpha_usage[alpha_ns]["bytes"] > 1000,
                  f"fixture did not exceed alpha budget: {alpha_usage}")
            _, db = b.json_run(["run", "b", "--json"])
            check(db.get("status") == "executed", f"beta publication failed: {db}")
            beta_state = list((shared / "v1").glob("auto-prune-state-*"))
            check(beta_state, "beta did not write namespace maintenance state")
            # Delete alpha output to force cache-hit restoration/fingerprinting
            # on the next successful alpha run, which must still run maintenance.
            (a.root / "out/data.bin").unlink()
            _, da = a.json_run(["run", "a", "--json"])
            check(da.get("status") in ("cache-hit", "up-to-date"), f"alpha rerun failed: {da}")
            usage = cache_namespace_usage(shared)
            check(alpha_ns in usage and usage[alpha_ns]["bytes"] <= 1000,
                  f"beta maintenance suppressed alpha pruning: {usage}")
            check(beta_ns in usage and usage[beta_ns]["bytes"] > 0,
                  f"beta namespace cache unexpectedly missing: {usage}")
            # Namespace-specific clean must not remove another namespace state.
            before = set((shared / "v1").glob("auto-prune-state-*"))
            clean = a.run(["cache", "clean", "--json"])
            check(clean.returncode == 0, f"namespace clean failed: {clean.stderr}")
            after = set((shared / "v1").glob("auto-prune-state-*"))
            alpha_state = shared / "v1" / ("auto-prune-state-" + alpha_ns)
            beta_state_path = shared / "v1" / ("auto-prune-state-" + beta_ns)
            check(alpha_state not in after and beta_state_path in after and
                  after == before - {alpha_state},
                  f"namespace clean removed another namespace state: before={before} after={after}")
            # Legacy shared dirty marker must conservatively force a scan, not skip.
            legacy = shared / "v1" / "cache-dirty"
            legacy.write_text("1\n")
            _, db2 = b.json_run(["run", "b", "--json"])
            check(db2.get("status") in ("executed", "up-to-date", "cache-hit"), "beta legacy run failed")
            # Corrupt namespace state must fall back to an authoritative scan and repair state.
            for state in (shared / "v1").glob("auto-prune-state-*"):
                state.write_text("corrupt state\n")
            _, db3 = b.json_run(["run", "b", "--json"])
            repaired = (shared / "v1" / ("auto-prune-state-" + beta_ns))
            check(db3.get("status") in ("executed", "up-to-date", "cache-hit") and
                  repaired.exists() and "schema 3" in repaired.read_text() and
                  ("namespace " + beta_ns) in repaired.read_text(),
                  f"corrupt state was not conservatively repaired: {db3}")
            # Outdated/legacy state format is untrusted and must be rescanned/replaced.
            repaired.write_text("limit 1000\nall 0\n")
            legacy.write_text("1\n")
            _, db4 = b.json_run(["run", "b", "--json"])
            check("schema 3" in repaired.read_text() and
                  ("namespace " + beta_ns) in repaired.read_text(),
                  "outdated state was trusted instead of scanned")
            legacy.unlink()
            # Different limits: maintain separate states and budget enforcement.
            a_hi = project("alpha-hi", "ns-alpha", 5000, "a", 1000, failing=True)
            b_lo = project("beta-lo", "ns-beta", 1000, "b", 100)
            try:
                # Both namespaces configured over budget with same project paths.
                _, da2 = a_hi.json_run(["run", "a", "--json"])
                _, db5 = b_lo.json_run(["run", "b", "--json"])
                sharing = {q.name: q.read_text() for q in (shared / "v1").glob("auto-prune-state-*")}
                check(any("limit 5000" in v for v in sharing.values()) and
                      any("limit 1000" in v for v in sharing.values()),
                      f"namespace limits were not tracked independently: {sharing}")
                # Alternating runs must not clear each other's dirty publication state.
                _, da3 = a_hi.json_run(["run", "a", "--json"])
                _, db6 = b_lo.json_run(["run", "b", "--json"])
                # Explicit namespace prune writes trusted state; subsequent clean
                # automatic run skips scanning and preserves the state file.
                p_a = a_hi.run(["cache", "prune", "--max-bytes=5000", "--json"])
                check(p_a.returncode == 0, f"explicit namespace prune failed: {p_a.stderr}")
                explicit_state = shared / "v1" / ("auto-prune-state-" + alpha_ns)
                check(explicit_state.exists(), "explicit namespace prune wrote no state")
                before_mtime = explicit_state.stat().st_mtime_ns
                _, da4 = a_hi.json_run(["run", "a", "--json"])
                check(explicit_state.stat().st_mtime_ns == before_mtime,
                      "clean run rescanned after explicit namespace prune")
                # Global clean clears every namespace plus legacy state and does not leave
                # another namespace's stale state behind.
                for state_file in (shared / "v1").glob("cache-dirty*"):
                    state_file.write_text("1\n")
                clean_all = b_lo.run(["cache", "clean", "--all-namespaces", "--json"])
                check(clean_all.returncode == 0, f"global cache clean failed: {clean_all.stderr}")
                check(not list((shared / "v1").glob("auto-prune-state*")) and
                      not list((shared / "v1").glob("cache-dirty*")),
                      "global clean left namespace maintenance state behind")
                # Concurrent namespace execution must preserve per-namespace isolation.
                a_hi.config({
                    "a": {"command": "mkdir -p out && python3 -c \"open('out/data.bin','wb').write(b'y'*800)\"",
                          "inputs": ["src/**"], "outputs": ["out/data.bin"], "cache": True}},
                    **{"task-cache-dir": str(shared), "task-cache-namespace": "ns-alpha",
                       "task-cache-max-bytes": 1500})
                b_lo.config({
                    "b": {"command": "mkdir -p out && python3 -c \"open('out/data.bin','wb').write(b'z'*800)\"",
                          "inputs": ["src/**"], "outputs": ["out/data.bin"], "cache": True}},
                    **{"task-cache-dir": str(shared), "task-cache-namespace": "ns-beta",
                       "task-cache-max-bytes": 1500})
                import concurrent.futures
                with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                    futs = [pool.submit(a_hi.run, ["run", "a", "--json"]),
                            pool.submit(b_lo.run, ["run", "b", "--json"])]
                    results = [f.result() for f in futs]
                check(all(r.returncode == 0 for r in results),
                      f"concurrent namespace runs failed: {[r.stderr for r in results]}")
                usage2 = cache_namespace_usage(shared)
                check(usage2.get(alpha_ns, {}).get("bytes", 0) <= 1500 and
                      usage2.get(beta_ns, {}).get("bytes", 0) <= 1500,
                      f"concurrent maintenance exceeded namespace budgets: {usage2}")
                # Global authoritative prune enforces a global limit for all namespaces.
                global_prune = a_hi.run(["cache", "prune", "--all-namespaces",
                                        "--max-bytes=12000", "--json"])
                check(global_prune.returncode == 0, f"global prune failed: {global_prune.stderr}")
                check(all(v["bytes"] <= 12000 for v in cache_namespace_usage(shared).values()),
                      f"global prune left over-budget namespace cache: {cache_namespace_usage(shared)}")
                # Global prune clears per-namespace fast-path state so the next
                # automatic run verifies against authoritative contents.
                check(not list((shared / "v1").glob("auto-prune-state*")),
                      "global prune left stale per-namespace state")
            finally:
                a_hi.close(); b_lo.close()
        finally:
            a.close(); b.close()
    finally:
        shutil.rmtree(root, ignore_errors=True)



def test_cache_fault_injection_and_global_accounting():
    import fcntl
    root = pathlib.Path(tempfile.mkdtemp(prefix="nift-v426-cache-fault-"))
    try:
        shared = root / "shared-cache"
        def make(name, ns, limit):
            p = Project()
            (p.root / "src").mkdir()
            (p.root / "src/in").write_text("v1")
            p.config({"build": {
                "command": "mkdir -p out && cp src/in out/result.txt",
                "inputs": ["src/**"], "outputs": ["out/result.txt"], "cache": True}},
                **{"task-cache-dir": str(shared), "task-cache-namespace": ns,
                   "task-cache-max-bytes": limit})
            return p
        a = make("a", "fault-alpha", 100000)
        b = make("b", "fault-beta", 100000)
        try:
            _, d1 = a.json_run(["run", "build", "--json"])
            check(d1.get("status") == "executed", "fault fixture initial run failed")
            ns_alpha = "ns-" + hashlib.sha256(b"fault-alpha").hexdigest()[:16]
            ns_beta = "ns-" + hashlib.sha256(b"fault-beta").hexdigest()[:16]
            marker = shared / "v1" / ("cache-dirty-" + ns_alpha)
            state = shared / "v1" / ("auto-prune-state-" + ns_alpha)
            check(state.exists(), "initial automatic maintenance wrote no state")
            before_entries = cache_namespace_usage(shared, ns_alpha)[ns_alpha]["bytes"]
            # Fault injection: a dangling symlink at the dirty-marker path cannot
            # be created for writing and exists() fails; Nift must not ignore that
            # error and publish a mutated cache that later looks clean.
            marker.unlink(missing_ok=True)
            os.symlink(str(root / "missing-dir" / "target"), marker)
            a.write("src/in", "v2")
            r = a.run(["run", "build", "--json"])
            check(r.returncode != 0,
                  f"dirty-marker write failure was ignored and mutation succeeded: {r.stdout[:300]}")
            after_fault = cache_namespace_usage(shared, ns_alpha)[ns_alpha]["bytes"]
            check(after_fault == before_entries,
                  f"cache changed despite failed dirty marker: {before_entries} -> {after_fault}")
            # Repair the path; the next run must succeed and avoid false cache hit.
            marker.unlink(missing_ok=True)
            _, d2 = a.json_run(["run", "build", "--json"])
            check(d2.get("status") == "executed" and (a.root / "out/result.txt").read_text() == "v2",
                  f"recovery after marker fault failed: {d2}")
            # Shared object accounting: alpha and beta produce identical content,
            # sharing one physical object while each namespace has its own entry.
            b.write("src/in", "v2")
            _, db = b.json_run(["run", "build", "--json"])
            check(db.get("status") == "executed", "shared-object beta run failed")
            usage_before = cache_namespace_usage(shared)
            manifests = list((shared / "v1").glob("*/entries"))
            entry_files = [m for e in manifests for m in e.rglob("*.json")]
            objects = [p for p in (shared / "v1" / "objects").rglob("*") if p.is_file()]
            check(len(entry_files) >= 2 and len(objects) >= 1,
                  f"shared object fixture malformed: entries={len(entry_files)} objects={len(objects)}")
            # Hold the key lock of one alpha entry to force an in-flight skip; the
            # result has warnings and must not be recorded as clean maintenance.
            key = None
            for mf in (shared / "v1" / ns_alpha / "entries").rglob("*.json"):
                key = mf.stem; break
            check(key is not None, "alpha manifest missing")
            lock_path = shared / "v1" / "locks" / ns_alpha / (key + ".lock")
            lock_path.parent.mkdir(parents=True, exist_ok=True)
            lock_file = open(lock_path, "a+")
            try:
                fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                a.write("src/in", "v3")
                # Run with a tiny budget so maintenance must evict alpha entries.
                a.config({"build": {
                    "command": "mkdir -p out && cp src/in out/result.txt",
                    "inputs": ["src/**"], "outputs": ["out/result.txt"], "cache": True}},
                    **{"task-cache-dir": str(shared), "task-cache-namespace": "fault-alpha",
                       "task-cache-max-bytes": 100})
                _, d3 = a.json_run(["run", "build", "--json"])
                check(state.exists() and marker.exists(),
                      "prune with skipped in-flight entries was recorded as clean")
            finally:
                fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)
                lock_file.close()
            _, d4 = a.json_run(["run", "build", "--json"])
            alpha_bytes = cache_namespace_usage(shared, ns_alpha)[ns_alpha]["bytes"]
            check(alpha_bytes <= 100, f"maintenance did not complete after lock release: {alpha_bytes}")
            # Global budget must count unique physical objects once, preserve
            # objects referenced by beta, reclaim orphans, and enforce aggregate.
            # Alpha maintenance removed its entries; the shared object still
            # referenced by beta must remain restorable.
            (b.root / "out/result.txt").unlink()
            _, dbb = b.json_run(["run", "build", "--json"])
            check(dbb.get("status") == "cache-hit" and
                  (b.root / "out/result.txt").read_text() == "v2",
                  f"shared object was lost while beta still referenced it: {dbb}")
            check((a.root / "out/result.txt").read_text() == "v3",
                  "alpha output changed unexpectedly after beta restore")
            orphan_dir = shared / "v1" / "objects" / "ff"
            orphan_dir.mkdir(parents=True, exist_ok=True)
            orphan = orphan_dir / ("f" * 64)
            orphan.write_bytes(b"orphan")
            check(orphan.exists(), "orphan fixture missing")
            gstatus_before = b.json_run(["cache", "status", "--json"])[1]
            # Compute aggregate physical bytes exactly within the documented
            # boundary: entry manifests + unique referenced objects.
            def physical_boundary():
                entries = [m for e in (shared / "v1").glob("*/entries") for m in e.rglob("*.json")]
                entry_bytes = sum(m.stat().st_size for m in entries)
                shas = set()
                for m in entries:
                    try:
                        doc = json.loads(m.read_text())
                    except Exception:
                        continue
                    for o in doc.get("outputs", []) if isinstance(doc, dict) else []:
                        if isinstance(o, dict) and o.get("type") == "file" and o.get("sha256"):
                            shas.add(o["sha256"])
                obj_bytes = sum((shared / "v1" / "objects" / sha[:2] / sha).stat().st_size
                                for sha in shas if (shared / "v1" / "objects" / sha[:2] / sha).is_file())
                return entry_bytes + obj_bytes
            # Force global budget below aggregate usage; all namespace states clear.
            limit = 1200
            gp = b.run(["cache", "prune", "--all-namespaces", f"--max-bytes={limit}", "--json"])
            check(gp.returncode == 0, f"global prune failed: {gp.stderr}")
            check(not orphan.exists(), "global prune did not reclaim orphan object")
            physical = physical_boundary()
            check(physical <= limit, f"global budget exceeded: {physical} > {limit}")
            check(not list((shared / "v1").glob("auto-prune-state*")),
                  "global prune left maintenance state")
            # Any surviving cached task must still restore or re-execute safely.
            _, dsurvive = b.json_run(["run", "build", "--json"])
            check(dsurvive.get("status") in ("cache-hit", "up-to-date", "executed") and
                  (b.root / "out/result.txt").read_text() == "v2",
                  f"post-global-prune restoration failed: {dsurvive}")
            gstatus_after = b.json_run(["cache", "status", "--json"])[1]
            check(gstatus_before.get("namespace") == ns_beta and
                  gstatus_after.get("namespace") == ns_beta,
                  "cache status omitted namespace identity")
            # External/older-version writes that do not create a v4.26 dirty
            # marker must invalidate the fast path via layout metadata mismatch.
            ext = make("ext", "external-writer", 700)
            try:
                _, de = ext.json_run(["run", "build", "--json"])
                check(de.get("status") == "executed", "external-writer fixture run failed")
                ext_ns = "ns-" + hashlib.sha256(b"external-writer").hexdigest()[:16]
                ext_entries = shared / "v1" / ext_ns / "entries"
                key = hashlib.sha256(b"external-writer-extra").hexdigest()
                extra = ext_entries / key[:2] / (key + ".json")
                extra.parent.mkdir(parents=True, exist_ok=True)
                extra.write_text(json.dumps({
                    "schema": 1, "key": key, "task": "external", "platform": "linux-x86_64",
                    "commandSha": "0" * 64, "configSha": "0" * 64, "durationMs": 1,
                    "exitCode": 0, "outputless": True, "outputs": []}))
                check(extra.exists(), "external manifest fixture missing")
                # Abandoned temporary object from an interrupted operation.
                (shared / "v1" / "tmp").mkdir(parents=True, exist_ok=True)
                abandoned = shared / "v1" / "tmp" / "abandoned-temp"
                abandoned.write_text("partial")
                _, de2 = ext.json_run(["run", "build", "--json"])
                check(de2.get("status") in ("cache-hit", "up-to-date"), f"external rerun failed: {de2}")
                check(not extra.exists(), "layout mismatch did not trigger authoritative maintenance scan")
                check(not abandoned.exists(), "maintenance did not remove abandoned temporary file")
                check(cache_namespace_usage(shared, ext_ns)[ext_ns]["bytes"] <= 700,
                      "external write left namespace over budget")
            finally:
                ext.close()
            # Repeated global clean/prune is idempotent and leaves consistent state.
            for _ in range(2):
                check(b.run(["cache", "prune", "--all-namespaces", "--max-bytes=1200"]).returncode == 0,
                      "repeated global prune failed")
                check(b.run(["cache", "clean", "--all-namespaces"]).returncode == 0,
                      "repeated global clean failed")
            check(physical_boundary() == 0, "global clean left physical cache bytes")
        finally:
            a.close(); b.close()
    finally:
        shutil.rmtree(root, ignore_errors=True)


def _load_coordinator_module():
    import importlib.util
    path = pathlib.Path(__file__).resolve().parents[1] / "tools" / "distributed_coordinator.py"
    spec = importlib.util.spec_from_file_location("distributed_coordinator_scalability", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _coord_record(job_id, **overrides):
    record = {
        "id": job_id, "project": "p", "key": job_id, "task": "t", "command": "true",
        "cwd": "", "platform": "linux-x86_64", "env": {}, "envMode": "inherit",
        "outputs": [], "minCpus": 1, "minMemoryMb": 0.0, "namedResources": {},
        "capabilities": [], "priority": 0, "criticalPath": 0, "maxAttempts": 3,
        "sourceRevision": "", "sourceArtifact": "", "sourceSize": 0,
        "timeoutSeconds": 300, "status": "pending", "worker": None, "lease": None,
        "lease_expires": 0, "attempts": 0, "submitted": 0.0, "finished": None,
        "exitCode": None, "stdout": "", "stderr": "", "resultOutputs": [], "error": "",
    }
    record.update(overrides)
    return record


def _coord_worker(worker_id, token_hash, **overrides):
    worker = {
        "id": worker_id, "platform": "p1", "cpus": 4, "memoryMb": 512,
        "named": {}, "capabilities": [], "heartbeat": 0,
        "token_hash": token_hash, "namespaces": ["*"], "registered": 0.0,
    }
    worker.update(overrides)
    return worker


def _record_matches_worker(record, worker, worker_platform, token, coord):
    if not coord.project_allowed(token, "worker", record["project"]):
        return False
    platform = str(record.get("platform", "") or "")
    if platform and platform != worker_platform:
        return False
    if max(1, int(record.get("minCpus", 1))) > int(worker.get("cpus", 0) or 0):
        return False
    need_mem = float(record.get("minMemoryMb", 0.0) or 0.0)
    have_mem = float(worker.get("memoryMb", 0.0) or 0.0)
    if need_mem > 0 and (have_mem <= 0 or need_mem > have_mem):
        return False
    caps = set(worker.get("capabilities", []) or [])
    if any(cap not in caps for cap in (record.get("capabilities", []) or [])):
        return False
    named = worker.get("named", {}) or {}
    for name, amount in (record.get("namedResources", {}) or {}).items():
        if int(amount) > int(named.get(name, 0)):
            return False
    return True


def test_heterogeneous_coordinator_ordering_and_constraints():
    import shutil as _shutil
    import tempfile as _tempfile
    dc = _load_coordinator_module()
    root = pathlib.Path(_tempfile.mkdtemp(prefix="nift-coord-het-"))
    coord = None
    try:
        tokens = {"allowed": [("worker", ("projallowed",))],
                  "denied": [("worker", ("projdenied",))]}
        coord = dc.Coordinator(root, tokens, lease_seconds=100.0,
                               checkpoint_events=100000, checkpoint_interval_seconds=0)
        records = {}
        for i in range(120):
            record = _coord_record(
                f"j{i:04d}", project=("projallowed" if i % 2 == 0 else "projdenied"),
                platform=("p1" if i % 3 else "p2"),
                capabilities=(["gpu"] if i % 5 == 0 else []),
                namedResources=({"slot": 1 + (i % 2)} if i % 3 == 0 else {}),
                minCpus=1 + (i % 4), minMemoryMb=float((i % 3) * 128),
                priority=i % 5, criticalPath=i % 3, submitted=float(i))
            records[record["id"]] = record
            coord.commit_new_job(record["id"], record)
        workers = {
            "w1": (_coord_worker("w1", coord.token_hash("allowed"), capabilities=["gpu"],
                                 named={"slot": 2}, cpus=4, memoryMb=512), "allowed"),
            "w2": (_coord_worker("w2", coord.token_hash("allowed"), cpus=1, memoryMb=0), "allowed"),
            "w3": (_coord_worker("w3", coord.token_hash("denied"), capabilities=["gpu"],
                                 named={"slot": 2}, platform="p2"), "denied"),
            "w4": (_coord_worker("w4", coord.token_hash("allowed"), capabilities=["gpu"],
                                 named={"slot": 2}, platform="p2"), "allowed"),
            "w5": (_coord_worker("w5", coord.token_hash("denied"), capabilities=["gpu"],
                                 named={"slot": 2}, platform="p1"), "denied"),
        }
        leased = set()
        for wid, (worker, token) in workers.items():
            platform = worker["platform"]
            for _ in range(len(records) + 5):
                expected = None
                for record in records.values():
                    if record["status"] != "pending":
                        continue
                    if not _record_matches_worker(record, worker, platform, token, coord):
                        continue
                    if expected is None or coord._job_sort_key(record) < coord._job_sort_key(expected):
                        expected = record
                got = coord.lease_next(worker, wid, platform, token, 5000.0)
                if expected is None:
                    check(got is None, f"leased ineligible job for {wid}: {got and got['id']}")
                    break
                check(got is not None and got["id"] == expected["id"],
                      f"heterogeneous ordering mismatch for {wid}: expected "
                      f"{expected['id']} got {got and got['id']}")
                check(got["id"] not in leased, f"duplicate lease for {got['id']}")
                leased.add(got["id"])
                records[got["id"]] = got
                check(_record_matches_worker(got, worker, platform, token, coord),
                      f"worker {wid} leased an ineligible job")
        check(leased == set(records), f"some heterogeneous jobs were never leased: "
              f"{sorted(set(records) - leased)[:5]}")
        check(not coord.pending_jobs, f"pending index retained leased jobs: {coord.pending_jobs}")
        check(not coord.pending_heaps, "empty pending heaps were retained")
        check(not coord._pending_entries, "pending entry cache retained leased jobs")
        # A feasible group recreated after its heap became empty must be visible
        # to a worker whose feasibility cache was built while it was absent.
        fresh_worker = _coord_worker("w4", coord.token_hash("allowed"), cpus=1, memoryMb=0)
        check(coord.lease_next(fresh_worker, "w4", "p1", "allowed", 5001.0) is None,
              "unexpected lease with empty pending set")
        recreated = _coord_record("jnew", project="projallowed", platform="p1",
                                  submitted=9999.0)
        coord.commit_new_job("jnew", recreated)
        got = coord.lease_next(fresh_worker, "w4", "p1", "allowed", 5002.0)
        check(got is not None and got["id"] == "jnew",
              "recreated eligibility group was not visible after feasible-cache build")
    finally:
        if coord: coord.close()
        _shutil.rmtree(root, ignore_errors=True)


def test_coordinator_concurrent_polling_and_slow_consumer():
    import http.client
    import shutil as _shutil
    import socket
    import tempfile as _tempfile
    import threading
    dc = _load_coordinator_module()
    root = pathlib.Path(_tempfile.mkdtemp(prefix="nift-coord-concurrent-"))
    coord = None
    server = None
    try:
        tokens = {"admin": [("rw", ("*",))]}
        coord = dc.Coordinator(root, tokens, lease_seconds=300.0,
                               checkpoint_events=1000000, checkpoint_interval_seconds=0)
        for i in range(60):
            record = _coord_record(f"{i + 1:032x}", project="p", key=f"job{i}",
                                   platform="p1", namedResources={"slot": 1},
                                   capabilities=["gpu"], priority=i % 5,
                                   submitted=float(i))
            coord.commit_new_job(record["id"], record)
        huge_id = f"{1000:032x}"
        small_id = f"{1001:032x}"
        coord.jobs[huge_id] = _coord_record(huge_id, project="p", status="done",
                                            stdout="x" * (6 * 1024 * 1024))
        coord.jobs[small_id] = _coord_record(small_id, project="p", status="done",
                                            stdout="small")
        server = dc.LocalHTTPServer(("127.0.0.1", 0), dc.make_handler(coord))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        port = server.server_address[1]
        class Client:
            def __init__(self):
                self.conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
            def req(self, method, path, body=None):
                raw = json.dumps(body).encode() if body is not None else None
                self.conn.request(method, path, raw,
                                  {"Content-Type": "application/json",
                                   "Authorization": "Bearer admin"})
                response = self.conn.getresponse()
                return response.status, json.loads(response.read().decode() or "{}")
            def close(self):
                self.conn.close()
        c0 = Client()
        for worker_name in ("w0", "w1", "w2", "w3"):
            st, _ = c0.req("POST", "/v1/workers/register",
                           {"id": worker_name, "platform": "p1", "cpus": 4,
                            "memoryMb": 1024, "named": {"slot": 2},
                            "capabilities": ["gpu"]})
            check(st == 200, "worker registration failed in concurrent test")
        c0.close()
        leased = []
        errors = []
        lock = threading.Lock()
        barrier = threading.Barrier(4)
        def poll_worker(index):
            client = Client()
            try:
                barrier.wait()
                for _ in range(30):
                    st, response = client.req("POST", f"/v1/workers/w{index}/poll",
                                              {"platform": "p1"})
                    if st != 200:
                        with lock: errors.append((st, response))
                        return
                    job = response.get("job")
                    if job:
                        with lock: leased.append(job)
            except Exception as exc:
                with lock: errors.append(str(exc))
            finally:
                client.close()
        threads = [threading.Thread(target=poll_worker, args=(i,)) for i in range(4)]
        for thread in threads: thread.start()
        for thread in threads: thread.join()
        check(not errors, f"concurrent poll errors: {errors[:3]}")
        ids = [job["id"] for job in leased]
        check(len(ids) == 60 and len(set(ids)) == 60,
              f"concurrent polling did not lease each job exactly once: "
              f"count={len(ids)} unique={len(set(ids))}")
        # Slow HTTP consumer on a multi-megabyte response must not block
        # unrelated coordinator requests.
        slow = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        except OSError:
            pass
        slow.connect(("127.0.0.1", port))
        slow.sendall((f"GET /v1/projects/p/jobs/{huge_id} HTTP/1.1\r\n"
                      f"Host: 127.0.0.1:{port}\r\nAuthorization: Bearer admin\r\n"
                      "Connection: close\r\n\r\n").encode())
        time.sleep(0.25)
        fast = Client()
        t0 = time.perf_counter()
        st, record = fast.req("GET", f"/v1/projects/p/jobs/{small_id}")
        elapsed = time.perf_counter() - t0
        fast.close()
        slow.close()
        check(st == 200 and record.get("id") == small_id,
              f"fast request during slow consumer failed: {st} {record}")
        check(elapsed < 1.5, f"slow HTTP consumer blocked unrelated request "
              f"for {elapsed:.3f}s")
    finally:
        if server:
            server.shutdown()
            server.server_close()
        if coord:
            coord.close()
        _shutil.rmtree(root, ignore_errors=True)


def test_coordinator_checkpoint_outside_lock_and_journal_retention():
    import http.client
    import shutil as _shutil
    import tempfile as _tempfile
    import threading
    dc = _load_coordinator_module()
    root = pathlib.Path(_tempfile.mkdtemp(prefix="nift-coord-deferred-"))
    coord = None
    server = None
    try:
        tokens = {"admin": [("rw", ("*",))]}
        coord = dc.Coordinator(root, tokens, lease_seconds=300.0,
                               checkpoint_events=1, checkpoint_interval_seconds=0)
        original_snapshot = coord._write_snapshot
        started = threading.Event()
        def slow_snapshot(jobs=None, workers=None, seq=None):
            started.set()
            time.sleep(0.35)
            return original_snapshot(jobs, workers, seq)
        coord._write_snapshot = slow_snapshot
        server = dc.LocalHTTPServer(("127.0.0.1", 0), dc.make_handler(coord))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        port = server.server_address[1]
        def request(client, method, path, body=None):
            raw = json.dumps(body).encode() if body is not None else None
            client.request(method, path, raw,
                           {"Content-Type": "application/json",
                            "Authorization": "Bearer admin"})
            response = client.getresponse()
            return response.status, json.loads(response.read().decode() or "{}")
        first_client = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        trigger_result = []
        def trigger():
            try:
                trigger_result.append(request(first_client, "POST", "/v1/projects/p/jobs",
                                              {"key": "first", "task": "t",
                                               "command": "true", "platform": "p1"}))
            except Exception as exc:
                trigger_result.append(str(exc))
        trigger_thread = threading.Thread(target=trigger)
        trigger_thread.start()
        check(started.wait(5.0), "deferred checkpoint did not start")
        # While the checkpoint snapshot is being written outside the lock, an
        # unrelated read and a new durable commit must make progress.
        concurrent = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        t0 = time.perf_counter()
        st_read, listing = request(concurrent, "GET", "/v1/workers")
        read_elapsed = time.perf_counter() - t0
        check(st_read == 200 and read_elapsed < 0.2,
              f"checkpoint serialization blocked unrelated read for {read_elapsed:.3f}s")
        t0 = time.perf_counter()
        st_second, second_record = request(concurrent, "POST", "/v1/projects/p/jobs",
                                           {"key": "second", "task": "t",
                                            "command": "true", "platform": "p1"})
        submit_elapsed = time.perf_counter() - t0
        check(st_second == 201 and submit_elapsed < 0.2,
              f"checkpoint serialization blocked concurrent commit for {submit_elapsed:.3f}s")
        trigger_thread.join(timeout=10)
        check(trigger_result and trigger_result[0][0] == 201,
              f"triggering submission failed: {trigger_result}")
        first_id = trigger_result[0][1]["id"]
        second_id = second_record["id"]
        concurrent.close()
        first_client.close()
        server.shutdown(); server.server_close(); server = None
        coord.close(); coord = None
        reloaded = dc.Coordinator(root, tokens, lease_seconds=300.0,
                                  checkpoint_events=100000, checkpoint_interval_seconds=0)
        try:
            check(first_id in reloaded.jobs and second_id in reloaded.jobs,
                  "compaction lost a job committed while the snapshot was being written")
            check(reloaded.jobs[first_id]["key"] == "first" and
                  reloaded.jobs[second_id]["key"] == "second",
                  "recovered jobs after concurrent checkpoint have wrong identity")
            check(reloaded._journal_seq >= 2, "journal sequence did not retain concurrent commit")
        finally:
            reloaded.close()
    finally:
        if server:
            server.shutdown(); server.server_close()
        if coord:
            coord.close()
        _shutil.rmtree(root, ignore_errors=True)


def test_sustained_heartbeats_multi_worker_checkpoint_cycles():
    import http.client
    import shutil as _shutil
    import tempfile as _tempfile
    import threading
    dc = _load_coordinator_module()
    root = pathlib.Path(_tempfile.mkdtemp(prefix="nift-coord-heartbeats-"))
    coord = None
    server = None
    try:
        tokens = {"admin": [("rw", ("*",))]}
        wall = [1000.0]; mono = [0.0]
        coord = dc.Coordinator(root, tokens, lease_seconds=2.0,
                               checkpoint_events=50, checkpoint_interval_seconds=0,
                               clock=lambda: wall[0], monotonic_clock=lambda: mono[0])
        checkpoints = [0]
        original_checkpoint = coord.checkpoint
        def counted_checkpoint():
            checkpoints[0] += 1
            original_checkpoint()
        coord.checkpoint = counted_checkpoint
        server = dc.LocalHTTPServer(("127.0.0.1", 0), dc.make_handler(coord))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        port = server.server_address[1]
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        def call(method, path, body=None):
            raw = json.dumps(body).encode() if body is not None else None
            conn.request(method, path, raw,
                         {"Content-Type": "application/json",
                          "Authorization": "Bearer admin"})
            response = conn.getresponse()
            return response.status, json.loads(response.read().decode() or "{}")
        workers = []
        for i in range(10):
            wid = f"w{i}"
            st, _ = call("POST", "/v1/workers/register",
                         {"id": wid, "platform": "p1", "cpus": 2, "memoryMb": 512,
                          "named": {}, "capabilities": []})
            check(st == 200, "multi-worker registration failed")
            st, job = call("POST", "/v1/projects/p/jobs",
                           {"key": f"hb{i}", "task": "t", "command": "true",
                            "platform": "p1"})
            check(st == 201, "multi-worker job submit failed")
            st, polled = call("POST", f"/v1/workers/{wid}/poll", {"platform": "p1"})
            assignment = polled.get("job")
            check(st == 200 and assignment, "multi-worker lease failed")
            workers.append((wid, "p", assignment["id"], assignment["lease"]))
        failures = []
        for cycle in range(12):
            for wid, project, job_id, lease in workers:
                mono[0] += 0.02; wall[0] += 0.02
                st, response = call("POST", f"/v1/workers/{wid}/heartbeat",
                                    {"project": project, "job": job_id, "lease": lease})
                if st != 200:
                    failures.append((st, response))
        check(not failures, f"sustained heartbeat failed: {failures[:3]}")
        check(checkpoints[0] >= 2,
              f"sustained heartbeat did not complete checkpoint cycles: {checkpoints[0]}")
        journal = root / "coordinator-journal.jsonl"
        journal_bytes = journal.stat().st_size if journal.exists() else 0
        check(journal_bytes < 200000,
              f"sustained heartbeat journal grew without bound: {journal_bytes} bytes")
        for wid, project, job_id, lease in workers:
            st, record = call("GET", f"/v1/projects/{project}/jobs/{job_id}")
            check(st == 200 and record.get("status") == "running" and
                  record.get("lease") == lease and record.get("worker") == wid,
                  f"unexpected lease expiry during sustained heartbeats: {st} {record}")
        conn.close()
    finally:
        if server:
            server.shutdown(); server.server_close()
        if coord:
            coord.close()
        _shutil.rmtree(root, ignore_errors=True)


def main():
    tests = [
        ("scheduler resource reconsideration bounds", test_scheduler_resource_reconsideration_bounds),
        ("shared input fingerprints and invalidation", test_shared_input_fingerprints_and_invalidation),
        ("lockfile parsing cache and invalidation", test_lockfile_parsing_cache_and_invalidation),
        ("incremental pruning against historical cache", test_incremental_pruning_against_historical_cache),
        ("cache namespace isolation", test_cache_namespace_isolation),
        ("cache fault injection and global accounting", test_cache_fault_injection_and_global_accounting),
        ("heterogeneous coordinator ordering and constraints", test_heterogeneous_coordinator_ordering_and_constraints),
        ("coordinator concurrent polling and slow consumer", test_coordinator_concurrent_polling_and_slow_consumer),
        ("coordinator checkpoint outside lock and journal retention", test_coordinator_checkpoint_outside_lock_and_journal_retention),
        ("sustained heartbeats multi-worker checkpoint cycles", test_sustained_heartbeats_multi_worker_checkpoint_cycles),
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
