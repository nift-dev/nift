#!/usr/bin/env python3
"""Comparative Nift v4.25 task-runner benchmarks.

Compares Nift with Make, Ninja, Just, Task, Turborepo, Nx and Bazel using
equivalent workloads where their models overlap, and explicitly marks
non-equivalent scenarios. Preserves raw samples and paired block-ratio CIs.

Usage:
  python3 benchmarks/competitive_runners_v425.py --nift /path/to/nift \
      --workdir /path/to/scratch --out evidence.json \
      [--dispatch-blocks 60] [--scales 100,1000,10000] \
      [--sections dispatch,scaling,workflows]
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
import time

TOOL_VERSIONS = {}
SELECTED_TOOLS = None
BUN = shutil.which("bun")
BUN_VERSION = ""

def turbo_package_manager():
    return f"bun@{BUN_VERSION}" if BUN else "npm@9.2.0"


def summarize(samples):
    if not samples:
        return {}
    n = len(samples)
    mean = statistics.fmean(samples)
    sd = statistics.stdev(samples) if n > 1 else 0.0
    half = 1.96 * sd / math.sqrt(n) if n > 1 else 0.0
    return {
        "n": n,
        "mean_ms": round(mean * 1000.0, 4),
        "median_ms": round(statistics.median(samples) * 1000.0, 4),
        "sd_ms": round(sd * 1000.0, 4),
        "ci95_half_ms": round(half * 1000.0, 4),
        "ci95_half_pct": round(half / mean * 100.0, 3) if mean else 0.0,
        "min_ms": round(min(samples) * 1000.0, 4),
        "max_ms": round(max(samples) * 1000.0, 4),
    }


def full_env(extra=None):
    env = os.environ.copy()
    env.update({"TURBO_TELEMETRY_DISABLED": "1", "NX_DAEMON": "false",
                "NO_COLOR": "1", "FORCE_COLOR": "0"})
    if extra:
        env.update(extra)
    return env


def run_once(argv, cwd, env=None, timeout=600, capture=False):
    t0 = time.perf_counter()
    proc = subprocess.run(
        [str(x) for x in argv], cwd=cwd, env=full_env(env), text=True,
        stdout=subprocess.PIPE if capture else subprocess.DEVNULL,
        stderr=subprocess.PIPE if capture else subprocess.DEVNULL,
        timeout=timeout)
    dt = time.perf_counter() - t0
    return proc, dt


def run_rss(argv, cwd, env=None, timeout=600):
    fd, timefile = __import__("tempfile").mkstemp(prefix="nift-comp-time-")
    os.close(fd)
    try:
        proc, dt = run_once(["/usr/bin/time", "-f", "%M", "-o", timefile,
                             "--", *[str(x) for x in argv]], cwd, env, timeout,
                            capture=True)
        rss = 0
        try:
            rss = int(open(timefile).read().strip().splitlines()[-1])
        except Exception:
            pass
        return {"rc": proc.returncode, "seconds": round(dt, 4),
                "rss_kib": rss,
                "stdout_tail": (proc.stdout or "")[-300:],
                "stderr_tail": (proc.stderr or "")[-300:]}
    finally:
        try:
            os.unlink(timefile)
        except OSError:
            pass


def paired_abba(a_fn, b_fn, blocks, warmups=2):
    for _ in range(warmups):
        a_fn()
        b_fn()
    a_samples, b_samples, block_ratios = [], [], []
    for i in range(blocks):
        order = [("a", a_fn), ("b", b_fn), ("b", b_fn), ("a", a_fn)]
        if i % 2:
            order.reverse()
        a_block, b_block = [], []
        for label, fn in order:
            _, dt = fn()
            (a_block if label == "a" else b_block).append(dt)
            (a_samples if label == "a" else b_samples).append(dt)
        if statistics.fmean(b_block) > 0:
            block_ratios.append(statistics.fmean(a_block) / statistics.fmean(b_block))
    sa, sb = summarize(a_samples), summarize(b_samples)
    sr = summarize(block_ratios)
    ratio_of_means = (sa["mean_ms"] / sb["mean_ms"]) if sb.get("mean_ms") else 0.0
    # Convert block ratio summary to a relative CI.
    ratio_ci_ms = sr.get("ci95_half_ms", 0.0)
    ratio_mean = sr.get("mean_ms", 0.0)
    precision = max(sa.get("ci95_half_pct", 0), sb.get("ci95_half_pct", 0),
                    (ratio_ci_ms / ratio_mean * 100.0) if ratio_mean else 0.0)
    return {
        "a": sa,
        "b": sb,
        "a_over_b_ratio_of_means": round(ratio_of_means, 4),
        "paired_block_ratio": sr,
        "paired_ratio_ci95_pct": round((ratio_ci_ms / ratio_mean * 100.0) if ratio_mean else 0.0, 3),
        "precision_within_3pct": precision <= 3.0,
        "raw_a_ms": [round(x * 1000.0, 4) for x in a_samples],
        "raw_b_ms": [round(x * 1000.0, 4) for x in b_samples],
        "raw_block_ratios": [round(x, 6) for x in block_ratios],
    }


def write(path, text, mode=None):
    path = pathlib.Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    if mode is not None:
        os.chmod(path, mode)


def bazel_shutdown(root):
    if not (pathlib.Path(root) / "MODULE.bazel").exists():
        return
    try:
        subprocess.run(["bazel", "shutdown"], cwd=root,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       timeout=120)
    except Exception:
        pass


def shared_node_tools(workdir):
    base = pathlib.Path(workdir) / "node-tools"
    if not (base / "node_modules" / ".bin" / "turbo").exists() or \
       not (base / "node_modules" / ".bin" / "nx").exists():
        base.mkdir(parents=True, exist_ok=True)
        write(base / "package.json", json.dumps({
            "name": "nift-bench-node-tools", "private": True,
            "dependencies": {"turbo": "2.5.6", "nx": "20.8.2"}}))
        subprocess.run(["npm", "install", "--no-audit", "--no-fund", "--no-package-lock"],
                       cwd=base, check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, timeout=600)
    return base / "node_modules"


def link_node_modules(root, node_modules):
    target = pathlib.Path(root) / "node_modules"
    if target.exists() or target.is_symlink():
        return
    try:
        target.symlink_to(node_modules, target_is_directory=True)
    except OSError:
        pass


def record_versions(nift, workdir, node_modules):
    global TOOL_VERSIONS
    cmds = {
        "nift": [nift, "--version"],
        "bun": ["bun", "--version"] if BUN else [],
        "make": ["make", "--version"],
        "ninja": ["ninja", "--version"],
        "just": ["just", "--version"],
        "task": ["task", "--version"],
        "bazel": ["bazel", "--version"],
    }
    turbo = node_modules / ".bin" / "turbo"
    nx = node_modules / ".bin" / "nx"
    if turbo.exists():
        cmds["turbo"] = [str(turbo), "--version"]
    if nx.exists():
        cmds["nx"] = [str(nx), "--version"]
    for name, cmd in cmds.items():
        if not cmd or (not shutil.which(cmd[0]) and not pathlib.Path(cmd[0]).exists()):
            TOOL_VERSIONS[name] = "unavailable"
            continue
        try:
            proc = subprocess.run([str(x) for x in cmd], text=True,
                                  capture_output=True, timeout=30)
            out = (proc.stdout or "") + (proc.stderr or "")
            lines = [l.strip() for l in out.splitlines() if l.strip()]
            if name == "nx":
                version_lines = [l for l in lines if "Local:" in l or "Global:" in l]
                TOOL_VERSIONS[name] = " ".join(version_lines[:2]) if version_lines else (lines[0] if lines else "unknown")
            else:
                TOOL_VERSIONS[name] = lines[0] if lines else "unknown"
        except Exception as exc:
            TOOL_VERSIONS[name] = f"error: {exc}"


# ---------------------------------------------------------------------------
# Dispatch fixtures

def dispatch_fixture(base, tool, nift, node_modules):
    root = pathlib.Path(base) / f"dispatch_{tool}"
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    if tool == "nift":
        write(root / ".nift/config.json", json.dumps(
            {"config": {"tasks": {"hello": "printf hi"}}}))
        return root, [nift, "run", "hello"], {}
    if tool == "make":
        write(root / "Makefile", ".PHONY: hello\nhello:\n\t@printf hi\n")
        return root, ["make", "-s", "hello"], {}
    if tool == "ninja":
        write(root / "build.ninja",
              "rule hello\n  command = printf hi\nbuild hello: hello\n")
        return root, ["ninja", "hello"], {}
    if tool == "just":
        write(root / "justfile", "hello:\n\t@printf hi\n")
        return root, ["just", "--quiet", "hello"], {}
    if tool == "task":
        write(root / "Taskfile.yml",
              'version: "3"\ntasks:\n  hello:\n    silent: true\n    cmds:\n      - printf hi\n')
        return root, ["task", "hello"], {}
    if tool == "turbo":
        link_node_modules(root, node_modules)
        write(root / "package.json", json.dumps({
            "name": "bench", "private": True, "packageManager": turbo_package_manager(),
            "scripts": {"hello": "printf hi"}}))
        write(root / "turbo.json", json.dumps({
            "tasks": {"hello": {"cache": False}}}))
        return root, [str(node_modules / ".bin/turbo"), "run", "hello",
                      "--no-daemon", "--ui=stream", "--output-logs=errors-only",
                      "--single-package"], {"TURBO_TELEMETRY_DISABLED": "1"}
    if tool == "nx":
        link_node_modules(root, node_modules)
        write(root / "package.json", json.dumps({
            "name": "bench-ws", "private": True, "workspaces": ["apps/*"]}))
        write(root / "nx.json", json.dumps({"targetDefaults": {"hello": {"cache": False}}}))
        write(root / "apps/bench/package.json", json.dumps({"name": "bench", "version": "1.0.0"}))
        write(root / "apps/bench/project.json", json.dumps({
            "name": "bench", "root": "apps/bench", "sourceRoot": "apps/bench/src",
            "projectType": "library", "targets": {"hello": {
                "executor": "nx:run-commands",
                "options": {"command": "printf hi", "cwd": "apps/bench"}}}}))
        return root, [str(node_modules / ".bin/nx"), "run", "bench:hello"], {"NX_DAEMON": "true"}
    if tool == "bazel":
        write(root / "MODULE.bazel", 'module(name = "benchtool")\n')
        write(root / "hello.bzl",
              'def _hello_impl(ctx):\n'
              '    out = ctx.actions.declare_file(ctx.label.name + ".sh")\n'
              '    ctx.actions.write(out, "#!/bin/sh\\nprintf hi\\n", is_executable = True)\n'
              '    return [DefaultInfo(executable = out, files = depset([out]))]\n'
              'hello_rule = rule(implementation = _hello_impl, executable = True)\n')
        write(root / "BUILD.bazel",
              'load(":hello.bzl", "hello_rule")\nhello_rule(name = "hello")\n')
        return root, ["bazel", "run", "//:hello"], {}
    raise ValueError(tool)


def bench_dispatch(workdir, nift, node_modules, blocks):
    results = {}
    sh_root = pathlib.Path(workdir) / "dispatch_sh"
    sh_root.mkdir(parents=True, exist_ok=True)
    nift_root, nift_cmd, nift_env = dispatch_fixture(workdir, "nift", nift, node_modules)
    sh_cmd = ["/bin/sh", "-c", "printf hi"]
    results["sh"] = {"a": summarize([
        run_once(sh_cmd, sh_root)[1] for _ in range(max(20, blocks * 2))])}
    for tool in ("make", "ninja", "just", "task", "turbo", "nx", "bazel"):
        if SELECTED_TOOLS and tool not in SELECTED_TOOLS: continue
        root, cmd, env = dispatch_fixture(workdir, tool, nift, node_modules)
        if not (shutil.which(cmd[0]) or pathlib.Path(cmd[0]).exists()):
            results[tool] = {"skipped": "tool unavailable"}
            continue
        # Warm up Bazel/Nx/Turbo setup and check command works.
        proc, _ = run_once(cmd, root, env=env, capture=True)
        if proc.returncode != 0:
            results[tool] = {"error": f"warmup failed rc={proc.returncode}",
                             "stderr": (proc.stderr or "")[-300:]}
            continue
        paired = paired_abba(
            lambda: (lambda r: (r[0], r[1]))(run_once(nift_cmd, nift_root, env=nift_env)),
            lambda: (lambda r: (r[0], r[1]))(run_once(cmd, root, env=env)),
            blocks)
        paired["nift_mean_ms"] = paired["a"]["mean_ms"]
        paired["tool_mean_ms"] = paired["b"]["mean_ms"]
        paired["nift_over_tool_ratio_of_means"] = paired["a_over_b_ratio_of_means"]
        results[tool] = paired
        if tool == "bazel":
            bazel_shutdown(root)
        if tool == "nx":
            try:
                subprocess.run([str(node_modules / ".bin/nx"), "daemon", "--stop"],
                               cwd=root, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, timeout=120)
            except Exception:
                pass
    return results


# ---------------------------------------------------------------------------
# Graph scaling fixtures

NIFT_CP = "mkdir -p out && cp src/in_{i} out/t_{i}"
TASK_CP = "mkdir -p out && cp src/in_{i} out/t_{i}"


def scaling_fixture(base, tool, n, nift, node_modules, jobs=4):
    root = pathlib.Path(base) / f"scale_{tool}_{n}"
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    (root / "src").mkdir()
    (root / "out").mkdir()
    for i in range(n):
        write(root / f"src/in_{i}", f"value-{i}\n")
    if tool == "nift":
        tasks = {}
        deps = []
        for i in range(n):
            name = f"t{i}"
            deps.append(name)
            tasks[name] = {
                "command": NIFT_CP.format(i=i),
                "inputs": [f"src/in_{i}"],
                "outputs": [f"out/t_{i}"],
                "cache": False,
            }
        tasks["all"] = {"command": "true", "dependsOn": deps}
        write(root / ".nift/config.json", json.dumps({"config": {"tasks": tasks}}))
        return root, [nift, "run", "all", "--jobs", str(jobs)]
    if tool == "make":
        lines = [".PHONY: all", "all: " + " ".join(f"out/t_{i}" for i in range(n)),
                 "out:"]
        lines.append("\t@mkdir -p out")
        for i in range(n):
            lines.append(f"out/t_{i}: src/in_{i} | out")
            lines.append(f"\t@cp src/in_{i} out/t_{i}")
        write(root / "Makefile", "\n".join(lines) + "\n")
        return root, ["make", "-s", f"-j{jobs}", "all"]
    if tool == "ninja":
        targets = " ".join(f"out/t_{i}" for i in range(n))
        lines = ["rule cp", "  command = cp $in $out", f"build all: phony {targets}"]
        for i in range(n):
            lines.append(f"build out/t_{i}: cp src/in_{i}")
        write(root / "build.ninja", "\n".join(lines) + "\n")
        return root, ["ninja", f"-j{jobs}", "all"]
    if tool == "just":
        lines = ["all: " + " ".join(f"t{i}" for i in range(n))]
        for i in range(n):
            lines.append(f"t{i}:")
            lines.append(f"\t@cp src/in_{i} out/t_{i}")
        write(root / "justfile", "\n".join(lines) + "\n")
        return root, ["just", "--quiet", "all"]
    if tool == "task":
        deps = ", ".join(f"t{i}" for i in range(n))
        lines = ['version: "3"', "tasks:", "  all:", f"    deps: [{deps}]"]
        for i in range(n):
            lines += [f"  t{i}:", f"    sources: [src/in_{i}]",
                      f"    generates: [out/t_{i}]", "    method: checksum",
                      "    silent: true", "    cmds:",
                      f"      - cp src/in_{i} out/t_{i}"]
        write(root / "Taskfile.yml", "\n".join(lines) + "\n")
        return root, ["task", "-C", str(jobs), "all"]
    if tool in ("turbo", "nx"):
        link_node_modules(root, node_modules)
        write(root / "package.json", json.dumps({
            "name": "bench-ws", "private": True, "workspaces": ["packages/*"],
            "packageManager": turbo_package_manager() if tool == "turbo" else "npm@9.2.0"}))
        packages = root / "packages"
        for i in range(n):
            pkg = packages / f"p{i}"
            write(pkg / "src/in", f"value-{i}\n")
            if tool == "turbo":
                write(pkg / "package.json", json.dumps({
                    "name": f"p{i}", "version": "1.0.0",
                    "scripts": {"build": "mkdir -p out && cp src/in out/out"}}))
            else:
                write(pkg / "project.json", json.dumps({
                    "name": f"p{i}", "root": f"packages/p{i}",
                    "sourceRoot": f"packages/p{i}/src", "projectType": "library",
                    "targets": {"build": {
                        "executor": "nx:run-commands",
                        "options": {"command": "mkdir -p out && cp src/in out/out",
                                    "cwd": f"packages/p{i}"},
                        "cache": True,
                        "inputs": [f"{{projectRoot}}/src/**"],
                        "outputs": [f"{{projectRoot}}/out"]}}}))
        if tool == "turbo":
            write(root / "turbo.json", json.dumps({
                "tasks": {"build": {"cache": True, "inputs": ["src/**"],
                                    "outputs": ["out/**"]}}}))
            return root, [str(node_modules / ".bin/turbo"), "run", "build",
                          "--no-daemon", "--ui=stream", "--output-logs=errors-only",
                          f"--concurrency={jobs}"]
        write(root / "nx.json", json.dumps({
            "cacheDirectory": ".nx/cache",
            "targetDefaults": {"build": {"cache": True}}}))
        return root, [str(node_modules / ".bin/nx"), "run-many", "-t", "build",
                      "--all", f"--parallel={jobs}"]
    if tool == "bazel":
        write(root / "MODULE.bazel", 'module(name = "benchscale")\n')
        lines = ['filegroup(name = "all", srcs = ['
                 + ", ".join(f'":t{i}"' for i in range(n)) + "])"]
        for i in range(n):
            lines += [f'genrule(', f'    name = "t{i}",',
                      f'    srcs = ["src/in_{i}"],', f'    outs = ["out_{i}"],',
                      f'    cmd = "cp $< $@",', ')']
        write(root / "BUILD.bazel", "\n".join(lines) + "\n")
        return root, ["bazel", "build", "//:all", f"--jobs={jobs}"]
    raise ValueError(tool)


def reset_scaling(tool, root):
    if (root / "out").exists():
        shutil.rmtree(root / "out", ignore_errors=True)
    if tool == "bazel":
        subprocess.run(["bazel", "clean"], cwd=root,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return
    (root / "out").mkdir(exist_ok=True)
    for rel in (".nift/task-cache", ".nift/tasks", ".turbo", ".nx/cache",
                ".task"):
        p = root / rel
        if p.is_dir():
            shutil.rmtree(p, ignore_errors=True)
        elif p.exists():
            p.unlink()
    if tool in ("turbo", "nx"):
        for out in (root / "packages").glob("*/out"):
            shutil.rmtree(out, ignore_errors=True)


def bench_scaling(workdir, nift, node_modules, scales, jobs=4):
    results = {}
    available = {t: bool(shutil.which(t) or (node_modules / ".bin" / t).exists())
                 for t in ("make", "ninja", "just", "task", "turbo", "nx", "bazel")}
    available["nift"] = True
    limits = {
        "nift": set(scales), "make": set(scales), "ninja": set(scales),
        "just": {100, 1000}, "task": set(scales),
        "turbo": {100, 1000}, "nx": {100, 1000}, "bazel": {100},
    }
    for tool in ("nift", "make", "ninja", "just", "task", "turbo", "nx", "bazel"):
        if SELECTED_TOOLS and tool not in SELECTED_TOOLS: continue
        results[tool] = {}
        if not available.get(tool):
            results[tool]["skipped"] = "tool unavailable"
            continue
        for n in scales:
            if n not in limits.get(tool, set()):
                results[tool][str(n)] = {"not_applicable": "model/scale not benchmarked"}
                continue
            root, cmd = scaling_fixture(workdir, tool, n, nift, node_modules, jobs)
            entry = {"workdir": str(root), "job_limit": jobs}
            if tool == "bazel":
                # Warm Bazel server/analysis outside measured cold build, then clean.
                run_once(cmd, root, timeout=600)
                reset_scaling(tool, root)
            run_env = {"NX_DAEMON": "false"} if tool == "nx" else None
            cold = run_rss(cmd, root, env=run_env, timeout=1200)
            entry["cold"] = cold
            if cold["rc"] != 0:
                results[tool][str(n)] = entry
                continue
            # Unchanged repeated invocations (median of 3)
            unchanged = []
            unchanged_repeats = 3 if n <= 1000 else 1
            for _ in range(unchanged_repeats):
                proc, dt = run_once(cmd, root, env=run_env, timeout=1200)
                unchanged.append((proc.returncode, dt))
            entry["unchanged"] = {
                "rcs": [r for r, _ in unchanged],
                "summary": summarize([dt for _, dt in unchanged]),
            }
            # Single changed input if at least one task
            if n:
                if tool in ("turbo", "nx"):
                    src = root / "packages/p0/src/in"
                    out = root / "packages/p0/out/out"
                else:
                    src = root / "src/in_0"
                    out = root / "out/t_0"
                src.write_text("changed-value\n")
                proc, dt = run_once(cmd, root, env=run_env, timeout=1200)
                if tool == "bazel":
                    out = root / "bazel-bin/out_0"
                entry["single_change"] = {
                    "rc": proc.returncode, "seconds": round(dt, 4),
                    "output_updated": out.exists() and out.read_text() == "changed-value\n",
                }
            results[tool][str(n)] = entry
            if tool == "bazel":
                bazel_shutdown(root)
            # remove large fixture to save disk except evidence paths
            shutil.rmtree(root, ignore_errors=True)
    return results


# ---------------------------------------------------------------------------
# Cache / workflow scenarios

class Driver:
    def __init__(self, tool, root, nift, node_modules, cache_dir=None):
        self.tool = tool
        self.root = pathlib.Path(root)
        self.nift = nift
        self.cache_dir = pathlib.Path(cache_dir) if cache_dir else None
        self.node_modules = node_modules
        self.install()

    def write_input(self, content):
        raise NotImplementedError

    def read_output(self):
        raise NotImplementedError

    def runs(self):
        raise NotImplementedError

    def check_runs(self):
        return None

    def run_build(self, extra_env=None, capture=False, timeout=300):
        raise NotImplementedError

    def run_check(self, extra_env=None, capture=False, timeout=300):
        raise NotImplementedError

    def reset(self):
        raise NotImplementedError


def make_driver(tool, root, nift, node_modules, cache_dir=None):
    classes = {
        "nift": NiftDriver, "make": MakeDriver, "ninja": NinjaDriver,
        "just": JustDriver, "task": TaskDriver, "turbo": TurboDriver,
        "nx": NxDriver, "bazel": BazelDriver,
    }
    if tool not in classes:
        raise ValueError(tool)
    return classes[tool](tool, root, nift, node_modules, cache_dir)


class NiftDriver(Driver):
    def install(self):
        cfg = {"config": {"tasks": {
            "build": {"command": "printf x >> runs && mkdir -p out && cp src/in out/out",
                      "inputs": ["src/in"], "outputs": ["out/out"], "cache": True},
            "check": {"command": "printf c >> checkruns", "inputs": ["src/in"], "cache": True},
        }}}
        if self.cache_dir:
            cfg["config"]["task-cache-dir"] = str(self.cache_dir)
            cfg["config"]["task-cache-namespace"] = "bench"
        write(self.root / ".nift/config.json", json.dumps(cfg))
        write(self.root / "src/in", "A")

    def write_input(self, content): write(self.root / "src/in", content)
    def read_output(self): return (self.root / "out/out").read_text() if (self.root / "out/out").exists() else None
    def runs(self): return (self.root / "runs").read_text().count("x") if (self.root / "runs").exists() else 0
    def check_runs(self): return (self.root / "checkruns").read_text().count("c") if (self.root / "checkruns").exists() else 0
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once([self.nift, "run", "build", "--json"], self.root, extra_env, timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return run_once([self.nift, "run", "check", "--json"], self.root, extra_env, timeout, capture)
    def reset(self, keep_cache=False):
        for rel in ("out", "runs", "checkruns"):
            p = self.root / rel
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            elif p.exists(): p.unlink()
        if not keep_cache:
            for rel in (".nift/task-cache", ".nift/tasks"):
                p = self.root / rel
                if p.is_dir(): shutil.rmtree(p, ignore_errors=True)


class MakeDriver(Driver):
    def install(self):
        write(self.root / "Makefile",
              ".PHONY: build check\n"
              "build: out/out\n"
              "out/out: src/in\n\t@printf x >> runs\n\t@mkdir -p out && cp src/in out/out\n"
              "check: src/in\n\t@printf c >> checkruns\n")
        write(self.root / "src/in", "A")
    def write_input(self, content): write(self.root / "src/in", content)
    def read_output(self): return (self.root / "out/out").read_text() if (self.root / "out/out").exists() else None
    def runs(self): return (self.root / "runs").read_text().count("x") if (self.root / "runs").exists() else 0
    def check_runs(self): return (self.root / "checkruns").read_text().count("c") if (self.root / "checkruns").exists() else 0
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once(["make", "-s", "build"], self.root, extra_env, timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return run_once(["make", "-s", "check"], self.root, extra_env, timeout, capture)
    def reset(self, keep_cache=False):
        for rel in ("out", "runs", "checkruns"):
            p = self.root / rel
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            elif p.exists(): p.unlink()


class NinjaDriver(Driver):
    def install(self):
        write(self.root / "build.ninja",
              "rule build\n  command = printf x >> runs && mkdir -p out && cp src/in out/out\n"
              "rule check\n  command = printf c >> checkruns\n"
              "build out/out: build src/in\n"
              "build build: phony out/out\n"
              "build check: check src/in\n")
        write(self.root / "src/in", "A")
    def write_input(self, content): write(self.root / "src/in", content)
    def read_output(self): return (self.root / "out/out").read_text() if (self.root / "out/out").exists() else None
    def runs(self): return (self.root / "runs").read_text().count("x") if (self.root / "runs").exists() else 0
    def check_runs(self): return (self.root / "checkruns").read_text().count("c") if (self.root / "checkruns").exists() else 0
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once(["ninja", "build"], self.root, extra_env, timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return run_once(["ninja", "check"], self.root, extra_env, timeout, capture)
    def reset(self, keep_cache=False):
        for rel in ("out", "runs", "checkruns", ".ninja_log"):
            p = self.root / rel
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            elif p.exists(): p.unlink()


class JustDriver(Driver):
    def install(self):
        write(self.root / "justfile",
              "build:\n\t@printf x >> runs\n\t@mkdir -p out && cp src/in out/out\n"
              "check:\n\t@printf c >> checkruns\n")
        write(self.root / "src/in", "A")
    def write_input(self, content): write(self.root / "src/in", content)
    def read_output(self): return (self.root / "out/out").read_text() if (self.root / "out/out").exists() else None
    def runs(self): return (self.root / "runs").read_text().count("x") if (self.root / "runs").exists() else 0
    def check_runs(self): return (self.root / "checkruns").read_text().count("c") if (self.root / "checkruns").exists() else 0
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once(["just", "--quiet", "build"], self.root, extra_env, timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return run_once(["just", "--quiet", "check"], self.root, extra_env, timeout, capture)
    def reset(self, keep_cache=False):
        for rel in ("out", "runs", "checkruns"):
            p = self.root / rel
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            elif p.exists(): p.unlink()


class TaskDriver(Driver):
    def install(self):
        write(self.root / "Taskfile.yml",
              'version: "3"\ntasks:\n'
              '  build:\n    sources: [src/in]\n    generates: [out/out]\n'
              '    method: checksum\n    silent: true\n    cmds:\n'
              '      - printf x >> runs && mkdir -p out && cp src/in out/out\n'
              '  check:\n    sources: [src/in]\n    silent: true\n    cmds:\n'
              '      - printf c >> checkruns\n')
        write(self.root / "src/in", "A")
    def write_input(self, content): write(self.root / "src/in", content)
    def read_output(self): return (self.root / "out/out").read_text() if (self.root / "out/out").exists() else None
    def runs(self): return (self.root / "runs").read_text().count("x") if (self.root / "runs").exists() else 0
    def check_runs(self): return (self.root / "checkruns").read_text().count("c") if (self.root / "checkruns").exists() else 0
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once(["task", "build"], self.root, extra_env, timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return run_once(["task", "check"], self.root, extra_env, timeout, capture)
    def reset(self, keep_cache=False):
        for rel in ("out", "runs", "checkruns", ".task"):
            p = self.root / rel
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            elif p.exists(): p.unlink()


class TurboDriver(Driver):
    def install(self):
        link_node_modules(self.root, self.node_modules)
        write(self.root / "package.json", json.dumps({
            "name": "bench", "private": True, "packageManager": turbo_package_manager(),
            "scripts": {
                "build": "printf x >> runs && mkdir -p out && cp src/in out/out",
                "check": "printf c >> checkruns"}}))
        write(self.root / "turbo.json", json.dumps({
            "tasks": {
                "build": {"cache": True, "inputs": ["src/**"], "outputs": ["out/**"]},
                "check": {"cache": True, "inputs": ["src/**"], "outputs": []}}}))
        write(self.root / "src/in", "A")
    @property
    def exe(self): return str(self.node_modules / ".bin/turbo")
    def _cache_args(self):
        if self.cache_dir: return ["--cache-dir", str(self.cache_dir)]
        return []
    def write_input(self, content): write(self.root / "src/in", content)
    def read_output(self): return (self.root / "out/out").read_text() if (self.root / "out/out").exists() else None
    def runs(self): return (self.root / "runs").read_text().count("x") if (self.root / "runs").exists() else 0
    def check_runs(self): return (self.root / "checkruns").read_text().count("c") if (self.root / "checkruns").exists() else 0
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once([self.exe, "run", "build", "--no-daemon", "--ui=stream",
                         "--output-logs=errors-only", "--single-package",
                         *self._cache_args()], self.root, extra_env, timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return run_once([self.exe, "run", "check", "--no-daemon", "--ui=stream",
                         "--output-logs=errors-only", "--single-package",
                         *self._cache_args()], self.root, extra_env, timeout, capture)
    def reset(self, keep_cache=False):
        for rel in ("out", "runs", "checkruns"):
            p = self.root / rel
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            elif p.exists(): p.unlink()
        if not keep_cache:
            for p in [self.root / ".turbo"] + ([self.cache_dir] if self.cache_dir else []):
                if p and p.is_dir(): shutil.rmtree(p, ignore_errors=True)


class NxDriver(Driver):
    def install(self):
        link_node_modules(self.root, self.node_modules)
        write(self.root / "package.json", json.dumps({
            "name": "bench-ws", "private": True, "workspaces": ["apps/*"]}))
        nx_cfg = {"targetDefaults": {"build": {"cache": True}, "check": {"cache": True}}}
        if self.cache_dir:
            nx_cfg["cacheDirectory"] = str(self.cache_dir)
        write(self.root / "nx.json", json.dumps(nx_cfg))
        write(self.root / "apps/bench/package.json", json.dumps({"name": "bench", "version": "1.0.0"}))
        write(self.root / "apps/bench/project.json", json.dumps({
            "name": "bench", "root": "apps/bench", "sourceRoot": "apps/bench/src",
            "projectType": "library", "targets": {
                "build": {"executor": "nx:run-commands",
                          "options": {"command": "printf x >> runs && mkdir -p out && cp src/in out/out",
                                      "cwd": "apps/bench"},
                          "cache": True, "inputs": ["{projectRoot}/src/**"],
                          "outputs": ["{projectRoot}/out"]},
                "check": {"executor": "nx:run-commands",
                          "options": {"command": "printf c >> checkruns",
                                      "cwd": "apps/bench"},
                          "cache": True, "inputs": ["{projectRoot}/src/**"],
                          "outputs": []}}}))
        write(self.root / "apps/bench/src/in", "A")
    @property
    def exe(self): return str(self.node_modules / ".bin/nx")
    def write_input(self, content): write(self.root / "apps/bench/src/in", content)
    def read_output(self): return (self.root / "apps/bench/out/out").read_text() if (self.root / "apps/bench/out/out").exists() else None
    def runs(self): return (self.root / "apps/bench/runs").read_text().count("x") if (self.root / "apps/bench/runs").exists() else 0
    def check_runs(self): return (self.root / "apps/bench/checkruns").read_text().count("c") if (self.root / "apps/bench/checkruns").exists() else 0
    def _env(self, extra_env):
        merged = {"NX_DAEMON": "false"}
        if extra_env:
            merged.update(extra_env)
        return merged
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once([self.exe, "run", "bench:build"], self.root, self._env(extra_env), timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return run_once([self.exe, "run", "bench:check"], self.root, self._env(extra_env), timeout, capture)
    def reset(self, keep_cache=False):
        for rel in ("apps/bench/out", "apps/bench/runs", "apps/bench/checkruns"):
            p = self.root / rel
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            elif p.exists(): p.unlink()
        if not keep_cache:
            for p in [self.root / ".nx/cache", self.root / ".nx/workspace-data"] + ([self.cache_dir] if self.cache_dir else []):
                if p and p.is_dir(): shutil.rmtree(p, ignore_errors=True)


class BazelDriver(Driver):
    def install(self):
        write(self.root / "MODULE.bazel", 'module(name = "benchworkflow")\n')
        write(self.root / "BUILD.bazel",
              'genrule(\n    name = "build",\n    srcs = ["src/in"],\n    outs = ["out"],\n'
              '    cmd = "cp $< $@",\n)\n')
        write(self.root / "src/in", "A")
    def write_input(self, content): write(self.root / "src/in", content)
    def read_output(self):
        p = self.root / "bazel-bin/out"
        return p.read_text() if p.exists() else None
    def runs(self): return None
    def check_runs(self): return None
    def run_build(self, extra_env=None, capture=False, timeout=300):
        return run_once(["bazel", "build", "//:build"], self.root, extra_env, timeout, capture)
    def run_check(self, extra_env=None, capture=False, timeout=300):
        return None, 0.0
    def reset(self, keep_cache=False):
        # Keep Bazel cache/action cache; remove only output tree for restore tests.
        for p in (self.root / "bazel-bin").glob("out*"):
            p.unlink(missing_ok=True)
        if not keep_cache:
            subprocess.run(["bazel", "clean"], cwd=self.root,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def scenario_basic(driver):
    out = {}
    driver.reset()
    p, dt = driver.run_build()
    out["cold"] = {"rc": p.returncode, "seconds": round(dt, 4),
                   "runs": driver.runs(), "output": driver.read_output()}
    p, dt = driver.run_build()
    out["unchanged"] = {"rc": p.returncode, "seconds": round(dt, 4),
                        "runs": driver.runs(), "output": driver.read_output()}
    driver.write_input("B")
    p, dt = driver.run_build()
    out["single_change"] = {"rc": p.returncode, "seconds": round(dt, 4),
                            "runs": driver.runs(), "output": driver.read_output()}
    driver.write_input("A")
    # Remove output to force either restore (cache) or regeneration.
    outp = driver.root / ("apps/bench/out" if driver.tool == "nx" else
                          "bazel-bin/out" if driver.tool == "bazel" else "out")
    if outp.exists():
        if outp.is_dir(): shutil.rmtree(outp, ignore_errors=True)
        else: outp.unlink()
    p, dt = driver.run_build()
    out["revert_a_deleted_output"] = {"rc": p.returncode, "seconds": round(dt, 4),
                                      "runs": driver.runs(), "output": driver.read_output()}
    return out


def scenario_outputless(driver):
    if driver.tool == "bazel":
        return {"not_applicable": "Bazel genrule model has required outputs"}
    driver.reset()
    p, dt = driver.run_check()
    first = {"rc": p.returncode, "seconds": round(dt, 4), "runs": driver.check_runs()}
    p, dt = driver.run_check()
    second = {"rc": p.returncode, "seconds": round(dt, 4), "runs": driver.check_runs()}
    return {"cold": first, "repeat": second}


def scenario_large(driver, size=8 * 1024 * 1024):
    # Build a separate 8 MiB input/output task in the same project.
    driver.reset()
    if driver.tool == "nift":
        cfg = json.loads((driver.root / ".nift/config.json").read_text())
        cfg["config"]["tasks"]["big"] = {
            "command": "printf x >> bigruns && mkdir -p out && cp src/big out/big",
            "inputs": ["src/big"], "outputs": ["out/big"], "cache": True}
        write(driver.root / ".nift/config.json", json.dumps(cfg))
        run_big = lambda: run_once([driver.nift, "run", "big", "--json"], driver.root, None, 300)
        runs = lambda: (driver.root / "bigruns").read_text().count("x") if (driver.root / "bigruns").exists() else 0
        outpath = driver.root / "out/big"
    elif driver.tool == "turbo":
        pkg = json.loads((driver.root / "package.json").read_text())
        pkg["scripts"]["big"] = "printf x >> bigruns && mkdir -p out && cp src/big out/big"
        write(driver.root / "package.json", json.dumps(pkg))
        tj = json.loads((driver.root / "turbo.json").read_text())
        tj["tasks"]["big"] = {"cache": True, "inputs": ["src/big"], "outputs": ["out/big"]}
        write(driver.root / "turbo.json", json.dumps(tj))
        run_big = lambda: run_once([driver.exe, "run", "big", "--no-daemon", "--ui=stream",
                                    "--output-logs=errors-only", "--single-package",
                                    *driver._cache_args()], driver.root, None, 300)
        runs = lambda: (driver.root / "bigruns").read_text().count("x") if (driver.root / "bigruns").exists() else 0
        outpath = driver.root / "out/big"
    elif driver.tool == "nx":
        pj = json.loads((driver.root / "apps/bench/project.json").read_text())
        pj["targets"]["big"] = {
            "executor": "nx:run-commands",
            "options": {"command": "printf x >> bigruns && mkdir -p out && cp src/big out/big",
                        "cwd": "apps/bench"},
            "cache": True, "inputs": ["{projectRoot}/src/big"],
            "outputs": ["{projectRoot}/out/big"]}
        write(driver.root / "apps/bench/project.json", json.dumps(pj))
        run_big = lambda: run_once([driver.exe, "run", "bench:big"], driver.root, {"NX_DAEMON": "false"}, 300)
        runs = lambda: (driver.root / "apps/bench/bigruns").read_text().count("x") if (driver.root / "apps/bench/bigruns").exists() else 0
        outpath = driver.root / "apps/bench/out/big"
    elif driver.tool == "bazel":
        write(driver.root / "BUILD.bazel",
              'genrule(\n    name = "build",\n    srcs = ["src/in"],\n    outs = ["out"],\n'
              '    cmd = "cp $< $@",\n)\n'
              'genrule(\n    name = "big",\n    srcs = ["src/big"],\n    outs = ["big"],\n'
              '    cmd = "cp $< $@",\n)\n')
        run_big = lambda: run_once(["bazel", "build", "//:big"], driver.root, None, 300)
        runs = lambda: None
        outpath = driver.root / "bazel-bin/big"
    else:
        return {"not_applicable": "no content-addressed artifact restore cache"}
    src = driver.root / ("apps/bench/src/big" if driver.tool == "nx" else "src/big")
    src.write_bytes(b"A" * size)
    res = {}
    p, dt = run_big()
    res["cold_a"] = {"rc": p.returncode, "seconds": round(dt, 4), "runs": runs()}
    src.write_bytes(b"B" * size)
    p, dt = run_big()
    res["change_b"] = {"rc": p.returncode, "seconds": round(dt, 4), "runs": runs()}
    src.write_bytes(b"A" * size)
    if outpath.exists(): outpath.unlink()
    p, dt = run_big()
    res["restore_a"] = {"rc": p.returncode, "seconds": round(dt, 4),
                        "runs": runs(), "bytes": outpath.stat().st_size if outpath.exists() else 0}
    return res


def scenario_concurrent(workdir, tool, nift, node_modules, cache_dir=None):
    root = pathlib.Path(workdir) / f"conc_{tool}"
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    if tool == "nift":
        write(root / ".nift/config.json", json.dumps({"config": {"tasks": {
            "slow": {"command": "printf x >> runs && sleep 0.4 && mkdir -p out && printf done > out/result",
                     "inputs": ["src/in"], "outputs": ["out/result"], "cache": True}}}}))
        cmd = [nift, "run", "slow", "--json"]
        env = {"NIFT_TASK_CACHE_DIR": str(cache_dir)} if cache_dir else {}
    elif tool == "turbo":
        link_node_modules(root, node_modules)
        write(root / "package.json", json.dumps({"name": "bench", "private": True,
              "packageManager": turbo_package_manager(),
              "scripts": {"slow": "printf x >> runs && sleep 0.4 && mkdir -p out && printf done > out/result"}}))
        write(root / "turbo.json", json.dumps({"tasks": {"slow": {
            "cache": True, "inputs": ["src/**"], "outputs": ["out/**"]}}}))
        cmd = [str(node_modules / ".bin/turbo"), "run", "slow", "--no-daemon", "--ui=stream",
               "--output-logs=errors-only", "--single-package"]
        if cache_dir: cmd += ["--cache-dir", str(cache_dir)]
        env = {}
    elif tool == "nx":
        link_node_modules(root, node_modules)
        write(root / "package.json", json.dumps({"name": "bench-ws", "private": True, "workspaces": ["apps/*"]}))
        nxcfg = {"targetDefaults": {"slow": {"cache": True}}}
        if cache_dir: nxcfg["cacheDirectory"] = str(cache_dir)
        write(root / "nx.json", json.dumps(nxcfg))
        write(root / "apps/bench/package.json", json.dumps({"name": "bench", "version": "1.0.0"}))
        write(root / "apps/bench/project.json", json.dumps({
            "name": "bench", "root": "apps/bench", "sourceRoot": "apps/bench/src",
            "projectType": "library", "targets": {"slow": {
                "executor": "nx:run-commands",
                "options": {"command": "printf x >> runs && sleep 0.4 && mkdir -p out && printf done > out/result",
                            "cwd": "apps/bench"},
                "cache": True, "inputs": ["{projectRoot}/src/**"],
                "outputs": ["{projectRoot}/out"]}}}))
        cmd = [str(node_modules / ".bin/nx"), "run", "bench:slow"]
        env = {"NX_DAEMON": "false"}
    elif tool == "make":
        write(root / "Makefile", "build: out/result\nout/result: src/in\n\t@printf x >> runs\n\t@sleep 0.4\n\t@mkdir -p out && printf done > out/result\n")
        cmd = ["make", "-s", "build"]; env = {}
    elif tool == "ninja":
        write(root / "build.ninja", "rule slow\n  command = printf x >> runs && sleep 0.4 && mkdir -p out && printf done > out/result\nbuild out/result: slow src/in\nbuild build: phony out/result\n")
        cmd = ["ninja", "build"]; env = {}
    elif tool == "just":
        write(root / "justfile", "build:\n\t@printf x >> runs\n\t@sleep 0.4\n\t@mkdir -p out && printf done > out/result\n")
        cmd = ["just", "--quiet", "build"]; env = {}
    elif tool == "task":
        write(root / "Taskfile.yml", 'version: "3"\ntasks:\n  build:\n    sources: [src/in]\n    generates: [out/result]\n    silent: true\n    cmds:\n      - printf x >> runs && sleep 0.4 && mkdir -p out && printf done > out/result\n')
        cmd = ["task", "build"]; env = {}
    else:
        return {"not_applicable": f"no concurrent-invocation fixture for {tool}"}
    write(root / ("apps/bench/src/in" if tool == "nx" else "src/in"), "A")
    runs_path = root / ("apps/bench/runs" if tool == "nx" else "runs")
    out_path = root / ("apps/bench/out/result" if tool == "nx" else "out/result")
    def one(_):
        return run_once(cmd, root, env=env, timeout=120)
    t0 = time.perf_counter()
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
        results = list(ex.map(one, range(4)))
    wall = time.perf_counter() - t0
    return {
        "wall_seconds": round(wall, 4),
        "rcs": [p.returncode for p, _ in results],
        "executions": runs_path.read_text().count("x") if runs_path.exists() else 0,
        "output_ok": out_path.exists() and out_path.read_text() == "done",
    }


def scenario_failure_recovery(workdir, tool, nift, node_modules, cache_dir=None):
    root = pathlib.Path(workdir) / f"fail_{tool}"
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    if tool == "nift":
        write(root / ".nift/config.json", json.dumps({"config": {"tasks": {
            "build": {"command": "printf b >> buildruns && mkdir -p out && cp src/in out/lib",
                      "inputs": ["src/in"], "outputs": ["out/lib"], "cache": True},
            "check": {"command": "printf c >> checkruns && test -f fix.flag && test -f out/lib",
                      "dependsOn": ["build"], "cache": True},
            "pipeline": {"command": "true", "dependsOn": ["check"]}}}}))
        cmd = [nift, "run", "pipeline", "--json"]
        runs_paths = (root / "buildruns", root / "checkruns")
        env = {"NIFT_TASK_CACHE_DIR": str(cache_dir)} if cache_dir else {}
    elif tool == "turbo":
        link_node_modules(root, node_modules)
        write(root / "package.json", json.dumps({"name": "bench", "private": True,
            "packageManager": turbo_package_manager(), "scripts": {
            "build": "printf b >> buildruns && mkdir -p out && cp src/in out/lib",
            "check": "printf c >> checkruns && test -f fix.flag && test -f out/lib"}}))
        write(root / "turbo.json", json.dumps({"tasks": {
            "build": {"cache": True, "inputs": ["src/**"], "outputs": ["out/**"]},
            "check": {"cache": True, "inputs": ["src/**", "fix.flag"], "dependsOn": ["build"]}}}))
        cmd = [str(node_modules / ".bin/turbo"), "run", "check", "--no-daemon", "--ui=stream",
               "--output-logs=errors-only", "--single-package"]
        if cache_dir: cmd += ["--cache-dir", str(cache_dir)]
        runs_paths = (root / "buildruns", root / "checkruns")
        env = {}
    elif tool == "nx":
        link_node_modules(root, node_modules)
        write(root / "package.json", json.dumps({"name": "bench-ws", "private": True, "workspaces": ["apps/*"]}))
        nxcfg = {"targetDefaults": {"build": {"cache": True}, "check": {"cache": True}}}
        if cache_dir: nxcfg["cacheDirectory"] = str(cache_dir)
        write(root / "nx.json", json.dumps(nxcfg))
        write(root / "apps/bench/package.json", json.dumps({"name": "bench", "version": "1.0.0"}))
        write(root / "apps/bench/project.json", json.dumps({
            "name": "bench", "root": "apps/bench", "sourceRoot": "apps/bench/src",
            "projectType": "library", "targets": {
                "build": {"executor": "nx:run-commands",
                          "options": {"command": "printf b >> buildruns && mkdir -p out && cp src/in out/lib",
                                      "cwd": "apps/bench"}, "cache": True,
                          "inputs": ["{projectRoot}/src/**"], "outputs": ["{projectRoot}/out"]},
                "check": {"executor": "nx:run-commands",
                          "options": {"command": "printf c >> checkruns && test -f fix.flag && test -f out/lib",
                                      "cwd": "apps/bench"}, "cache": True,
                          "inputs": ["{projectRoot}/src/**", "{projectRoot}/fix.flag"],
                          "outputs": [], "dependsOn": ["build"]}}}))
        cmd = [str(node_modules / ".bin/nx"), "run", "bench:check"]
        runs_paths = (root / "apps/bench/buildruns", root / "apps/bench/checkruns")
        env = {"NX_DAEMON": "false"}
    elif tool == "make":
        write(root / "Makefile", ".PHONY: build check\nbuild: out/lib\nout/lib: src/in\n\t@printf b >> buildruns\n\t@mkdir -p out && cp src/in out/lib\ncheck: out/lib fix.flag\n\t@printf c >> checkruns\n\t@test -f fix.flag\n")
        cmd = ["make", "-s", "check"]; runs_paths = (root / "buildruns", root / "checkruns"); env = {}
    elif tool == "ninja":
        write(root / "build.ninja", "rule build\n  command = printf b >> buildruns && mkdir -p out && cp src/in out/lib\nrule check\n  command = printf c >> checkruns && test -f fix.flag\nbuild out/lib: build src/in\nbuild check: check out/lib fix.flag\n")
        cmd = ["ninja", "check"]; runs_paths = (root / "buildruns", root / "checkruns"); env = {}
    elif tool == "task":
        write(root / "Taskfile.yml", 'version: "3"\ntasks:\n  build:\n    sources: [src/in]\n    generates: [out/lib]\n    silent: true\n    cmds:\n      - printf b >> buildruns && mkdir -p out && cp src/in out/lib\n  check:\n    deps: [build]\n    sources: [src/in, fix.flag]\n    silent: true\n    cmds:\n      - printf c >> checkruns && test -f fix.flag\n')
        cmd = ["task", "check"]; runs_paths = (root / "buildruns", root / "checkruns"); env = {}
    else:
        return {"not_applicable": f"no failure-recovery fixture for {tool}"}
    write(root / ("apps/bench/src/in" if tool == "nx" else "src/in"), "A")
    fix_path = root / ("apps/bench/fix.flag" if tool == "nx" else "fix.flag")
    p1, dt1 = run_once(cmd, root, env=env, timeout=120, capture=True)
    counts1 = [p.read_text().count("b" if p.name == "buildruns" else "c") if p.exists() else 0 for p in runs_paths]
    write(fix_path, "1")
    p2, dt2 = run_once(cmd, root, env=env, timeout=120, capture=True)
    counts2 = [p.read_text().count("b" if p.name == "buildruns" else "c") if p.exists() else 0 for p in runs_paths]
    return {
        "failed_run": {"rc": p1.returncode, "seconds": round(dt1, 4),
                       "build_runs": counts1[0], "check_runs": counts1[1]},
        "fixed_run": {"rc": p2.returncode, "seconds": round(dt2, 4),
                      "build_runs": counts2[0], "check_runs": counts2[1],
                      "prereq_reused": counts2[0] == counts1[0]},
    }


def scenario_branch_worktree(workdir, tool, nift, node_modules):
    if not shutil.which("git"):
        return {"not_applicable": "git unavailable"}
    base = pathlib.Path(workdir) / f"branch_{tool}"
    if base.exists():
        shutil.rmtree(base)
    repo = base / "repo"
    shared = base / "shared-cache"
    repo.mkdir(parents=True)
    env = os.environ.copy()
    env.update({"GIT_AUTHOR_NAME": "bench", "GIT_AUTHOR_EMAIL": "bench@example.invalid",
                "GIT_COMMITTER_NAME": "bench", "GIT_COMMITTER_EMAIL": "bench@example.invalid"})
    if tool == "nift":
        write(repo / ".nift/config.json", json.dumps({"config": {"tasks": {
            "build": {"command": "printf x >> runs && mkdir -p out && cp src/in out/out",
                      "inputs": ["src/in"], "outputs": ["out/out"], "cache": True}}}}))
        task_dir = repo
        outname = "out/out"
        def cmd_for(cwd):
            return [nift, "run", "build", "--json"]
        run_env = {"NIFT_TASK_CACHE_DIR": str(shared)}
    elif tool == "turbo":
        link_node_modules(repo, node_modules)
        write(repo / "package.json", json.dumps({"name": "bench", "private": True,
              "packageManager": turbo_package_manager(),
              "scripts": {"build": "printf x >> runs && mkdir -p out && cp src/in out/out"}}))
        write(repo / "turbo.json", json.dumps({"tasks": {"build": {
            "cache": True, "inputs": ["src/**"], "outputs": ["out/**"]}}}))
        task_dir = repo
        outname = "out/out"
        def cmd_for(cwd):
            return [str(node_modules / ".bin/turbo"), "run", "build", "--no-daemon",
                    "--ui=stream", "--output-logs=errors-only", "--single-package",
                    "--cache-dir", str(shared)]
        run_env = {}
    elif tool == "nx":
        link_node_modules(repo, node_modules)
        write(repo / "package.json", json.dumps({"name": "bench-ws", "private": True, "workspaces": ["apps/*"]}))
        write(repo / "nx.json", json.dumps({
            "cacheDirectory": str(shared),
            "targetDefaults": {"build": {"cache": True}}}))
        write(repo / "apps/bench/package.json", json.dumps({"name": "bench", "version": "1.0.0"}))
        write(repo / "apps/bench/project.json", json.dumps({
            "name": "bench", "root": "apps/bench", "sourceRoot": "apps/bench/src",
            "projectType": "library", "targets": {"build": {
                "executor": "nx:run-commands",
                "options": {"command": "printf x >> runs && mkdir -p out && cp src/in out/out",
                            "cwd": "apps/bench"},
                "cache": True, "inputs": ["{projectRoot}/src/**"],
                "outputs": ["{projectRoot}/out"]}}}))
        task_dir = repo
        outname = "apps/bench/out/out"
        def cmd_for(cwd):
            return [str(node_modules / ".bin/nx"), "run", "bench:build"]
        run_env = {"NX_DAEMON": "false"}
    else:
        return {"not_applicable": "no shared content-addressed cache across worktrees"}
    # node_modules symlinks are ignored via .gitignore to keep repo clean.
    write(repo / ".gitignore", "node_modules\nout\nruns\n")
    input_path = repo / ("apps/bench/src/in" if tool == "nx" else "src/in")
    write(input_path, "A")
    subprocess.run(["git", "init", "-q"], cwd=repo, env=env, check=True)
    subprocess.run(["git", "add", "."], cwd=repo, env=env, check=True)
    subprocess.run(["git", "commit", "-qm", "base"], cwd=repo, env=env, check=True)
    p, dt = run_once(cmd_for(repo), repo, env=run_env, timeout=120)
    base_first = {"rc": p.returncode, "seconds": round(dt, 4), "output": (repo / outname).read_text() if (repo / outname).exists() else None}
    subprocess.run(["git", "checkout", "-qb", "feature"], cwd=repo, env=env, check=True)
    write(input_path, "B")
    subprocess.run(["git", "commit", "-qam", "feature"], cwd=repo, env=env, check=True)
    p, dt = run_once(cmd_for(repo), repo, env=run_env, timeout=120)
    feature = {"rc": p.returncode, "seconds": round(dt, 4), "output": (repo / outname).read_text() if (repo / outname).exists() else None}
    subprocess.run(["git", "checkout", "-q", "-"], cwd=repo, env=env, check=True)
    # Deleting out makes restoration observable.
    out_abs = repo / outname
    if out_abs.exists(): out_abs.unlink()
    p, dt = run_once(cmd_for(repo), repo, env=run_env, timeout=120)
    back = {"rc": p.returncode, "seconds": round(dt, 4),
            "output": out_abs.read_text() if out_abs.exists() else None}
    wt = base / "worktree"
    subprocess.run(["git", "worktree", "add", "-q", "--detach", str(wt), "HEAD"],
                   cwd=repo, env=env, check=True)
    if tool in ("turbo", "nx"):
        link_node_modules(wt, node_modules)
    p, dt = run_once(cmd_for(wt), wt, env=run_env, timeout=120)
    wtout = wt / outname
    fresh = {"rc": p.returncode, "seconds": round(dt, 4),
             "output": wtout.read_text() if wtout.exists() else None}
    return {"base_first": base_first, "feature_first": feature,
            "branch_switch_back": back, "fresh_worktree": fresh}


def bench_workflows(workdir, nift, node_modules):
    tools = ["nift", "turbo", "nx", "bazel", "task", "make", "ninja", "just"]
    if SELECTED_TOOLS: tools = [t for t in tools if t in SELECTED_TOOLS]
    results = {}
    for tool in tools:
        if tool not in ("nift",):
            exe = node_modules / ".bin" / tool if tool in ("turbo", "nx") else None
            if exe and not exe.exists():
                results[tool] = {"skipped": "tool unavailable"}
                continue
            if exe is None and not shutil.which(tool):
                results[tool] = {"skipped": "tool unavailable"}
                continue
        root = pathlib.Path(workdir) / f"workflow_{tool}"
        if root.exists():
            shutil.rmtree(root)
        root.mkdir(parents=True)
        cache_dir = pathlib.Path(workdir) / f"workflow_cache_{tool}"
        if cache_dir.exists():
            shutil.rmtree(cache_dir)
        try:
            driver = make_driver(tool, root, nift, node_modules, cache_dir)
            entry = {}
            entry["basic"] = scenario_basic(driver)
            entry["outputless"] = scenario_outputless(driver)
            entry["large_artifact_8mib"] = scenario_large(driver)
            entry["concurrent_4"] = scenario_concurrent(
                workdir, tool, nift, node_modules, cache_dir)
            entry["failure_recovery"] = scenario_failure_recovery(
                workdir, tool, nift, node_modules, cache_dir)
            entry["branch_worktree"] = scenario_branch_worktree(
                workdir, tool, nift, node_modules)
            results[tool] = entry
            if tool == "bazel":
                bazel_shutdown(root)
        except Exception as exc:
            results[tool] = {"error": f"{type(exc).__name__}: {exc}"}
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", required=True)
    parser.add_argument("--workdir", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--dispatch-blocks", type=int, default=60)
    parser.add_argument("--scales", default="100,1000,10000")
    parser.add_argument("--sections", default="dispatch,scaling,workflows")
    parser.add_argument("--tools", default="")
    args = parser.parse_args()
    global SELECTED_TOOLS
    SELECTED_TOOLS = {t.strip() for t in args.tools.split(",") if t.strip()} or None
    nift = os.path.abspath(args.nift)
    workdir = pathlib.Path(args.workdir).resolve()
    workdir.mkdir(parents=True, exist_ok=True)
    node_modules = shared_node_tools(workdir)
    global BUN_VERSION
    if BUN:
        try:
            BUN_VERSION = subprocess.check_output([BUN, "--version"], text=True).strip()
        except Exception:
            BUN_VERSION = "unknown"
    record_versions(nift, workdir, node_modules)
    sections = set(x.strip() for x in args.sections.split(",") if x.strip())
    out = {
        "meta": {
            "nift": nift,
            "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "platform": os.uname().sysname + " " + os.uname().machine,
            "tool_versions": TOOL_VERSIONS,
            "dispatch_blocks": args.dispatch_blocks,
            "methodology": (
                "Paired ABBA blocks for dispatch; cold/unchanged scaling runs use "
                "single cold RSS-measured execution and median of 3 unchanged runs; "
                "workflow scenarios are sequential demonstrations distinct from repeated "
                "statistical benchmarks. Nift/tool ratios use per-block paired ratios."),
        }
    }
    if "dispatch" in sections:
        out["dispatch"] = bench_dispatch(workdir, nift, node_modules, args.dispatch_blocks)
    if "scaling" in sections:
        scales = [int(x) for x in args.scales.split(",") if x.strip()]
        out["scaling"] = bench_scaling(workdir, nift, node_modules, scales)
    if "workflows" in sections:
        out["workflows"] = bench_workflows(workdir, nift, node_modules)
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print(json.dumps(out["meta"], indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
