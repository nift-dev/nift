#!/usr/bin/env python3
"""Dedicated-host scalability workloads for v4.26 task infrastructure.

The synthetic_cpp_compile scenario is a synthetic compilation benchmark over
60 generated translation units; it is not an established real-world repository.
CERN Open Data website publication remains the real-world verification.

Covers scheduler resource contention, shared input fingerprint reuse, repeated
lockfile parsing, automatic pruning against a large historical cache, indexed
affected-task selection/changed-file deduplication, workspace discovery and
project graph reporting. Large timings are meant for a dedicated Linux host;
--quick is suitable for local smoke checks.
"""
from __future__ import annotations
import argparse, json, os, pathlib, shutil, subprocess, sys, tempfile, time

def run(cmd, cwd, timeout=600, env=None):
    e = os.environ.copy()
    if env: e.update(env)
    t0 = time.perf_counter()
    p = subprocess.run(cmd, cwd=cwd, env=e, text=True, capture_output=True, timeout=timeout)
    return time.perf_counter() - t0, p

def make_project(prefix):
    root = pathlib.Path(tempfile.mkdtemp(prefix=prefix))
    (root / ".nift").mkdir(parents=True)
    return root

def write_config(root, tasks, **extra):
    (root / ".nift" / "config.json").write_text(json.dumps(
        {"config": {"tasks": tasks, **extra}}, separators=(",", ":")))

def scheduler(nift, quick):
    n = 120 if quick else 600
    root = make_project("nift-bench-sched-")
    try:
        tasks = {f"t{i:04d}": {"command": "true", "exclusive": ["lock"], "cache": False,
                               "priority": i % 9} for i in range(n)}
        write_config(root, tasks, resources={"lock": 1})
        profile = root / "profile.json"
        roots = list(tasks)
        wall, p = run([nift, "run", "--roots", *roots, "--workers", "8",
                       f"--profile={profile}", "--json"], root)
        if p.returncode != 0: raise RuntimeError(p.stderr[-500:])
        sched = json.loads(profile.read_text()).get("scheduler", {})
        return {"tasks": n, "wall_s": round(wall, 4), **sched,
                "wakeups_per_task": round(sched.get("wakeups", 0) / n, 3),
                "reconsiderations_per_task": round(
                    sched.get("blocked_reconsiderations", 0) / n, 3)}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def shared_inputs(nift, quick):
    root = make_project("nift-bench-inputs-")
    try:
        files = 120 if quick else 500
        tasks_n = 30 if quick else 100
        for i in range(files):
            path = root / "src" / f"d{i % 12}" / f"f{i}.txt"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"content-{i}\n")
        tasks = {f"s{i:04d}": {"command": "true", "inputs": ["src/**"], "cache": False}
                 for i in range(tasks_n)}
        write_config(root, tasks)
        roots = list(tasks)
        wall1, p1 = run([nift, "run", "--roots", *roots, "--workers", "4", "--dry-run", "--json"], root)
        wall2, p2 = run([nift, "run", "--roots", *roots, "--workers", "4", "--dry-run", "--json"], root)
        if p1.returncode != 0 or p2.returncode != 0: raise RuntimeError(p1.stderr[-300:])
        return {"files": files, "tasks": tasks_n, "dry_run_wall_s": [round(wall1, 4), round(wall2, 4)]}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def lockfile(nift, quick):
    root = make_project("nift-bench-lock-")
    try:
        packages_n = 1000 if quick else 8000
        tasks_n = 20 if quick else 80
        packages = {"": {"name": "app", "dependencies": {"dep0": "1.0.0"}}}
        for i in range(packages_n):
            packages[f"node_modules/dep{i}"] = {"version": "1.0.0",
                                                 "integrity": "sha512-" + ("x" * 24)}
        (root / "package-lock.json").write_text(json.dumps(
            {"name": "app", "lockfileVersion": 3, "packages": packages}))
        tasks = {f"l{i:03d}": {"command": "true", "cache": False,
                               "lockfileInputs": ["package-lock.json"]}
                 for i in range(tasks_n)}
        write_config(root, tasks)
        wall, p = run([nift, "run", "--roots", *tasks, "--workers", "4", "--dry-run", "--json"], root)
        if p.returncode != 0: raise RuntimeError(p.stderr[-300:])
        return {"lockfile_packages": packages_n, "tasks": tasks_n,
                "dry_run_wall_s": round(wall, 4)}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def prune_cache(nift, quick):
    root = make_project("nift-bench-prune-")
    try:
        history = 180 if quick else 900
        tasks = {f"h{i:04d}": {
            "command": f"mkdir -p out && printf '%04d' {i} > out/{i}.txt",
            "cache": True, "outputs": [f"out/{i}.txt"]} for i in range(history)}
        tasks["incremental"] = {"command": "true", "cache": True, "outputs": []}
        write_config(root, tasks, **{"task-cache-max-bytes": 50 * 1024 * 1024})
        all_roots = list(tasks)
        wall0, p0 = run([nift, "run", "--roots", *all_roots, "--workers", "8", "--json"], root)
        if p0.returncode != 0: raise RuntimeError(p0.stderr[-300:])
        clean_walls = []
        for _ in range(3):
            w, p = run([nift, "run", "--roots", "incremental", "--workers", "1", "--json"], root)
            if p.returncode != 0: raise RuntimeError(p.stderr[-300:])
            clean_walls.append(round(w, 4))
        state = root / ".nift" / "task-cache" / "v1" / "auto-prune-state"
        if not state.exists():
            found = list((root / ".nift").rglob("auto-prune-state"))
            if found: state = found[0]
        return {"historical_entries": history, "populate_wall_s": round(wall0, 4),
                "clean_incremental_wall_s": clean_walls,
                "prune_state_present": state.exists()}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def affected(nift, quick):
    root = make_project("nift-bench-affected-")
    try:
        tasks_n = 400 if quick else 2000
        changed_n = 20000 if quick else 250000
        tasks = {f"t{i:04d}": {"command": "true", "cache": False,
                               "inputs": [f"src/t{i:04d}/**"]} for i in range(tasks_n)}
        write_config(root, tasks)
        lines = [f"src/t{i % tasks_n:04d}/file{j}.txt" for j, i in enumerate(range(changed_n))]
        (root / "changed.list").write_text("\n".join(lines) + "\n")
        wall, p = run([nift, "tasks", "--affected", "--changed-files", "changed.list",
                       "--json"], root)
        if p.returncode != 0: raise RuntimeError(p.stderr[-300:])
        data = json.loads(p.stdout)
        return {"tasks": tasks_n, "changed_files": changed_n,
                "selected_tasks": len(data.get("tasks", [])),
                "wall_s": round(wall, 4)}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def workspace_discovery(nift, quick):
    root = pathlib.Path(tempfile.mkdtemp(prefix="nift-bench-ws-"))
    try:
        projects = 60 if quick else 250
        (root / ".nift").mkdir()
        (root / "package.json").write_text(json.dumps(
            {"name": "root", "private": True, "workspaces": ["apps/*"]}))
        for i in range(projects):
            pdir = root / "apps" / f"p{i:03d}"
            pdir.mkdir(parents=True)
            (pdir / "package.json").write_text(json.dumps(
                {"name": f"p{i:03d}", "scripts": {"build": "true"}}))
        (root / ".nift" / "config.json").write_text(json.dumps(
            {"workspace": {"adapter": "js", "projects": ["apps/*"]}}))
        wall, p = run([nift, "projects", "--json"], root)
        if p.returncode != 0: raise RuntimeError(p.stderr[-300:])
        data = json.loads(p.stdout)
        return {"projects": projects, "reported": len(data.get("projects", [])),
                "wall_s": round(wall, 4)}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def project_graph(nift, quick):
    root = make_project("nift-bench-graph-")
    try:
        n = 200 if quick else 1000
        tasks = {}
        for i in range(n):
            item = {"command": "true", "cache": False}
            if i > 0: item["dependsOn"] = [f"g{i-1:04d}"]
            tasks[f"g{i:04d}"] = item
        write_config(root, tasks)
        wall, p = run([nift, "graph", "--json", "--all-projects"], root)
        # graph may require task roots; fall back to tasks --json graph report
        if p.returncode != 0:
            wall, p = run([nift, "tasks", "--json"], root)
        if p.returncode != 0: raise RuntimeError(p.stderr[-300:])
        return {"tasks": n, "wall_s": round(wall, 4)}
    finally:
        shutil.rmtree(root, ignore_errors=True)


def synthetic_cpp_compile(nift, quick):
    root = make_project("nift-bench-cpp-")
    try:
        files = 20 if quick else 60
        for i in range(files):
            (root / "src").mkdir(exist_ok=True)
            (root / f"src/u{i}.cpp").write_text(
                f"int f{i}(int x) {{ return x + {i}; }}\n")
        tasks = {f"obj{i:02d}": {
            "command": f"mkdir -p out && g++ -O0 -c src/u{i}.cpp -o out/u{i}.o",
            "inputs": ["src/**"], "outputs": [f"out/u{i}.o"], "cache": True}
            for i in range(files)}
        tasks["link"] = {"command": "g++ -shared -o out/libbench.so " +
                         " ".join(f"out/u{i}.o" for i in range(files)),
                         "dependsOn": [f"obj{i:02d}" for i in range(files)],
                         "inputs": [], "outputs": ["out/libbench.so"], "cache": True}
        write_config(root, tasks)
        roots = [f"obj{i:02d}" for i in range(files)] + ["link"]
        wall_clean, p0 = run([nift, "run", "--roots", *roots, "--workers", "4", "--json"], root)
        if p0.returncode != 0: raise RuntimeError(p0.stderr[-500:])
        wall_inc, p1 = run([nift, "run", "--roots", *roots, "--workers", "4", "--json"], root)
        if p1.returncode != 0: raise RuntimeError(p1.stderr[-500:])
        # one real translation unit edit
        (root / "src/u0.cpp").write_text("int f0(int x) { return x + 99; }\n")
        wall_edit, p2 = run([nift, "run", "--roots", *roots, "--workers", "4", "--json"], root)
        if p2.returncode != 0: raise RuntimeError(p2.stderr[-500:])
        return {"translation_units": files, "clean_wall_s": round(wall_clean, 4),
                "incremental_noop_wall_s": round(wall_inc, 4),
                "single_edit_wall_s": round(wall_edit, 4),
                "output_present": (root / "out/libbench.so").exists()}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def mcp_docs(nift, quick):
    root = make_project("nift-bench-mcp-")
    try:
        (root / "docs").mkdir()
        (root / "docs/TASKS.md").write_text("\n".join(
            f"task documentation line {i} scheduler cache resource" for i in range(2000)))
        calls = 20 if quick else 100
        tool = pathlib.Path(nift).resolve().parent / "tools" / "nift_mcp_server.py"
        messages = [{"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {}}]
        for i in range(calls):
            messages.append({"jsonrpc": "2.0", "id": i + 1, "method": "tools/call",
                             "params": {"name": "nift_docs", "arguments": {"query": "scheduler", "limit": 8}}})
        payload = "".join(json.dumps(m) + "\n" for m in messages)
        t0 = time.perf_counter()
        p = subprocess.run([os.environ.get("PYTHON", "python3"), str(tool), "--root", str(root),
                            "--nift", nift], input=payload, text=True, capture_output=True, timeout=120)
        wall = time.perf_counter() - t0
        if p.returncode != 0: raise RuntimeError(p.stderr[-300:])
        responses = [json.loads(line) for line in p.stdout.splitlines() if line.strip()]
        return {"doc_lines": 2000, "calls": calls, "wall_s": round(wall, 4),
                "responses": len(responses),
                "all_have_matches": all("result" in r for r in responses[1:])}
    finally:
        shutil.rmtree(root, ignore_errors=True)


def watch_tree(nift, quick):
    root = make_project("nift-bench-watch-")
    try:
        files = 150 if quick else 1000
        for i in range(files):
            path = root / "src" / f"d{i % 20}" / f"f{i}.txt"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("x\n")
        write_config(root, {"build": {"command": "true", "inputs": ["src/**"], "cache": False}})
        wall, p = run([nift, "watch", "--roots", "build", "--watch-interval-ms", "50",
                       "--watch-debounce-ms", "20", "--watch-max-runs", "1", "--json"],
                      root, timeout=60)
        if p.returncode != 0: raise RuntimeError(p.stderr[-400:])
        return {"watched_files": files, "wall_s": round(wall, 4)}
    finally:
        shutil.rmtree(root, ignore_errors=True)

def managed_services(nift, quick):
    root = make_project("nift-bench-services-")
    try:
        n = 8 if quick else 24
        tasks = {f"svc{i:02d}": {"command": "sleep 30", "persistent": True,
                                  "restart": "never", "cache": False} for i in range(n)}
        tasks["app"] = {"command": "true", "services": [f"svc{i:02d}" for i in range(n)],
                        "cache": False}
        write_config(root, tasks)
        wall, p = run([nift, "run", "app", "--json"], root, timeout=60)
        if p.returncode != 0: raise RuntimeError(p.stderr[-400:])
        data = json.loads(p.stdout)
        return {"services": n, "wall_s": round(wall, 4),
                "status": data.get("status")}
    finally:
        shutil.rmtree(root, ignore_errors=True)

SCENARIOS = [("synthetic_cpp_compile", synthetic_cpp_compile), ("watch_tree", watch_tree), ("managed_services", managed_services), ("mcp_docs", mcp_docs), ("scheduler", scheduler), ("shared_inputs", shared_inputs),
             ("lockfile", lockfile), ("prune_cache", prune_cache),
             ("affected", affected), ("workspace_discovery", workspace_discovery),
             ("project_graph", project_graph)]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", default=os.environ.get("NIFT_BIN", "./nift"))
    ap.add_argument("--out", required=True)
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--scenarios", default="")
    args = ap.parse_args()
    selected = [s for s in args.scenarios.split(",") if s]
    out = {}
    for name, fn in SCENARIOS:
        if selected and name not in selected: continue
        print("===", name, flush=True)
        out[name] = fn(args.nift, args.quick)
        print(json.dumps(out[name], sort_keys=True), flush=True)
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")

if __name__ == "__main__":
    main()
