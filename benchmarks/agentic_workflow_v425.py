#!/usr/bin/env python3
"""Bounded real-world agentic / CI workflow demonstration for Nift v4.25.

Scenarios:
  * Python unit-test workflow: repeat test, agent edit, revert to cached result,
    branch switch, fresh Git worktree shared cache.
  * Compiled C++ library workflow: cold build/test, single-file incremental
    edit, A->B->A artifact restoration, deleted build directory recovery.
  * Failed-then-fixed CI pipeline: prerequisite cache reuse.
  * Concurrent agents: identical cacheable check deduplicated across processes.

Usage:
  python3 benchmarks/agentic_workflow_v425.py --nift /path/to/nift \
      --workdir /tmp/awork --out evidence.json
"""
from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import pathlib
import shutil
import subprocess
import sys
import time


def run_argv(argv, cwd, env=None, timeout=300):
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    t0 = time.perf_counter()
    proc = subprocess.run(argv, cwd=cwd, env=full_env, text=True,
                          capture_output=True, timeout=timeout)
    dt = time.perf_counter() - t0
    data = None
    try:
        data = json.loads(proc.stdout)
    except Exception:
        pass
    return proc, dt, data


def write_project(root, config, files):
    root = pathlib.Path(root)
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    (root / ".nift" / "config.json").write_text(json.dumps(config, indent=2) + "\n")
    for rel, content in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content)
    return root


def result_summary(proc, dt, data):
    status = data.get("status") if isinstance(data, dict) else None
    orig = data.get("original_duration_ms") if isinstance(data, dict) else None
    return {
        "returncode": proc.returncode,
        "seconds": round(dt, 4),
        "status": status,
        "original_duration_ms": orig,
    }


def python_workflow(nift, workdir, env):
    root = workdir / "py_project"
    files = {}
    for i in range(8):
        files[f"pkg/mod{i}.py"] = (
            f"def value(x):\n    return x * {i + 2} + {i}\n\n"
            f"def add(x, y):\n    return x + y\n")
    files["pkg/__init__.py"] = ""
    for i in range(4):
        mods = [j for j in range(8) if j % 4 == i]
        files[f"tests/test_group{i}.py"] = (
            "import unittest\n"
            + "".join(f"from pkg import mod{j}\n" for j in mods) +
            "class T(unittest.TestCase):\n"
            + "".join(
                f"    def test_{j}(self):\n"
                f"        self.assertEqual(mod{j}.value(3), 3*{j+2}+{j})\n"
                for j in mods) +
            "if __name__ == '__main__':\n    unittest.main()\n")
    config = {
        "config": {
            "tasks": {
                "py-test": {
                    "command": "python3 -B -m unittest discover -s tests -p 'test_*.py'",
                    "inputs": ["pkg/**", "tests/**"],
                    "cache": True,
                },
            }
        }
    }
    root = write_project(root, config, files)
    git_env = None
    if shutil.which("git"):
        git_env = os.environ.copy()
        git_env.update({"GIT_AUTHOR_NAME": "bench", "GIT_AUTHOR_EMAIL": "bench@example.invalid",
                        "GIT_COMMITTER_NAME": "bench", "GIT_COMMITTER_EMAIL": "bench@example.invalid"})
        subprocess.run(["git", "init", "-q"], cwd=root, env=git_env, check=True)
        subprocess.run(["git", "add", "."], cwd=root, env=git_env, check=True)
        subprocess.run(["git", "commit", "-qm", "base"], cwd=root, env=git_env, check=True)
    results = {}

    # Repeated test execution: cold then up-to-date.
    p, dt, data = run_argv([nift, "run", "py-test", "--json"], root, env=env)
    results["cold_test"] = result_summary(p, dt, data)
    p, dt, data = run_argv([nift, "run", "py-test", "--json"], root, env=env)
    results["repeated_test_unchanged"] = result_summary(p, dt, data)

    # Agent edit -> test -> revert to cached previous result.
    original = (root / "pkg/mod3.py").read_text()
    (root / "pkg/mod3.py").write_text(
        original.replace("return x * 5 + 3", "# refactored by agent\n    return (x * 5) + 3"))
    p, dt, data = run_argv([nift, "run", "py-test", "--json"], root, env=env)
    results["agent_edit_test"] = result_summary(p, dt, data)
    (root / "pkg/mod3.py").write_text(original)
    p, dt, data = run_argv([nift, "run", "py-test", "--json"], root, env=env)
    results["agent_revert_cached"] = result_summary(p, dt, data)

    # Git branch switching: build/test state on branch A and branch B share cache.
    results["git_branch_switch"] = {}
    if git_env is not None:
        subprocess.run(["git", "checkout", "-qb", "feature"], cwd=root, env=git_env, check=True)
        (root / "pkg/mod5.py").write_text(
            "# feature branch change\n" + (root / "pkg/mod5.py").read_text())
        subprocess.run(["git", "commit", "-qam", "feature"], cwd=root, env=git_env, check=True)
        p, dt, data = run_argv([nift, "run", "py-test", "--json"], root, env=env)
        results["git_branch_switch"]["feature_first"] = result_summary(p, dt, data)
        subprocess.run(["git", "checkout", "-q", "-"], cwd=root, env=git_env, check=True)
        p, dt, data = run_argv([nift, "run", "py-test", "--json"], root, env=env)
        results["git_branch_switch"]["back_to_base"] = result_summary(p, dt, data)
        # Fresh worktree shares the repository cache namespace.
        wt = workdir / "py_worktree"
        if wt.exists():
            shutil.rmtree(wt)
        base_branch = subprocess.check_output(["git", "rev-parse", "--abbrev-ref", "HEAD"],
                                              cwd=root, text=True).strip()
        subprocess.run(["git", "worktree", "add", "-q", "--detach", str(wt), "HEAD"],
                       cwd=root, env=git_env, check=True)
        p, dt, data = run_argv([nift, "run", "py-test", "--json"], wt, env=env)
        results["git_branch_switch"]["fresh_worktree"] = result_summary(p, dt, data)
        # Clean the branch stub so later scenarios are unaffected.
        subprocess.run(["git", "checkout", "-q", base_branch], cwd=root, env=git_env, check=True)
    return results


def cpp_workflow(nift, workdir, env):
    root = workdir / "cpp_project"
    files = {}
    for i in range(24):
        files[f"src/unit{i:02}.h"] = (
            f"#pragma once\n#include <vector>\n#include <numeric>\n"
            f"long long compute_unit{i:02}(int n);\n")
        files[f"src/unit{i:02}.cpp"] = (
            f'#include "unit{i:02}.h"\n'
            f"long long compute_unit{i:02}(int n) {{\n"
            f"    std::vector<long long> values;\n"
            f"    for (int k = 0; k < n; ++k) values.push_back((long long)k * {i + 1} + {i});\n"
            f"    return std::accumulate(values.begin(), values.end(), 0LL);\n"
            f"}}\n")
    files["src/main.cpp"] = (
        "#include <cstdio>\n" +
        "".join(f'#include "unit{i:02}.h"\n' for i in range(24)) +
        "int main(){ long long total = 0;\n" +
        "".join(f"total += compute_unit{i:02}({i % 7});\n" for i in range(24)) +
        'std::printf("%lld\\n", total); return 0; }\n')
    tasks = {}
    for i in range(24):
        tasks[f"obj{i:02}"] = {
            "command": f"mkdir -p build && g++ -O2 -std=c++17 -Isrc -c src/unit{i:02}.cpp -o build/unit{i:02}.o",
            "inputs": [f"src/unit{i:02}.cpp", f"src/unit{i:02}.h"],
            "outputs": [f"build/unit{i:02}.o"],
            "cache": True,
        }
    deps = [f"obj{i:02}" for i in range(24)]
    tasks["link"] = {
        "command": "g++ -O2 -std=c++17 build/unit*.o src/main.cpp -o build/app",
        "dependsOn": deps,
        "inputs": ["src/main.cpp", "build/unit*.o"],
        "outputs": ["build/app"],
        "cache": True,
    }
    tasks["test"] = {
        "command": "./build/app",
        "dependsOn": ["link"],
        "inputs": ["build/app"],
        "cache": True,
    }
    tasks["badcheck"] = {
        "command": "test -f fixed.flag",
        "dependsOn": ["link"],
        "cache": True,
    }
    root = write_project(root, {"config": {"tasks": tasks}}, files)
    results = {}

    p, dt, data = run_argv([nift, "run", "test", "--json"], root, env=env)
    results["cold_build_test"] = result_summary(p, dt, data)
    p, dt, data = run_argv([nift, "run", "test", "--json"], root, env=env)
    results["unchanged_build_test"] = result_summary(p, dt, data)

    # Single-unit edit: only that object, link and test re-execute.
    original = (root / "src/unit07.cpp").read_text()
    (root / "src/unit07.cpp").write_text(original.replace("(long long)k * 8 + 7",
                                                           "(long long)k * 8 + 17"))
    p, dt, data = run_argv([nift, "run", "test", "--json"], root, env=env)
    tasks_report = data.get("tasks", []) if isinstance(data, dict) else []
    results["single_file_edit"] = result_summary(p, dt, data)
    results["single_file_edit"]["executed_tasks"] = sorted(
        t.get("task") for t in tasks_report if t.get("status") == "executed")
    (root / "src/unit07.cpp").write_text(original)
    p, dt, data = run_argv([nift, "run", "test", "--json"], root, env=env)
    results["revert_to_cached_result"] = result_summary(p, dt, data)

    # Deleted build directory restored from cache without compiling.
    shutil.rmtree(root / "build", ignore_errors=True)
    p, dt, data = run_argv([nift, "run", "test", "--json"], root, env=env)
    results["deleted_build_dir_restore"] = result_summary(p, dt, data)
    results["deleted_build_dir_restore"]["app_exists"] = (root / "build/app").exists()

    # Failed pipeline preserves completed prereq; fix reuses it.
    p, dt, data = run_argv([nift, "run", "badcheck", "--json"], root, env=env, timeout=60)
    results["failing_pipeline"] = result_summary(p, dt, data)
    (root / "fixed.flag").write_text("1")
    p, dt, data = run_argv([nift, "run", "badcheck", "--json"], root, env=env, timeout=60)
    results["fixed_pipeline_reuses_link"] = result_summary(p, dt, data)
    tasks_report = data.get("tasks", []) if isinstance(data, dict) else []
    results["fixed_pipeline_reuses_link"]["executed_tasks"] = sorted(
        t.get("task") for t in tasks_report if t.get("status") == "executed")

    # Concurrent agents request an identical slow cacheable check.
    conc = write_project(
        workdir / "cpp_concurrent", {"config": {"tasks": {
            "agent-check": {
                "command": "printf x >> runs && sleep 0.5 && printf ok > result.txt",
                "inputs": ["input.txt"], "outputs": ["result.txt"], "cache": True,
            }}}}, {"input.txt": "1"})

    def one(_):
        p2, dt2, data2 = run_argv(
            [nift, "run", "agent-check", "--json"], conc,
            env={"NIFT_TASK_CACHE_DIR": str(workdir / "cpp_shared_cache")})
        return p2.returncode, result_summary(p2, dt2, data2)

    t0 = time.perf_counter()
    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as ex:
        consumers = list(ex.map(one, range(6)))
    wall = time.perf_counter() - t0
    statuses = sorted(c[1]["status"] or "error" for c in consumers)
    results["concurrent_agents"] = {
        "wall_seconds": round(wall, 4),
        "returncodes": [c[0] for c in consumers],
        "statuses": statuses,
        "producer_executions": len((conc / "runs").read_text()) if (conc / "runs").exists() else 0,
    }
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", required=True)
    parser.add_argument("--workdir", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    nift = os.path.abspath(args.nift)
    workdir = pathlib.Path(args.workdir).resolve()
    if workdir.exists():
        shutil.rmtree(workdir)
    workdir.mkdir(parents=True)
    env = {"NIFT_TASK_CACHE_DIR": str(workdir / "shared_cache"),
           "NIFT_TASK_CACHE_NAMESPACE": ""}
    # Remove empty env override that could confuse tasks; explicit namespace comes
    # from each project's repository/root derivation.
    env.pop("NIFT_TASK_CACHE_NAMESPACE", None)
    out = {
        "meta": {
            "nift": nift,
            "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "platform": os.uname().sysname + " " + os.uname().machine if hasattr(os, "uname") else sys.platform,
        },
        "python_workflow": python_workflow(nift, workdir, env),
        "cpp_workflow": cpp_workflow(nift, workdir, env),
    }
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print(json.dumps(out, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
