#!/usr/bin/env python3
"""v4.26 Round-15 local multi-process distributed scaling and recovery benchmark."""
from __future__ import annotations
import argparse, json, os, pathlib, shutil, signal, socket, subprocess, sys, time

def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p

class Coordinator:
    def __init__(self, nift, root, port=None, lease=30):
        self.nift = nift
        self.root = pathlib.Path(root)
        self.root.mkdir(parents=True, exist_ok=True)
        self.port = port or free_port()
        self.proc = None
        self.lease = lease
    @property
    def url(self): return f"http://127.0.0.1:{self.port}"
    def start(self):
        script = pathlib.Path(self.nift).parent / "tools/distributed_coordinator.py"
        self.proc = subprocess.Popen([sys.executable, str(script), "--host", "127.0.0.1",
                                      "--port", str(self.port), "--root", str(self.root),
                                      "--token", "secret", "--lease-seconds", str(self.lease)],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                socket.create_connection(("127.0.0.1", self.port), timeout=0.2).close()
                return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("coordinator did not start")
    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try: self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired: self.proc.kill()

def write_project(root, tasks):
    root = pathlib.Path(root)
    (root / ".nift").mkdir(parents=True, exist_ok=True)
    (root / ".nift/config.json").write_text(json.dumps({"config": {"tasks": tasks}}, separators=(",", ":")))
    return root

def task_table(count, sleep_s, tag="t"):
    tasks = {}
    for i in range(count):
        name = f"{tag}{i}"
        tasks[name] = {
            "command": ("sh -c 's=$(date +%s%N); sleep " + str(sleep_s) +
                        "; e=$(date +%s%N); echo " + name + " $s $e >> runs.log; "
                        "mkdir -p out; echo done > out/" + name + ".txt'"),
            "inputs": [], "outputs": [f"out/{name}.txt"], "cache": False,
        }
    return tasks

def start_worker(nift, coord_url, workdir, wid=None):
    args = [nift, "worker", "--coordinator", coord_url, "--token-env", "NIFT_COORDINATOR_TOKEN",
            "--workdir", str(workdir), "--poll-ms", "20"]
    if wid: args += ["--id", wid]
    env = os.environ.copy(); env["NIFT_COORDINATOR_TOKEN"] = "secret"
    return subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                            text=True, start_new_session=True)

def run_case(nift, work, count, sleep_s, nworkers, keep=False):
    case_root = pathlib.Path(work) / f"case-{count}-{nworkers}-{time.time_ns()}"
    if case_root.exists(): shutil.rmtree(case_root)
    case_root.mkdir(parents=True)
    coord = Coordinator(nift, case_root / "coord")
    coord.start()
    workers = []
    try:
        tasks = task_table(count, sleep_s)
        client = write_project(case_root / "client", tasks)
        worker_dirs = []
        for i in range(nworkers):
            wd = write_project(case_root / f"worker-{i}", tasks)
            worker_dirs.append(wd)
            workers.append(start_worker(nift, coord.url, wd, f"w-{i}"))
        time.sleep(0.5)
        roots = [f"t{i}" for i in range(count)]
        env = os.environ.copy(); env["NIFT_COORDINATOR_TOKEN"] = "secret"
        cmd = [nift, "run", "--roots", *roots, "--distributed", "--coordinator", coord.url,
               "--coordinator-token-env", "NIFT_COORDINATOR_TOKEN",
               "--distributed-timeout-seconds", "120", "--distributed-poll-ms", "20", "--json"]
        t0 = time.perf_counter()
        p = subprocess.run(cmd, cwd=client, env=env, capture_output=True, text=True, timeout=180)
        wall = time.perf_counter() - t0
        if p.returncode != 0:
            raise RuntimeError(f"client failed rc={p.returncode}: {p.stdout[-1000:]} {p.stderr[-1000:]}")
        doc = json.loads(p.stdout)
        restored = sum(1 for i in range(count) if (client / f"out/t{i}.txt").read_text().strip() == "done")
        task_reports = doc.get("tasks", [doc])
        distributed = sum(1 for t in task_reports if t.get("source") == "distributed-worker")
        worker_task_counts = []
        intervals = []
        for wd in worker_dirs:
            log = wd / "runs.log"
            lines = log.read_text().splitlines() if log.exists() else []
            worker_task_counts.append(len(lines))
            for line in lines:
                parts = line.split()
                if len(parts) == 3:
                    intervals.append((int(parts[1]), int(parts[2])))
        task_ns = sum(e - s for s, e in intervals)
        busy_s = task_ns / 1e9
        util = busy_s / (nworkers * wall) if wall > 0 else 0.0
        span = (max(e for _, e in intervals) - min(s for s, _ in intervals)) / 1e9 if intervals else 0
        result = {"tasks": count, "sleep_s": sleep_s, "workers": nworkers,
                  "wall_seconds": round(wall, 4), "speedup_vs_one": None,
                  "restored_outputs": restored, "distributed_reports": distributed,
                  "worker_task_counts": worker_task_counts,
                  "worker_busy_seconds_approx": round(busy_s, 4),
                  "busy_span_seconds": round(span, 4),
                  "utilization_approx": round(util, 4),
                  "report_status": doc.get("status"), "report_task_count": len(task_reports)}
        return result
    finally:
        for w in workers:
            if w.poll() is None:
                w.terminate()
                try: w.wait(timeout=2)
                except subprocess.TimeoutExpired: w.kill()
        coord.stop()
        if not keep:
            shutil.rmtree(case_root, ignore_errors=True)

def worker_failure_case(nift, work, count=20, sleep_s=0.15):
    root = pathlib.Path(work) / f"failcase-{time.time_ns()}"
    if root.exists(): shutil.rmtree(root)
    root.mkdir(parents=True)
    coord = Coordinator(nift, root / "coord", lease=2)
    coord.start()
    workers = []
    try:
        tasks = task_table(count, sleep_s)
        client = write_project(root / "client", tasks)
        worker_dirs = []
        for i in range(2):
            wd = write_project(root / f"worker-{i}", tasks); worker_dirs.append(wd)
            workers.append(start_worker(nift, coord.url, wd, f"w-{i}"))
        time.sleep(0.5)
        env = os.environ.copy(); env["NIFT_COORDINATOR_TOKEN"] = "secret"
        roots = [f"t{i}" for i in range(count)]
        cmd = [nift, "run", "--roots", *roots, "--distributed", "--coordinator", coord.url,
               "--coordinator-token-env", "NIFT_COORDINATOR_TOKEN",
               "--distributed-timeout-seconds", "60", "--distributed-poll-ms", "20", "--json"]
        p = subprocess.Popen(cmd, cwd=client, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        time.sleep(0.5)
        # kill worker 0 (and its process group) mid-job; lease expiry recovers the job
        try:
            os.killpg(os.getpgid(workers[0].pid), signal.SIGKILL)
        except ProcessLookupError:
            pass
        try:
            workers[0].wait(timeout=2)
        except Exception:
            pass
        t0 = time.perf_counter()
        out, err = p.communicate(timeout=90)
        wall = time.perf_counter() - t0
        if p.returncode != 0:
            return {"ok": False, "win": wall, "rc": p.returncode, "stdout": out[-1000:], "stderr": err[-1000:]}
        doc = json.loads(out)
        restored = sum(1 for i in range(count) if (client / f"out/t{i}.txt").exists() and
                       (client / f"out/t{i}.txt").read_text().strip() == "done")
        return {"ok": restored == count and doc.get("status") == "ok", "recovery_wall_seconds": round(wall, 4),
                "restored_outputs": restored, "tasks": count, "surviving_worker": "w-1",
                "worker0_killed": True, "status": doc.get("status")}
    finally:
        for w in workers:
            if w.poll() is None:
                w.terminate()
                try: w.wait(timeout=2)
                except subprocess.TimeoutExpired: w.kill()
        coord.stop()
        shutil.rmtree(root, ignore_errors=True)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--tasks", type=int, default=60)
    ap.add_argument("--sleep", type=float, default=0.15)
    ap.add_argument("--workers", default="1,2,3")
    ap.add_argument("--failure-tasks", type=int, default=20)
    ap.add_argument("--skip-failure", action="store_true")
    args = ap.parse_args()
    nift = str(pathlib.Path(args.nift).resolve())
    work = pathlib.Path(args.workdir); work.mkdir(parents=True, exist_ok=True)
    out = {"meta": {"nift": nift, "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())},
           "scaling": {}, "worker_failure_recovery": None}
    for nw in [int(x) for x in args.workers.split(",") if x.strip()]:
        res = run_case(nift, work, args.tasks, args.sleep, nw)
        out["scaling"][str(nw)] = res
        print(json.dumps(res), flush=True)
    base = out["scaling"].get("1", {}).get("wall_seconds")
    for key, res in out["scaling"].items():
        if base and res["wall_seconds"]:
            res["speedup_vs_one"] = round(base / res["wall_seconds"], 3)
    if not args.skip_failure:
        out["worker_failure_recovery"] = worker_failure_case(nift, work, args.failure_tasks, args.sleep)
        print(json.dumps(out["worker_failure_recovery"]), flush=True)
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print("wrote", args.out)
if __name__ == "__main__":
    main()
