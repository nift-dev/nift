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


def main():
    tests = [
        ("scheduler resource reconsideration bounds", test_scheduler_resource_reconsideration_bounds),
        ("shared input fingerprints and invalidation", test_shared_input_fingerprints_and_invalidation),
        ("lockfile parsing cache and invalidation", test_lockfile_parsing_cache_and_invalidation),
        ("incremental pruning against historical cache", test_incremental_pruning_against_historical_cache),
        ("cache namespace isolation", test_cache_namespace_isolation),
        ("cache fault injection and global accounting", test_cache_fault_injection_and_global_accounting),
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
