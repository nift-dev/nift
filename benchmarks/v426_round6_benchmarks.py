#!/usr/bin/env python3
"""v4.26 Round 6 local engineering benchmarks (real fixture inventories,
external fingerprinting, task graph scaling, batched remote transfers and
concurrent coding-agent worktrees). Expensive hosted/Linode certification is
performed separately; this script keeps raw evidence locally."""
from __future__ import annotations
import json, os, pathlib, shutil, socket, statistics, subprocess, sys, tempfile, time

ROOT = pathlib.Path(__file__).resolve().parents[1]
NIFT = str(ROOT / "nift")
BASE = "/home/nick/Repositories/nift/v426-work/baseline/nift-4.25.0-linux-x86_64/nift"
WORK = pathlib.Path("/home/nick/Repositories/nift/v426-work/bench-tmp")

def run(cmd, cwd, env=None, timeout=600, capture=False):
    e = os.environ.copy()
    if env:
        e.update(env)
    t = time.perf_counter()
    p = subprocess.run(cmd, cwd=cwd, env=e, text=True,
                       stdout=subprocess.PIPE if capture else subprocess.DEVNULL,
                       stderr=subprocess.PIPE if capture else subprocess.DEVNULL,
                       timeout=timeout)
    return time.perf_counter() - t, p

def json_run(cmd, cwd, env=None, timeout=600):
    dt, p = run(cmd, cwd, env=env, timeout=timeout, capture=True)
    try:
        data = json.loads(p.stdout)
    except Exception:
        data = {"_raw": p.stdout[-1000:], "_err": p.stderr[-1000:]}
    return dt, p.returncode, data

def make_project(path, tasks, files=None, top=False, **extra):
    path = pathlib.Path(path)
    (path / ".nift").mkdir(parents=True, exist_ok=True)
    if top:
        cfg = {"tasks": tasks, **extra}
    else:
        cfg = {"config": {"tasks": tasks, **extra}}
    (path / ".nift/config.json").write_text(json.dumps(cfg, indent=2) + "\n")
    for rel, content in (files or {}).items():
        fp = path / rel
        fp.parent.mkdir(parents=True, exist_ok=True)
        fp.write_text(content)
    return path

def bench_migration_restoration():
    fixtures = {
        "newton-agent": "/home/nick/Repositories/nift/disney-campaign/work/migrations/newton-agent",
        "materialx-agent": "/home/nick/Repositories/nift/disney-campaign/work/migrations/materialx-agent",
        "smithy4s-agent": "/home/nick/Repositories/nift/disney-campaign/work/migrations/smithy4s-agent",
        "disney-agent": "/home/nick/Repositories/nift/disney-campaign/work/migrations/disney-agent",
        "openusd-public-r3": "/home/nick/Repositories/nift/disney-campaign/work/ou-public-r3",
    }
    results = {}
    for name, source in fixtures.items():
        src = pathlib.Path(source)
        if not src.exists():
            continue
        seed = WORK / "seeds" / name
        if seed.exists():
            shutil.rmtree(seed)
        seed.mkdir(parents=True)
        source_dirs = [d for d in ("public", "generated") if (src / d).exists()]
        if name == "openusd-public-r3":
            source_dirs = ["."]
        file_count = 0
        byte_count = 0
        for d in source_dirs:
            s = src / d
            dest = seed / (d if d != "." else "public")
            if s.is_dir():
                shutil.copytree(s, dest)
            for f in dest.rglob("*"):
                if f.is_file():
                    file_count += 1
                    byte_count += f.stat().st_size
        if file_count == 0:
            continue
        fixture_res = {"files": file_count, "bytes": byte_count}
        for label, binary in (("v4.25_baseline", BASE), ("v4.26_candidate", NIFT)):
            project = make_project(
                WORK / "restore" / name / label,
                {"build": {
                    "command": f"rm -rf public generated && cp -a {seed}/public public && "
                               + (f"cp -a {seed}/generated generated" if (seed / "generated").exists() else "mkdir -p generated"),
                    "inputs": ["token.txt"], "outputs": ["public/**", "generated/**"], "cache": True}},
                {"token.txt": "1"})
            cold, rc, data = json_run([binary, "run", "build", "--json"], project)
            if rc != 0:
                fixture_res[label] = {"error": data}
                continue
            shutil.rmtree(project / "public"); shutil.rmtree(project / "generated")
            shutil.rmtree(project / ".nift/tasks", ignore_errors=True)
            restore, rc2, data2 = json_run([binary, "run", "build", "--json"], project)
            fixture_res[label] = {
                "cold_seconds": round(cold, 4), "full_restore_seconds": round(restore, 4),
                "status": data2.get("status"), "artifacts_restored": data2.get("artifacts_restored"),
            }
            if label == "v4.26_candidate":
                # selective one-missing repair (state exists after full restore)
                first_file = next(ret for ret in sorted((project / "public").rglob("*")) if ret.is_file())
                rel = first_file.relative_to(project).as_posix()
                first_file.unlink()
                selective, rc3, data3 = json_run([binary, "run", "build", "--json"], project)
                fixture_res["v4.26_selective_one_missing"] = {
                    "seconds": round(selective, 4), "status": data3.get("status"),
                    "artifacts_restored": data3.get("artifacts_restored"),
                    "missing": rel,
                }
        results[name] = fixture_res
    return results

STAGE_SCRIPT = r'''
import hashlib, json, os, subprocess, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parent
def sha(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1024*1024), b""):
            h.update(chunk)
    return h.hexdigest()
def tree(root):
    out = {}
    root = Path(root)
    if not root.exists(): return out
    for p in sorted(root.rglob("*")):
        if not p.is_file(): continue
        rel = p.relative_to(root).as_posix()
        if any(part in (".git", "__pycache__", "node_modules") for part in Path(rel).parts): continue
        out[rel] = [p.stat().st_size, sha(p)]
    return out
def probe(cmd):
    p = subprocess.run(cmd, shell=True, capture_output=True, text=True, timeout=120)
    return [p.returncode, (p.stdout + p.stderr).strip()[:4000]]
manifest = {
  "schema": "staging-v1",
  "tree": tree(os.environ["EXT_ROOT"]),
  "probes": [probe("python3 --version"),
             probe("python3 -c 'import json,sys; print(sys.version, sys.executable)'")],
  "env": {k: os.environ.get(k, "") for k in ("STAGE_MODE",)},
}
data = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
target = ROOT / ".task-inputs.json"
tmp = target.with_suffix(".tmp")
tmp.write_bytes(data); os.replace(tmp, target)
'''

def bench_external_staging():
    sources = {
        "newton-like": "/home/nick/Repositories/nift/disney-campaign/work/ou-guide-baseline",
        "materialx-like": "/home/nick/Repositories/nift/disney-campaign/work/sources/mx-v1396",
        "openusd-like": "/home/nick/Repositories/nift/cern-campaign/work/sources/root",
    }
    results = {}
    for name, source in sources.items():
        if not pathlib.Path(source).is_dir():
            continue
        trees = list(pathlib.Path(source).rglob("*"))
        files = sum(1 for p in trees if p.is_file())
        size = sum(p.stat().st_size for p in trees if p.is_file())
        res = {"files": files, "bytes": size}
        # Baseline staged workflow (v4.25)
        base = make_project(WORK / "stage" / name / "baseline",
            {"stage": {"command": "python3 -B stage_external.py", "cache": False},
             "publish": {"command": "mkdir -p out && cat .task-inputs.json > out/result.txt",
                         "dependsOn": ["stage"],
                         "inputs": ["stage_external.py", "token.txt", ".task-inputs.json"],
                         "outputs": ["out/result.txt"], "cache": True,
                         "toolchain": ["python3 --version"]}},
            {"stage_external.py": STAGE_SCRIPT, "token.txt": "1"})
        env = {"EXT_ROOT": source, "STAGE_MODE": "a"}
        cold, rc, data = json_run([BASE, "run", "publish", "--json"], base, env=env)
        shutil.rmtree(base / "out"); shutil.rmtree(base / ".nift/tasks", ignore_errors=True)
        hit, rc2, data2 = json_run([BASE, "run", "publish", "--json"], base, env=env)
        # measure staging task alone
        stage_dt, _, _ = json_run([BASE, "run", "stage", "--json"], base, env=env)
        res["v4.25_staged"] = {"cold_seconds": round(cold, 4),
                               "cached_restore_seconds": round(hit, 4),
                               "staging_seconds": round(stage_dt, 4),
                               "restore_status": data2.get("status")}
        # Candidate native externalInputs + persistent named toolchain
        cand = make_project(WORK / "stage" / name / "candidate",
            {"publish": {"command": "mkdir -p out && echo ok > out/result.txt",
                         "inputs": ["token.txt"], "outputs": ["out/result.txt"],
                         "cache": True, "externalInputs": ["upstream"],
                         "toolchains": ["python"]}},
            {"token.txt": "1"}, top=True,
            externalInputs={"upstream": {"path": "${EXT_ROOT}", "inputs": ["**", "!**/.git/**"]}},
            toolchains={"python": {"command": "python3 --version", "inputs": ["token.txt"],
                                    "persistent": True}})
        cold2, rc3, data3 = json_run([NIFT, "run", "publish", "--json"], cand, env=env)
        shutil.rmtree(cand / "out"); shutil.rmtree(cand / ".nift/tasks", ignore_errors=True)
        hit2, rc4, data4 = json_run([NIFT, "run", "publish", "--json"], cand, env=env)
        res["v4.26_native"] = {"cold_seconds": round(cold2, 4),
                               "cached_restore_seconds": round(hit2, 4),
                               "restore_status": data4.get("status"),
                               "restore_seconds": round(hit2, 4)}
        if rc2 == 0 and rc4 == 0:
            res["staging_speedup"] = round(res["v4.25_staged"]["staging_seconds"] / max(hit2, 1e-6), 2)
        results[name] = res
    return results

def bench_graph_scaling():
    results = {}
    for count in (1, 10, 100, 1000, 10000, 50000):
        project = WORK / "graphs" / str(count)
        if not project.exists():
            (project / ".nift").mkdir(parents=True, exist_ok=True)
            tasks = {f"t{i}": {"command": "true", "inputs": [], "outputs": [], "cache": False}
                     for i in range(count)}
            (project / ".nift/config.json").write_text(json.dumps({"config": {"tasks": tasks}}))
        res = {}
        for label, binary in (("v4.25_baseline", BASE), ("v4.26_candidate", NIFT)):
            list_dt, rc, _ = json_run([binary, "tasks", "--json"], project)
            dry_dt, rc2, _ = json_run([binary, "run", "t0", "--dry-run", "--json"], project)
            res[label] = {"list_json_seconds": round(list_dt, 4),
                          "single_root_dry_run_seconds": round(dry_dt, 4),
                          "rc": [rc, rc2]}
        results[str(count)] = res
    return results

class RemoteServer:
    def __init__(self, root, token="secret"):
        self.root = pathlib.Path(root)
        sock = socket.socket(); sock.bind(("127.0.0.1", 0)); self.port = sock.getsockname()[1]; sock.close()
        script = str(ROOT / "tools" / "remote_cache_server.py")
        self.proc = subprocess.Popen([sys.executable, script, "--host", "127.0.0.1",
                                      "--port", str(self.port), "--root", str(self.root),
                                      "--token", token],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                s = socket.create_connection(("127.0.0.1", self.port), timeout=0.2); s.close(); return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("remote server did not start")
    @property
    def url(self): return f"http://127.0.0.1:{self.port}"
    def stop(self):
        self.proc.terminate()
        try: self.proc.wait(timeout=3)
        except Exception: self.proc.kill()
        for s in (self.proc.stdout, self.proc.stderr):
            try: s.close()
            except Exception: pass

def bench_remote_batching():
    results = {}
    server = RemoteServer(WORK / "remote-srv")
    env = {"NIFT_TASK_CACHE_TOKEN": "secret"}
    try:
        for count in (100, 1000, 5000, 20000):
            proj = WORK / "remote" / str(count)
            if proj.exists(): shutil.rmtree(proj)
            (proj / ".nift").mkdir(parents=True); (proj / "src").mkdir()
            (proj / "src/in.txt").write_text("x")
            cmd = ("rm -rf out && mkdir -p out && python3 -c \"import pathlib; d=pathlib.Path('out'); "
                   f"[ (d/f'f{{i}}').write_text(str(i)) for i in range({count}) ]\"")
            (proj / ".nift/config.json").write_text(json.dumps({"config": {
                "task-remote-cache-url": server.url,
                "task-remote-cache-namespace": f"bench-{count}",
                "tasks": {"build": {"command": cmd, "inputs": ["src/**"],
                                     "outputs": ["out/**"], "cache": True}}}}))
            cold_dt, rc, cold = json_run([NIFT, "run", "build", "--json"], proj, env=env)
            fresh = WORK / "remote" / f"{count}-fresh"
            if fresh.exists(): shutil.rmtree(fresh)
            shutil.copytree(proj, fresh)
            shutil.rmtree(fresh / ".nift/task-cache", ignore_errors=True)
            shutil.rmtree(fresh / ".nift/tasks", ignore_errors=True)
            shutil.rmtree(fresh / "out", ignore_errors=True)
            hit_dt, rc2, hit = json_run([NIFT, "run", "build", "--json"], fresh, env=env)
            results[str(count)] = {
                "cold_seconds": round(cold_dt, 4), "remote_restore_seconds": round(hit_dt, 4),
                "status": hit.get("status"), "source": hit.get("source"),
                "bytes_downloaded": hit.get("bytes_downloaded"),
                "bytes_uploaded": cold.get("bytes_uploaded"),
                "remote_stats": hit.get("remote_cache"),
                "command_ran": (fresh / "runs.log").exists(),
            }
    finally:
        server.stop()
    return results

def bench_agents():
    import concurrent.futures
    base = WORK / "agents"
    if base.exists(): shutil.rmtree(base)
    main = base / "main"; (main / ".nift").mkdir(parents=True); (main / "src").mkdir()
    (main / "src/in.txt").write_text("a")
    (main / ".nift/config.json").write_text(json.dumps({"config": {
        "task-cache-worktrees": True,
        "tasks": {"build": {"command": "sh -c 'echo x >> runs.log; sleep 0.1; mkdir -p out; cat src/in.txt > out.txt'",
                            "inputs": ["src/**"], "outputs": ["out.txt"], "cache": True}}}}))
    subprocess.run(["git", "init", "-q"], cwd=main, check=True)
    subprocess.run(["git", "config", "user.email", "t@e.c"], cwd=main, check=True)
    subprocess.run(["git", "config", "user.name", "t"], cwd=main, check=True)
    (main / ".gitignore").write_text(".nift/task-cache/\n.nift/tasks/\nout.txt\nruns.log\n")
    subprocess.run(["git", "add", "-A"], cwd=main, check=True)
    subprocess.run(["git", "commit", "-qm", "init"], cwd=main, check=True)
    worktrees = []
    for i in range(32):
        wt = base / f"wt{i}"
        subprocess.run(["git", "worktree", "add", "--detach", str(wt), "HEAD"], cwd=main,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        worktrees.append(wt)
    results = {}
    for count in (1, 4, 8, 16, 32):
        cache_dir = main / ".git" / "nift-task-cache"
        if cache_dir.exists(): shutil.rmtree(cache_dir)
        for wt in worktrees[:count]:
            shutil.rmtree(wt / ".nift/tasks", ignore_errors=True)
            (wt / "out.txt").unlink(missing_ok=True)
            (wt / "runs.log").unlink(missing_ok=True)
        def invoke(wt):
            return json_run([NIFT, "run", "build", "--json"], wt)
        t0 = time.perf_counter()
        with concurrent.futures.ThreadPoolExecutor(max_workers=count) as pool:
            outcomes = list(pool.map(invoke, worktrees[:count]))
        wall = time.perf_counter() - t0
        statuses = [o[2].get("status") for o in outcomes]
        executions = sum(1 for wt in worktrees[:count] if (wt / "runs.log").exists())
        results[str(count)] = {"wall_seconds": round(wall, 4),
                               "executions": executions,
                               "statuses": statuses,
                               "all_ok": all(o[1] == 0 for o in outcomes)}
    return results

def main():
    if WORK.exists(): shutil.rmtree(WORK)
    WORK.mkdir(parents=True)
    out = {"timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
           "host": os.uname().nodename + " " + os.uname().machine,
           "nift_version": subprocess.run([NIFT, "--version"], text=True, capture_output=True).stdout.strip(),
           "sections": {}}
    sections = sys.argv[1:] or ["migration_restoration", "external_staging", "graph_scaling", "remote_batching", "agent_worktrees"]
    funcs = {"migration_restoration": bench_migration_restoration,
             "external_staging": bench_external_staging,
             "graph_scaling": bench_graph_scaling,
             "remote_batching": bench_remote_batching,
             "agent_worktrees": bench_agents}
    for name in sections:
        if name not in funcs: continue
        print("===", name, flush=True)
        try:
            out["sections"][name] = funcs[name]()
        except Exception as exc:
            out["sections"][name] = {"error": str(exc)}
        print(json.dumps(out["sections"][name], indent=1)[:2000], flush=True)
    dest = pathlib.Path("/home/nick/Repositories/nift/v426-work/evidence/round6_benchmarks.json")
    dest.write_text(json.dumps(out, indent=2) + "\n")
    print("wrote", dest)

if __name__ == "__main__":
    main()
