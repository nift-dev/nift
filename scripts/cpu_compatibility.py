#!/usr/bin/env python3
"""Certify baseline Linux x86-64 compatibility on the actual Nift executable.

Runs the candidate executable under QEMU user-mode CPU models, checks ELF ISA
metadata, exercises website, task-cache and Runtime 2.0 functionality, and runs
a deliberately x86-64-v3 negative control to prove the gate can reject an
incompatible executable.
"""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, re, shutil, subprocess, sys, tempfile, time

DEFAULT_CPUS = ["qemu64", "Nehalem", "Westmere", "SandyBridge", "IvyBridge", "Haswell", "EPYC"]

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""): h.update(chunk)
    return h.hexdigest()

def elf_isa(path):
    try:
        p = subprocess.run(["readelf", "-n", str(path)], capture_output=True, text=True, timeout=30)
        vals = []
        for line in p.stdout.splitlines():
            if "x86 ISA needed:" in line:
                vals += [x.strip() for x in line.split(":", 1)[1].split(",") if x.strip()]
        return sorted(set(vals))
    except Exception:
        return []

def run(cmd, cwd, env=None, timeout=60):
    e = os.environ.copy(); e.update(env or {})
    try:
        p = subprocess.run(cmd, cwd=cwd, env=e, text=True, capture_output=True, timeout=timeout)
        return {"rc": p.returncode, "stdout": p.stdout[-4000:], "stderr": p.stderr[-1000:]}
    except subprocess.TimeoutExpired:
        return {"rc": 124, "stdout": "", "stderr": "timeout"}

def qemu_argv(qemu, cpu, binary, *args):
    return [qemu, "-cpu", cpu, str(binary), *args]

def functional_suite(qemu, cpu, binary):
    results = {}
    with tempfile.TemporaryDirectory(prefix=f"nift-cpu-{cpu}-") as td:
        root = pathlib.Path(td)
        # Website project with tracked pages.
        site = root / "site"
        (site / ".nift").mkdir(parents=True)
        (site / "content").mkdir(); (site / "templates").mkdir()
        (site / ".nift/config.json").write_text(json.dumps({"config": {
            "content-dir": "content/", "output-dir": "public/",
            "default-template": "templates/t.html", "incremental-mode": "modified"}}))
        (site / "templates/t.html").write_text("<html><body>$[title] @content</body></html>")
        (site / "content/index.html").write_text("<h1>Home</h1>\n")
        (site / "content/page.html").write_text("<h1>Page</h1>\n")
        (site / ".nift/tracked.json").write_text(json.dumps({"tracked": [
            {"name": "index", "title": "Home", "template": "templates/t.html"},
            {"name": "page", "title": "Page", "template": "templates/t.html"}]}))
        tests = [
            ("version", ["--version"], root),
            ("help", ["--help"], root),
            ("website_full", ["build", "--all"], site),
            ("website_noop", ["build"], site),
            ("task_run", ["run", "build", "--json"], None),
            ("task_cache_restore", ["run", "build", "--json"], None),
            ("runtime2_eval", ["eval", "40+2"], site),
        ]
        for name, args, cwd in tests:
            if name == "website_full":
                res = run(qemu_argv(qemu, cpu, binary, "build", "--all"), site)
                ok = res["rc"] == 0 and (site / "public/index.html").is_file()
            elif name == "website_noop":
                res = run(qemu_argv(qemu, cpu, binary, "build"), site)
                ok = res["rc"] == 0 and "up to date" in res["stdout"]
            elif name == "task_run":
                taskdir = root / "tasks"; (taskdir / ".nift").mkdir(parents=True)
                (taskdir / "src").mkdir(); (taskdir / "src/in.txt").write_text("cpu\n")
                (taskdir / ".nift/config.json").write_text(json.dumps({"config": {"tasks": {"build": {
                    "command": "mkdir -p out && cp src/in.txt out/result.txt",
                    "inputs": ["src/**"], "outputs": ["out/result.txt"], "cache": True}}}}))
                res = run(qemu_argv(qemu, cpu, binary, "run", "build", "--json"), taskdir)
                ok = res["rc"] == 0 and json.loads(res["stdout"]).get("status") == "executed"
            elif name == "task_cache_restore":
                taskdir = root / "tasks"
                shutil.rmtree(taskdir / "out", ignore_errors=True)
                res = run(qemu_argv(qemu, cpu, binary, "run", "build", "--json"), taskdir)
                data = json.loads(res["stdout"]) if res["stdout"].strip().startswith("{") else {}
                ok = res["rc"] == 0 and data.get("status") == "cache-hit" and (taskdir / "out/result.txt").read_text() == "cpu\n"
            elif name == "runtime2_eval":
                res = run(qemu_argv(qemu, cpu, binary, "eval", "40+2"), site)
                ok = res["rc"] == 0 and res["stdout"].strip() == "42"
            elif name == "version":
                res = run(qemu_argv(qemu, cpu, binary, "--version"), root)
                ok = res["rc"] == 0 and res["stdout"].startswith("Nift v4.26")
            elif name == "help":
                res = run(qemu_argv(qemu, cpu, binary, "--help"), root)
                ok = res["rc"] == 0 and ("Usage" in res["stdout"] + res["stderr"] or "Nift commands" in res["stdout"])
            # targeted page rebuild after edit
            if name == "website_full":
                (site / "content/page.html").write_text("<h1>Changed</h1>\n")
                t = run(qemu_argv(qemu, cpu, binary, "build", "page"), site)
                results["website_targeted"] = {"rc": t["rc"], "ok": t["rc"] == 0 and "Changed" in (site / "public/page.html").read_text(),
                                               "stderr": t["stderr"]}
            res["ok"] = bool(ok)
            results[name] = res
    return results

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", required=True)
    ap.add_argument("--qemu", default=os.environ.get("QEMU_X86_64", "qemu-x86_64"))
    ap.add_argument("--cpus", default=",".join(DEFAULT_CPUS))
    ap.add_argument("--out", default="")
    ap.add_argument("--negative-binary", default="")
    ap.add_argument("--build-negative-probe", action="store_true")
    ap.add_argument("--require-metadata-only-rejection", action="store_true")
    args = ap.parse_args()
    binary = pathlib.Path(args.binary).resolve()
    if not binary.is_file(): raise SystemExit(f"binary not found: {binary}")
    qemu = args.qemu
    if not (pathlib.Path(qemu).is_file() or shutil.which(qemu)):
        raise SystemExit(f"qemu-x86_64 not found: {qemu}")
    qemu = str(pathlib.Path(qemu).resolve()) if pathlib.Path(qemu).is_file() else shutil.which(qemu)
    cpus = [c.strip() for c in args.cpus.split(",") if c.strip()]
    isa = elf_isa(binary)
    metadata_ok = bool(isa) and all(v in ("x86-64-baseline", "x86-64") for v in isa)
    out = {"schema": "nift-cpu-compatibility-v1",
           "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
           "binary": {"path": str(binary), "sha256": sha256_file(binary), "bytes": binary.stat().st_size,
                      "x86_isa_needed": isa, "metadata_baseline_ok": metadata_ok},
           "qemu": {"path": qemu, "version": run([qemu, "--version"], "/")["stdout"].splitlines()[0] if run([qemu, "--version"], "/")["stdout"] else ""},
           "cpus": {}}
    negatives = []
    if args.build_negative_probe:
        probe_dir = pathlib.Path(tempfile.mkdtemp(prefix="nift-cpu-neg-"))
        src = probe_dir / "probe.c"; exe = probe_dir / "probe-v3"
        src.write_text("int main(void){return 0;}\n")
        subprocess.run(["cc", "-O2", "-march=x86-64-v3", "-mneeded", str(src), "-o", str(exe)], check=True)
        out["negative_probe"] = {"path": str(exe), "x86_isa_needed": elf_isa(exe)}
        negatives.append(exe)
    if args.negative_binary:
        negatives.append(pathlib.Path(args.negative_binary).resolve())
    out["negative_controls"] = []
    for neg in negatives:
        neg_isa = elf_isa(neg)
        # The metadata gate must reject it; under a baseline CPU the negative
        # control must also fail to execute if it carries newer ISA requirements.
        meta_reject = any(v not in ("x86-64-baseline", "x86-64") for v in neg_isa) or not neg_isa
        cpu_fail = None
        if cpus:
            r = run(qemu_argv(qemu, "qemu64", neg, "--version"), "/")
            cpu_fail = r["rc"] != 0
        detected = meta_reject or bool(cpu_fail)
        out["negative_controls"].append({"path": str(neg), "sha256": sha256_file(neg),
                                         "x86_isa_needed": neg_isa,
                                         "metadata_rejected": meta_reject,
                                         "qemu_failure": cpu_fail,
                                         "detected": detected})
        if not detected:
            out["negative_control_failure"] = f"gate failed to reject {neg}"
    all_ok = metadata_ok and not out.get("negative_control_failure")
    for cpu in cpus:
        suite = functional_suite(qemu, cpu, binary)
        ok = all(v.get("ok") for v in suite.values())
        out["cpus"][cpu] = {"ok": ok, "tests": suite}
        if not ok: all_ok = False
    if args.require_metadata_only_rejection:
        for item in out["negative_controls"]:
            if not item["metadata_rejected"]:
                all_ok = False
                out["negative_control_failure"] = f"negative control lacked incompatible ELF metadata: {item['path']}"
    out["ok"] = bool(all_ok)
    if args.out:
        pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"ok": out["ok"], "binary_sha256": out["binary"]["sha256"],
                      "isa": isa, "cpus": {k: v["ok"] for k, v in out["cpus"].items()},
                      "negative_controls": [n["detected"] for n in out["negative_controls"]]}))
    return 0 if all_ok else 1

if __name__ == "__main__":
    raise SystemExit(main())
