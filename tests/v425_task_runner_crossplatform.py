#!/usr/bin/env python3
"""Portable Nift v4.25 task-runner tests for Linux, macOS, Windows and FreeBSD.

Commands invoke a small Python helper so the suite exercises task scheduling,
cache keys, locking, restoration, concurrency and cancellation using ordinary
process execution without POSIX-only shell syntax.
"""
from __future__ import annotations
import concurrent.futures
import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import time

NIFT = os.environ.get("NIFT_BIN") or str(pathlib.Path(__file__).resolve().parents[1] / "nift")
IS_POSIX = os.name == "posix"
IS_WINDOWS = (os.name == "nt" or sys.platform.startswith(("msys", "cygwin"))
              or bool(os.environ.get("MSYSTEM")))
PRESERVES_FILE_MODE = IS_POSIX and not IS_WINDOWS
PYTHON = sys.executable
PY_CMD = "python" if os.name == "nt" else "python3"
failures = []
passes = 0


def check(cond, msg):
    global passes
    if cond:
        passes += 1
        print("ok:", msg, flush=True)
    else:
        failures.append(msg)
        print("FAIL:", msg, flush=True)


HELPER = r'''import os, pathlib, sys, time
cmd = sys.argv[1]
if cmd == "write":
    p = pathlib.Path(sys.argv[2]); p.parent.mkdir(parents=True, exist_ok=True); p.write_text(sys.argv[3])
elif cmd == "append":
    p = pathlib.Path(sys.argv[2]); p.parent.mkdir(parents=True, exist_ok=True)
    with p.open("a", encoding="utf-8") as f: f.write(sys.argv[3])
elif cmd == "argswrite":
    p = pathlib.Path(sys.argv[2]); p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(" ".join(sys.argv[3:]))
elif cmd == "copy":
    src = pathlib.Path(sys.argv[2]); dst = pathlib.Path(sys.argv[3])
    dst.parent.mkdir(parents=True, exist_ok=True); dst.write_text(src.read_text())
elif cmd == "build":
    src = pathlib.Path(sys.argv[2]); dst = pathlib.Path(sys.argv[3])
    dst.parent.mkdir(parents=True, exist_ok=True); dst.write_text(src.read_text())
    (dst.parent / "empty" / "nested").mkdir(parents=True, exist_ok=True)
elif cmd == "sleepwrite":
    if sys.argv[5:]: pathlib.Path(sys.argv[5]).write_text(str(os.getpid()))
    time.sleep(float(sys.argv[2]))
    p = pathlib.Path(sys.argv[3]); p.parent.mkdir(parents=True, exist_ok=True); p.write_text(sys.argv[4])
    if sys.argv[5:]: pathlib.Path(sys.argv[5]).write_text(str(os.getpid()))
elif cmd == "start_sleep_read":
    pathlib.Path(sys.argv[2]).write_text("started")
    time.sleep(float(sys.argv[3]))
    src = pathlib.Path(sys.argv[4]); dst = pathlib.Path(sys.argv[5])
    dst.parent.mkdir(parents=True, exist_ok=True); dst.write_text(src.read_text())
elif cmd == "require":
    if not pathlib.Path(sys.argv[2]).exists(): sys.exit(7)
    pathlib.Path(sys.argv[3]).write_text(sys.argv[4])
elif cmd == "envwrite":
    p = pathlib.Path(sys.argv[2]); p.parent.mkdir(parents=True, exist_ok=True); p.write_text(os.environ.get(sys.argv[3], "<unset>"))
elif cmd == "unicode":
    p = pathlib.Path("dir space") / "out-é.txt"; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(sys.argv[2])
elif cmd == "mode":
    p = pathlib.Path(sys.argv[2]); p.parent.mkdir(parents=True, exist_ok=True); p.write_text(sys.argv[3])
    try: os.chmod(p, 0o755)
    except OSError: pass
elif cmd == "symlink":
    target = sys.argv[2]; link = pathlib.Path(sys.argv[3])
    link.parent.mkdir(parents=True, exist_ok=True)
    try: link.symlink_to(target)
    except OSError: sys.exit(3)
elif cmd == "fail":
    sys.exit(int(sys.argv[2]))
'''


class Project:
    def __init__(self, root=None):
        self.tmp = None
        if root is None:
            self.tmp = tempfile.TemporaryDirectory(prefix="nift-v425-xplat-")
            self.root = pathlib.Path(self.tmp.name)
        else:
            self.root = pathlib.Path(root)
        (self.root / ".nift").mkdir(parents=True, exist_ok=True)
        (self.root / "helper.py").write_text(HELPER, encoding="utf-8")

    def close(self):
        if self.tmp:
            self.tmp.cleanup()

    def config(self, tasks, **extra):
        cfg = {"config": {"tasks": tasks, **extra}}
        (self.root / ".nift/config.json").write_text(json.dumps(cfg), encoding="utf-8")

    def cmd(self, *args):
        return PY_CMD + " helper.py " + " ".join(args)

    def write(self, rel, text):
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8")
        return p

    def read(self, rel):
        return (self.root / rel).read_text(encoding="utf-8")

    def exists(self, rel):
        return (self.root / rel).exists()

    def run(self, args, env=None, timeout=60):
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        if env: e.update(env)
        return subprocess.run([NIFT, *args], cwd=self.root, env=e, text=True,
                              capture_output=True, timeout=timeout)

    def json_run(self, args, env=None, timeout=60, expect_rc=0):
        p = self.run(args, env=env, timeout=timeout)
        try: data = json.loads(p.stdout)
        except Exception: data = None
        check(p.returncode == expect_rc,
              f"{args} rc {p.returncode} != {expect_rc} stderr={p.stderr[-300:]} stdout={p.stdout[-300:]}")
        check(data is not None, f"{args} output is JSON")
        return p, data or {}


def test_basic_workflow_and_cache():
    p = Project()
    try:
        p.write("src/in.txt", "A")
        p.config({
            "build": {"command": p.cmd("build", "src/in.txt", "out/a.txt"),
                      "inputs": ["src/in.txt"], "outputs": ["out/a.txt"], "cache": True},
            "check": {"command": p.cmd("write", "check.out", "ok"), "inputs": ["src/in.txt"],
                      "cache": True},
            "bad": {"command": p.cmd("fail", "6"), "cache": True},
        })
        r, d = p.json_run(["run", "build", "--json"])
        check(r.returncode == 0 and d.get("status") == "executed" and p.read("out/a.txt") == "A",
              f"cold build: {d}")
        r, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "up-to-date", f"unchanged build up-to-date: {d}")
        shutil.rmtree(p.root / "out")
        r, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out/a.txt") == "A",
              f"deleted output restore: {d}")
        p.write("out/a.txt", "MUTATED")
        r, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out/a.txt") == "A",
              f"modified output restore: {d}")
        p.write("src/in.txt", "B")
        r, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "executed" and p.read("out/a.txt") == "B", f"A->B execute: {d}")
        p.write("src/in.txt", "A")
        r, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out/a.txt") == "A", f"B->A restore: {d}")
        check((p.root / "out/empty/nested").is_dir(), "empty directory restored")
        # outputless task cache
        r, d = p.json_run(["run", "check", "--json"])
        check(d.get("status") == "executed", f"outputless cold: {d}")
        r, d = p.json_run(["run", "check", "--json"])
        check(d.get("status") == "up-to-date", f"outputless up-to-date: {d}")
        for f in (p.root / ".nift/tasks/state").glob("*.json"):
            f.unlink()
        r, d = p.json_run(["run", "check", "--json"])
        check(d.get("status") == "cache-hit" and d.get("artifacts_restored") == 0,
              f"outputless cache hit: {d}")
        # failed task is never cached
        r, d = p.json_run(["run", "bad", "--json"], expect_rc=6)
        check(d.get("status") == "failed", f"failed task: {d}")
        r = p.run(["run", "bad"])
        check(r.returncode == 6, "failed task retried")
        # cache commands
        r, st = p.json_run(["cache", "verify", "--json"])
        check(st.get("ok") is True, f"cache verify: {st}")
        r, st = p.json_run(["cache", "status", "--json"])
        check(st.get("entries", 0) >= 2, f"cache status: {st}")
        r, pr = p.json_run(["cache", "prune", "--max-bytes=0", "--json"])
        check(r.returncode == 0, f"cache prune: {pr}")
    finally:
        p.close()


def test_graph_parameters_and_env():
    p = Project()
    try:
        p.write("src/in.txt", "x")
        p.config({
            "a": {"command": p.cmd("write", "order/a", "a")},
            "b": {"command": p.cmd("require", "order/a", "order/b", "b"), "dependsOn": ["a"]},
            "c": {"command": p.cmd("require", "order/a", "order/c", "c"), "dependsOn": ["a"]},
            "join": {"command": p.cmd("require", "order/b", "order/joined", "j"),
                     "dependsOn": ["b", "c"]},
            "args": {"command": p.cmd("argswrite", "args.out"), "args": ["head"]},
            "env": {"command": p.cmd("envwrite", "env.out", "NIFT_X_ENV"),
                    "inputs": ["src/in.txt"], "outputs": ["env.out"],
                    "envInputs": ["NIFT_X_ENV"], "cache": True},
        })
        r, d = p.json_run(["run", "join", "--json"], timeout=60)
        tasks = d.get("tasks", [])
        check(r.returncode == 0 and p.read("order/joined") == "j", f"dependency graph: {d}")
        check(len([t for t in tasks if t.get("task") == "a" and t.get("status") == "executed"]) == 1,
              "shared prerequisite executes once")
        r = p.run(["run", "args", "forwarded"])
        check(r.returncode == 0 and p.read("args.out") == "head forwarded", f"declared/forwarded args: {r.stderr}")
        r, d = p.json_run(["run", "env", "--json"], env={"NIFT_X_ENV": "one"})
        check(d.get("status") == "executed" and p.read("env.out") == "one", f"envInput run: {d}")
        r, d = p.json_run(["run", "env", "--json"], env={"NIFT_X_ENV": "two"})
        check(d.get("status") == "executed" and p.read("env.out") == "two", f"envInput change: {d}")
        r, d = p.json_run(["run", "env", "--json"], env={"NIFT_X_ENV": "one"})
        check(d.get("status") == "cache-hit" and p.read("env.out") == "one", f"envInput A->B->A: {d}")
        raw = "".join(x.read_text() for x in (p.root / ".nift/task-cache/v1/entries").rglob("*.json"))
        check("one" not in raw.replace("nift", "") or "one" not in raw, "env value not in manifest")
        # recursion/unknown/cycle diagnostics
        p.config({"self": {"command": "true", "dependsOn": ["self"]}})
        r = p.run(["run", "self"])
        check(r.returncode != 0 and "cycle" in r.stderr.lower(), "cycle rejected")
    finally:
        p.close()


def test_unicode_mode_and_manifest_corruption():
    p = Project()
    try:
        p.write("src/é.txt", "data")
        p.config({
            "u": {"command": p.cmd("unicode", "payload"), "inputs": ["src/**"],
                  "outputs": ["dir space/out-é.txt"], "cache": True},
            "mode": {"command": p.cmd("mode", "out/tool.sh", "ok"), "inputs": ["src/é.txt"],
                     "outputs": ["out/tool.sh"], "cache": True},
        })
        r, d = p.json_run(["run", "u", "--json"])
        check(r.returncode == 0 and p.read("dir space/out-é.txt") == "payload", f"unicode path: {d}")
        r, d = p.json_run(["run", "mode", "--json"])
        check(r.returncode == 0 and p.read("out/tool.sh") == "ok", f"mode build: {d}")
        if PRESERVES_FILE_MODE:
            check((os.stat(p.root / "out/tool.sh").st_mode & 0o111) != 0, "exec mode preserved")
            shutil.rmtree(p.root / "out")
            r, d = p.json_run(["run", "mode", "--json"])
            check(d.get("status") == "cache-hit" and
                  (os.stat(p.root / "out/tool.sh").st_mode & 0o111) != 0, f"exec mode restored: {d}")
        entry = next(x for x in (p.root / ".nift/task-cache/v1").rglob("*.json")
                     if "entries" in x.parts and json.loads(x.read_text()).get("task") == "u")
        entry.write_text("{broken", encoding="utf-8")
        r, st = p.json_run(["cache", "verify", "--json"], expect_rc=1)
        check(st.get("ok") is False, f"verify corrupt manifest: {st}")
        if p.exists("dir space/out-é.txt"):
            (p.root / "dir space/out-é.txt").unlink()
        r, d = p.json_run(["run", "u", "--json"])
        check(d.get("status") == "executed" and p.read("dir space/out-é.txt") == "payload",
              f"corrupt manifest fallback: {d}")
    finally:
        p.close()


def test_shared_cache_and_dedup():
    base = tempfile.TemporaryDirectory(prefix="nift-v425-xplat-shared-")
    try:
        root = pathlib.Path(base.name)
        shared = root / "cache"
        env = {"NIFT_TASK_CACHE_DIR": str(shared)}
        def make(name, namespace=None, cmd=None, portable=True):
            p = Project(root / name)
            p.write("src/in", "same")
            extra = {"task-cache-namespace": namespace} if namespace else {}
            p.config({"t": {"command": cmd or p.cmd("copy", "src/in", "out/out"),
                            "inputs": ["src/in"], "outputs": ["out/out"],
                            "cache": True, "portable": portable}}, **extra)
            return p
        a = make("a", "shared-ns")
        b = make("b", "shared-ns")
        r, d = a.json_run(["run", "t", "--json"], env=env)
        check(d.get("status") == "executed", f"shared first: {d}")
        r, d = b.json_run(["run", "t", "--json"], env=env)
        check(d.get("status") == "cache-hit" and d.get("source") == "shared-local" and
              b.read("out/out") == "same", f"shared cache restore: {d}")
        c = make("c")
        d0 = make("d")
        r, d = c.json_run(["run", "t", "--json"], env=env)
        check(d.get("status") == "executed", f"default namespace c first: {d}")
        r, d = d0.json_run(["run", "t", "--json"], env=env)
        check(d.get("status") == "executed", f"default namespace isolation: {d}")
        # concurrent dedup
        p = Project(root / "dedup")
        p.write("src/in", "same")
        p.config({"slow": {"command": p.cmd("sleepwrite", "0.4", "out/result", "done", "runs.pid"),
                           "inputs": ["src/in"], "outputs": ["out/result"], "cache": True}},
                 **{"task-cache-namespace": "dedup-ns"})
        def run_one(_):
            return p.run(["run", "slow", "--json"], env=env, timeout=30)
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
            results = list(ex.map(run_one, range(4)))
        datas = []
        for res in results:
            try: datas.append(json.loads(res.stdout))
            except Exception: pass
        check(all(res.returncode == 0 for res in results) and len(datas) == 4,
              f"concurrent rc/data: {[r.returncode for r in results]}")
        check(p.exists("runs.pid") and p.read("out/result") == "done", "concurrent output restored")
        statuses = sorted(str(d.get("status")) for d in datas)
        check(statuses.count("executed") == 1 and statuses.count("cache-hit") == 3,
              f"concurrent dedup statuses: {statuses}")
    finally:
        base.cleanup()


def test_input_race_and_cancellation():
    p = Project()
    try:
        p.write("src/in", "A")
        p.config({"race": {"command": p.cmd("start_sleep_read", "started", "0.6", "src/in", "out/out"),
                           "inputs": ["src/in"], "outputs": ["out/out"], "cache": True}})
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "race", "--json"], cwd=p.root, env=e,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 15
        while time.time() < deadline and not p.exists("started"):
            time.sleep(0.02)
        p.write("src/in", "B")
        out, err = proc.communicate(timeout=20)
        check(proc.returncode != 0 and "changed during execution" in (out + err),
              f"input race rejected: rc={proc.returncode} {out[-200:]} {err[-200:]}")
        entries = [x for x in (p.root / ".nift/task-cache/v1").rglob("*.json")
                   if "entries" in x.parts] if (p.root / ".nift/task-cache").exists() else []
        check(not entries, f"input race did not publish manifest: {entries}")
    finally:
        p.close()
    if not IS_POSIX:
        return
    p = Project()
    try:
        p.config({"long": {"command": p.cmd("sleepwrite", "30", "out/done", "done", "child.pid"),
                           "inputs": ["src/in"], "outputs": ["out/done"], "cache": True}})
        p.write("src/in", "A")
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "long"], cwd=p.root, env=e,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 15
        while time.time() < deadline and not p.exists("child.pid"):
            time.sleep(0.05)
        check(p.exists("child.pid"), "cancellation task started")
        if p.exists("child.pid"):
            child_pid = int(p.read("child.pid").strip())
            proc.send_signal(signal.SIGINT if hasattr(signal, "SIGINT") else signal.SIGTERM)
            try:
                proc.communicate(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill(); proc.communicate()
                check(False, "cancelled task did not exit")
            cancelled_ok = (proc.returncode != 0 if IS_WINDOWS
                            else proc.returncode in (130, 143))
            check(cancelled_ok, f"cancellation exit code {proc.returncode}")
            time.sleep(0.2)
            gone = False
            for _ in range(20):
                try: os.kill(child_pid, 0)
                except ProcessLookupError: gone = True; break
                except OSError: gone = True; break
                time.sleep(0.05)
            check(gone, "cancellation cleaned child process")
    finally:
        p.close()


def test_legacy_fast_path():
    p = Project()
    try:
        p.config({"hello": p.cmd("write", "hello.out", "hi")})
        r = p.run(["run", "hello"])
        check(r.returncode == 0 and p.read("hello.out") == "hi", f"legacy task: {r.stderr}")
        r = p.run(["run", "missing"])
        check(r.returncode != 0 and "unknown task" in r.stderr.lower(), "unknown task error")
    finally:
        p.close()


def main():
    tests = [test_basic_workflow_and_cache, test_graph_parameters_and_env,
             test_unicode_mode_and_manifest_corruption, test_shared_cache_and_dedup,
             test_input_race_and_cancellation, test_legacy_fast_path]
    for fn in tests:
        try:
            fn()
        except Exception as exc:
            import traceback; traceback.print_exc()
            failures.append(f"{fn.__name__}: {exc}")
    print(f"v425 task runner cross-platform: {passes} checks passed, {len(failures)} failures")
    if failures:
        for f in failures[:20]: print(" -", f)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
