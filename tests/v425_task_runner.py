#!/usr/bin/env python3
"""Comprehensive v4.25 task runner correctness, cache, security and multi-agent tests."""
from __future__ import annotations
import concurrent.futures, hashlib, json, os, pathlib, shutil, signal, statistics, subprocess, sys, tempfile, time

NIFT = os.environ.get("NIFT_BIN") or str(pathlib.Path(__file__).resolve().parents[1] / "nift")
IS_POSIX = os.name == "posix"
failures = []
passes = 0


def check(cond, msg):
    global passes
    if cond:
        passes += 1
    else:
        failures.append(msg)
        print("FAIL:", msg, flush=True)


class Project:
    def __init__(self, root=None):
        self.tmp = None
        if root is None:
            self.tmp = tempfile.TemporaryDirectory(prefix="nift-v425-task-")
            self.root = pathlib.Path(self.tmp.name)
        else:
            self.root = pathlib.Path(root).resolve()
        (self.root / ".nift").mkdir(parents=True, exist_ok=True)

    def close(self):
        if self.tmp:
            self.tmp.cleanup()

    def config(self, tasks, top=False, **extra):
        cfg = {"tasks": tasks}
        if not top:
            cfg = {"config": {"tasks": tasks, **extra}}
        elif extra:
            cfg.update(extra)
        (self.root / ".nift" / "config.json").write_text(json.dumps(cfg, indent=2) + "\n")

    def write(self, rel, text, mode=None):
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
        if mode is not None:
            os.chmod(p, mode)
        return p

    def read(self, rel):
        return (self.root / rel).read_text()

    def exists(self, rel):
        return (self.root / rel).exists()

    def run(self, args, env=None, timeout=30, check_rc=None):
        e = os.environ.copy()
        e["NIFT_BIN"] = NIFT
        if env:
            e.update(env)
        p = subprocess.run([NIFT, *args], cwd=self.root, env=e, text=True, capture_output=True, timeout=timeout)
        if check_rc is not None and p.returncode != check_rc:
            print("CMD FAILED", args, "rc", p.returncode, "\nOUT", p.stdout[-2000:], "\nERR", p.stderr[-2000:])
        return p

    def json_run(self, args, env=None, timeout=30, expect_rc=0):
        p = self.run(args, env=env, timeout=timeout)
        try:
            data = json.loads(p.stdout)
        except Exception:
            data = None
        check(p.returncode == expect_rc, f"{args}: rc {p.returncode} != {expect_rc}; stderr={p.stderr[-500:]} stdout={p.stdout[-500:]}")
        check(data is not None, f"{args}: stdout not JSON: {p.stdout[:500]} err={p.stderr[:500]}")
        return p, data or {}


def test_config_and_legacy():
    p = Project()
    try:
        # task-only init
        p0 = Project()
        r = p0.run(["init", "--tasks"])
        check(r.returncode == 0, f"init --tasks failed: {r.stderr}")
        check((p0.root / ".nift/config.json").exists(), "init --tasks missing config")
        check(not (p0.root / ".nift/tracked.json").exists(), "init --tasks must not create tracked registry")
        check(not (p0.root / "content").exists(), "init --tasks must not create content")
        gi = p0.read(".gitignore")
        for line in [".nift/.lock", ".nift/task-cache/", ".nift/tasks/"]:
            check(line in gi, f"init --tasks gitignore missing {line}")
        r = p0.run(["init", "--tasks"])
        check(r.returncode != 0, "second init --tasks should fail")
        r = p0.run(["run"])
        check(r.returncode == 0 and "no tasks configured" in r.stdout, f"empty task-only project list: {r.returncode} {r.stdout} {r.stderr}")
        p0.close()

        # invalid configs
        bad_cases = [
            ({"tasks": []}, "tasks must be an object"),
            ({"config": {"tasks": {"a": 5}}}, "task object"),
            ({"config": {"tasks": {"a": {}}}}, "exactly one"),
            ({"config": {"tasks": {"a": {"command": "echo x", "script": "x.f"}}}}, "exactly one"),
            ({"config": {"tasks": {"a": {"command": "echo x", "bogus": 1}}}}, "unknown key"),
            ({"config": {"tasks": {"a": {"command": "echo x", "dependsOn": ["missing"]}}}}, "unknown task"),
            ({"config": {"tasks": {"a": {"command": "echo x", "inputs": ["../x"]}}}}, "relative path"),
            ({"config": {"tasks": {"a": {"command": "echo x", "inputs": [".. /x"]}}}}, "relative path"),
            ({"config": {"tasks": {"a": {"command": "echo x", "outputs": ["out."]}}}}, "relative path"),
            ({"config": {"tasks": {"a": {"command": "echo x", "outputs": ["a:b"]}}}}, "relative path"),
            ({"config": {"tasks": {"a": {"command": "echo x", "inputs": ["/etc/passwd"]}}}}, "relative path"),
            ({"config": {"tasks": {"a": {"command": "echo x", "outputs": [".nift/config.json"]}}}}, "Nift or Git metadata"),
            ({"config": {"tasks": {"a": {"command": "echo x", "outputs": [".git/x"]}}}}, "Nift or Git metadata"),
            ({"config": {"tasks": {"a": {"command": "echo x", "cwd": "../"}}}}, "working directory"),
            ({"config": {"tasks": {"a": {"script": "../x.f"}}}}, "script"),
            ({"config": {"tasks": {"a": {"command": "echo x", "env": {"A=B": "x"}}}}}, "environment variable name"),
            ({"config": {"tasks": {"a": {"command": "echo x", "env": {"A": 1}}}}}, "must be a string"),
            ({"config": {"tasks": {"a": {"command": "echo x", "envInputs": ["A=B"]}}}}, "envInputs"),
            ({"config": {"tasks": {"a": {"command": "echo x", "args": [1]}}}}, "array of strings"),
            ({"config": {"tasks": {"a": {"command": "echo x", "resources": {"cpu": 0}}}}}, "resource 'cpu'"),
            ({"config": {"tasks": {"a": {"command": "echo x", "resources": {"memoryMb": -1}}}}}, "memoryMb"),
            ({"config": {"tasks": {"a": {"command": "echo x", "resources": {"wat": 1}}}}}, "unknown resource"),
            ({"config": {"tasks": {"a": {"command": "   \n"}}}}, "must contain a command"),
            ({"config": {"tasks": {"a": {"command": "echo x\u0000"}}}}, "NUL"),
            ({"config": {"tasks": {"a": {"command": "echo x"}}, "task-cache-max-bytes": -1}}, "task-cache-max-bytes"),
            ({"config": {"tasks": {"a": {"command": "echo x"}}, "task-workers": 5000}}, "task-workers"),
            ({"config": {"tasks": {"a": {"command": "echo x"}}, "task-memory-budget-mb": -1}}, "task-memory-budget-mb"),
        ]
        for i, (cfg, needle) in enumerate(bad_cases):
            (p.root / ".nift/config.json").write_text(json.dumps(cfg))
            r = p.run(["run", "a"] if "a" in cfg.get("config", {}).get("tasks", {}) else ["tasks"])
            check(r.returncode != 0, f"invalid config case {i} accepted")
            if needle not in ("tasks must be an object", "array of strings"):
                check(needle.lower() in (r.stderr + r.stdout).lower(), f"invalid config case {i} missing '{needle}': {r.stderr[:300]}")

        # both top-level and config tasks rejected
        (p.root / ".nift/config.json").write_text(json.dumps({"config": {"tasks": {"a": "echo x"}}, "tasks": {"b": "echo y"}}))
        r = p.run(["run", "a"])
        check(r.returncode != 0 and "not both" in r.stderr, "both tasks locations accepted")

        # shorthand and top-level tasks
        p.config({"hello": "printf 'hello\\n'", "args": "printf '[%s]\\n'", "complex": "printf '[%s]\\n' \"$@\"; true", "fail": "exit 7"}, top=True)
        r = p.run(["run", "hello"])
        check(r.returncode == 0 and r.stdout == "hello\n", f"shorthand task: {r.returncode} {r.stdout!r} {r.stderr!r}")
        r = p.run(["run", "args", "a b", "*c*", "$(echo nope)", "", "q\"x", "a;b"])
        check(r.returncode == 0 and r.stdout == "[a b]\n[*c*]\n[$(echo nope)]\n[]\n[q\"x]\n[a;b]\n", f"simple forwarding: {r.stdout!r}")
        r = p.run(["run", "complex", "x y", "*z*", "$(echo no)"])
        check(r.returncode == 0 and r.stdout == "[x y]\n[*z*]\n[$(echo no)]\n", f"complex forwarding: {r.stdout!r}")
        r = p.run(["run", "fail"])
        check(r.returncode == 7, f"exit code propagation: {r.returncode}")
        r = p.run(["tasks", "--json"])
        data = json.loads(r.stdout)
        check(len(data.get("tasks", [])) == 4, "tasks --json count")
        check(any(t["name"] == "hello" and t["command"].startswith("printf") for t in data["tasks"]), "tasks --json fields")
        r = p.run(["run", "nope"])
        check(r.returncode != 0 and "unknown task 'nope'" in r.stderr, "unknown task error")
    finally:
        p.close()


def test_graph_scheduling():
    p = Project()
    try:
        tasks = {
            "init": {"command": "printf init >> log"},
            "a": {"command": "printf a >> log", "dependsOn": ["init"]},
            "b": {"command": "printf b >> log", "dependsOn": ["init"]},
            "join": {"command": "printf j >> log", "dependsOn": ["a", "b"]},
            "sleep1": {"command": "sleep 0.35; printf 1 >> parlog"},
            "sleep2": {"command": "sleep 0.35; printf 2 >> parlog"},
            "fail": {"command": "exit 9"},
            "blocked": {"command": "printf blocked >> blocklog", "dependsOn": ["fail"]},
            "independent": {"command": "printf independent >> indlog"},
        }
        p.config(tasks)
        r = p.run(["run", "--roots", "join", "init"])
        log = p.read("log")
        check(r.returncode == 0, f"diamond failed: {r.stderr}")
        check(log.count("init") == 1 and log.count("a") == 1 and log.count("b") == 1 and log.count("j") == 1, f"diamond counts: {log}")
        check(log.index("init") < log.index("a") and log.index("init") < log.index("b") and log.index("j") == len(log) - 1, f"diamond order: {log}")
        p.close()
        p = Project()
        p.config(tasks)
        t0 = time.monotonic()
        r = p.run(["run", "--roots", "sleep1", "sleep2", "--jobs", "2"])
        dt = time.monotonic() - t0
        check(r.returncode == 0 and dt < 0.63, f"parallel scheduling too slow: {dt:.3f}s")
        p.close()
        p = Project(); p.config(tasks)
        t0 = time.monotonic(); r = p.run(["run", "--roots", "sleep1", "sleep2", "--jobs", "1"]); dt = time.monotonic() - t0
        check(r.returncode == 0 and dt >= 0.65, f"workers=1 not serialized: {dt:.3f}s")
        p.close()
        p = Project(); p.config(tasks)
        r = p.run(["run", "blocked"])
        check(r.returncode != 0 and not p.exists("blocklog"), "dependency failure should block dependent")
        r = p.run(["run", "--roots", "fail", "independent", "--jobs", "1"])
        check(r.returncode == 9 and not p.exists("indlog"), f"fail-fast should stop queued independent: rc={r.returncode} ind={p.exists('indlog')}")
        r = p.run(["run", "--roots", "fail", "independent", "--jobs", "1", "--keep-going"])
        check(r.returncode == 9 and p.exists("indlog"), f"keep-going should run independent: rc={r.returncode}")
        p.close()
        # cycle / unknown / duplicate
        p = Project()
        p.config({"a": {"command": "true", "dependsOn": ["b"]}, "b": {"command": "true", "dependsOn": ["c"]}, "c": {"command": "true", "dependsOn": ["a"]}})
        r = p.run(["run", "a"])
        check(r.returncode != 0 and "cycle" in r.stderr and "a -> b -> c -> a" in r.stderr, f"cycle message: {r.stderr}")
        p.config({"a": {"command": "true", "dependsOn": ["a"]}})
        r = p.run(["run", "a"]); check(r.returncode != 0 and "cycle" in r.stderr, "self cycle")
        p.config({"a": {"command": "true", "dependsOn": ["missing"]}})
        r = p.run(["run", "a"]); check(r.returncode != 0 and "unknown task 'missing'" in r.stderr, "unknown dependency")
        p.config({"a": {"command": "true", "dependsOn": ["b", "b"]}, "b": "printf b >> log"})
        r = p.run(["run", "a"]); check(r.returncode == 0 and p.read("log").count("b") == 1, "duplicate dependency executes once")
        p.config({"a": "true"})
        for bad in ["0", "-1", "abc", "5000"]:
            r = p.run(["run", "a", "--jobs", bad]); check(r.returncode != 0, f"invalid --jobs {bad} accepted")
        p.close()
        # resources: two cpu=4 tasks serialized under cpu-budget=4
        p = Project()
        p.config({"x": {"command": "sleep 0.25; printf x >> rlog", "resources": {"cpu": 4}}, "y": {"command": "sleep 0.25; printf y >> rlog", "resources": {"cpu": 4}}}, **{"task-cpu-budget": 4})
        t0 = time.monotonic(); r = p.run(["run", "--roots", "x", "y"]); dt = time.monotonic() - t0
        check(r.returncode == 0 and dt >= 0.48, f"cpu budget not enforced: {dt:.3f}s")
        p.close()
        p = Project()
        p.config({"x": {"command": "sleep 0.25", "resources": {"memoryMb": 100}}, "y": {"command": "sleep 0.25", "resources": {"memoryMb": 100}}}, **{"task-memory-budget-mb": 150})
        t0 = time.monotonic(); r = p.run(["run", "--roots", "x", "y"]); dt = time.monotonic() - t0
        check(r.returncode == 0 and dt >= 0.48, f"memory budget not enforced: {dt:.3f}s")
        p.close()
    finally:
        pass


def test_dry_run_explain_graph():
    p = Project()
    try:
        p.config({
            "build": {"command": "mkdir -p out && printf built > out/a", "inputs": ["src/*"], "outputs": ["out/a"], "cache": True},
            "test": {"command": "cat out/a > test.log", "dependsOn": ["build"], "inputs": ["out/a"], "outputs": ["test.log"], "cache": True},
        })
        p.write("src/in", "x")
        r, d = p.json_run(["tasks", "--json"])
        check(len(d["tasks"]) == 2, "tasks json count")
        r, d = p.json_run(["tasks", "--json", "--graph"])
        check(any(t["name"] == "test" and t["dependsOn"] == ["build"] for t in d["tasks"]), "tasks graph json")
        r = p.run(["run", "--graph", "test"])
        check(r.returncode == 0 and "test" in r.stdout and "build" in r.stdout, f"run --graph: {r.stdout}{r.stderr}")
        r, d = p.json_run(["run", "test", "--dry-run", "--json"])
        check(not p.exists("out/a") and not p.exists("test.log"), "dry-run mutated outputs")
        check(not p.exists(".nift/task-cache") and not p.exists(".nift/tasks"), "dry-run created task state/cache")
        tasks = d.get("tasks", [])
        check(len(tasks) == 2 and all(t["status"] in ("cache-miss", "would-restore") and t["action"] in ("execute", "restore") for t in tasks), f"dry-run report: {d}")
        r = p.run(["run", "test", "--dry-run", "--explain"])
        check(r.returncode == 0 and "task build:" in r.stderr, f"explain missing: {r.stderr}")
        # actually run then dry run shows up-to-date; explain text
        r, d = p.json_run(["run", "test", "--json"])
        check(p.exists("out/a") and p.exists("test.log"), "run did not create outputs")
        r, d = p.json_run(["run", "test", "--dry-run", "--json"])
        check(all(t["status"] == "up-to-date" for t in d["tasks"]), f"dry-run after run: {d}")
        r = p.run(["run", "test", "--dry-run", "--force", "--json"])
        d = json.loads(r.stdout)
        check(all(t["action"] == "execute" and t["status"] == "cache-miss" for t in d["tasks"]), f"dry-run force: {d}")
        # corrupt input -> dry-run explains reason without mutating
        p.write("src/in", "y")
        r, d = p.json_run(["run", "test", "--dry-run", "--json"])
        reasons = [x["type"] for t in d["tasks"] for x in t.get("reasons", [])]
        check("input-changed" in reasons, f"dry-run missing input-changed: {d}")
    finally:
        p.close()


def run_cache_tests():
    # core cache semantics
    p = Project()
    try:
        p.config({
            "gen": {
                "command": "mkdir -p out && cat src.txt > out/data.txt && printf tool > out/tool && chmod 755 out/tool && ln -sf data.txt out/link",
                "inputs": ["src.txt"], "outputs": ["out/data.txt", "out/tool", "out/link", "out"], "cache": True,
            },
        })
        p.write("src.txt", "A")
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") == "executed" and d.get("cacheable") is True, f"first gen: {d}")
        check(p.read("out/data.txt") == "A", "gen output")
        check((os.stat(p.root / "out/tool").st_mode & 0o777) == 0o755, "executable mode preserved")
        check((p.root / "out/link").is_symlink() and os.readlink(p.root / "out/link") == "data.txt", "symlink output")
        # second is incremental skip
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") == "up-to-date" and d.get("source") == "incremental-state", f"second gen skip: {d}")
        # delete outputs (except remove dir entirely), restore from cache
        shutil.rmtree(p.root / "out")
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") == "cache-hit" and d.get("source") == "project-cache" and d.get("action") == "restore", f"restore gen: {d}")
        check(p.read("out/data.txt") == "A" and (os.stat(p.root / "out/tool").st_mode & 0o777) == 0o755, "restore content/mode")
        check((p.root / "out/link").is_symlink() and os.readlink(p.root / "out/link") == "data.txt", "restore symlink")
        # modify restored output; must restore cached version
        p.write("out/data.txt", "MUTATED")
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out/data.txt") == "A", f"modified output restore: {d} {p.read('out/data.txt')}")
        # A -> B -> A
        p.write("src.txt", "B")
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") == "executed" and p.read("out/data.txt") == "B", f"A->B execute: {d}")
        p.write("src.txt", "A")
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out/data.txt") == "A", f"B->A restore: {d} {p.read('out/data.txt')}")
        # timestamp-only change does not miss
        os.utime(p.root / "src.txt", (time.time() + 100, time.time() + 100))
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") in ("up-to-date", "cache-hit"), f"timestamp-only should hit: {d}")
        # force executes
        r, d = p.json_run(["run", "gen", "--force", "--json"])
        check(d.get("status") == "executed" and d.get("action") == "execute", f"force: {d}")
        # no-cache runs and leaves cache untouched? with new input state still no manifest
        p.write("src.txt", "C")
        r, d = p.json_run(["run", "gen", "--no-cache", "--json"])
        check(d.get("status") == "executed" and p.read("out/data.txt") == "C", f"no-cache run: {d}")
        # cache should not have C key; running again with cache should execute or up-to-date state
        r, d = p.json_run(["run", "gen", "--json"])
        check(d.get("status") in ("up-to-date", "executed"), f"post no-cache: {d}")
        # outputless task cache
        p.config({"check": {"command": "printf checked >> checks", "cache": True}})
        r, d = p.json_run(["run", "check", "--json"])
        check(d.get("status") == "executed" and p.read("checks") == "checked", f"outputless execute: {d}")
        r, d = p.json_run(["run", "check", "--json"])
        check(d.get("status") == "up-to-date" and p.read("checks") == "checked", f"outputless skip: {d}")
        # remove state file to force cache restore for outputless
        for f in (p.root / ".nift/tasks/state").glob("*.json"):
            f.unlink()
        r, d = p.json_run(["run", "check", "--json"])
        check(d.get("status") == "cache-hit" and d.get("artifacts_restored") == 0, f"outputless cache hit: {d}")
        # failed task not cached
        p.config({"bad": {"command": "printf bad >> badrun; exit 4", "cache": True}})
        r, d = p.json_run(["run", "bad", "--json"], expect_rc=4)
        check(d.get("status") == "failed" and d.get("exit_code") == 4 and p.read("badrun") == "bad", f"failed task report: {d}")
        r, d = p.json_run(["run", "bad", "--json"], expect_rc=4)
        check(p.read("badrun") == "badbad", f"failed task should execute again: {p.read('badrun')}")
    finally:
        p.close()

    # entries: arguments/env/envInputs/input changes/toolchain/script/deps/stale/symlink safety
    p = Project()
    try:
        p.config({
            "a": {"command": "printf '%s|%s|%s' \"$@\" \"$FOO\" \"$BAR\" > out.txt", "args": ["x"], "env": {"FOO": "one"}, "envInputs": ["BAR"], "inputs": ["in.txt"], "outputs": ["out.txt"], "cache": True},
            "script": {"script": "scripts/s.f", "inputs": ["scripts/s.f"], "cache": True},
            "dep": {"command": "printf dep > d.out", "outputs": ["d.out"], "cache": True},
            "user": {"command": "cat d.out > u.out", "dependsOn": ["dep"], "inputs": ["d.out"], "outputs": ["u.out"], "cache": True},
            "tool": {"command": "printf tool > t.out", "toolchain": ["cat tool-version"], "inputs": ["in.txt"], "outputs": ["t.out"], "cache": True},
        })
        p.write("in.txt", "i")
        p.write("tool-version", "1")
        p.write("scripts/s.f", 'print("script-ok")\n')
        r, d = p.json_run(["run", "a", "--json"], env={"BAR": "two"})
        check(r.returncode == 0 and p.read("out.txt") == "x|one|two", f"args/env task output: {p.read('out.txt') if p.exists('out.txt') else 'missing'} {d}")
        r, d = p.json_run(["run", "a", "--json"], env={"BAR": "two"})
        check(d.get("status") == "up-to-date", f"env same should skip: {d}")
        r, d = p.json_run(["run", "a", "--json"], env={"BAR": "changed"})
        check(d.get("status") == "executed" and p.read("out.txt") == "x|one|changed", f"envInput change: {d}")
        # argument change
        p.config({**json.loads((p.root/'.nift/config.json').read_text())["config"]["tasks"], "a": {"command": "printf '%s|%s|%s' \"$@\" \"$FOO\" \"$BAR\" > out.txt", "args": ["y"], "env": {"FOO": "one"}, "envInputs": ["BAR"], "inputs": ["in.txt"], "outputs": ["out.txt"], "cache": True}})
        r, d = p.json_run(["run", "a", "--json"], env={"BAR": "changed"})
        check(d.get("status") == "executed" and p.read("out.txt") == "y|one|changed", f"args change: {d}")
        # script task (outputless cache)
        r, d = p.json_run(["run", "script", "--json"])
        check(r.returncode == 0 and "script-ok" in d.get("stdout", ""), f"script task: {r.stdout} {r.stderr} {d}")
        r, d = p.json_run(["run", "script", "--json"])
        check(d.get("status") == "up-to-date", f"script skip: {d}")
        p.write("scripts/s.f", 'print("script-ok")\nprint("v2")\n')
        r, d = p.json_run(["run", "script", "--json"])
        check(d.get("status") == "executed" and "v2" in d.get("stdout", ""), f"script content change: {d}")
        # dependency result change triggers dependent miss
        r, d = p.json_run(["run", "user", "--json"])
        check(r.returncode == 0 and p.read("u.out") == "dep", f"dep user: {d}")
        p.config({**json.loads((p.root/'.nift/config.json').read_text())["config"]["tasks"], "dep": {"command": "printf dep2 > d.out", "outputs": ["d.out"], "cache": True}})
        r, d = p.json_run(["run", "user", "--json"])
        check(d.get("status") == "ok" or r.returncode == 0, "user chain")
        tasks = d.get("tasks", [d]) if isinstance(d, dict) else []
        check(any(t.get("task") == "user" and t.get("status") == "executed" for t in tasks), f"dependent should re-execute on dependency change: {d}")
        check(p.read("u.out") == "dep2", "dependent output updated")
        # toolchain change invalidates
        r, d = p.json_run(["run", "tool", "--json"])
        check(d.get("status") == "executed", f"tool first: {d}")
        p.write("tool-version", "2")
        r, d = p.json_run(["run", "tool", "--json"])
        check(d.get("status") == "executed", f"toolchain change should miss: {d}")
        reasons = [x["type"] for x in d.get("reasons", [])]
        check("toolchain-changed" in reasons, f"toolchain reason missing: {reasons}")
    finally:
        p.close()

    # stale outputs removal via cached result restoration
    p = Project()
    try:
        cmd = "mkdir -p out && printf fixed > out/fixed && if grep -q '^1$' flag; then printf extra > out/extra; fi"
        p.config({"t": {"command": cmd, "inputs": ["flag"], "outputs": ["out/**"], "cache": True}})
        p.write("flag", "2")
        r, d = p.json_run(["run", "t", "--json"])
        check(r.returncode == 0 and p.exists("out/fixed") and not p.exists("out/extra"), "stale cache setup")
        # switch to flag=1 creating extra
        p.write("flag", "1")
        r, d = p.json_run(["run", "t", "--json"])
        check(r.returncode == 0 and p.exists("out/extra"), "stale setup flag1")
        # switch back to flag=2: cache hit must remove stale extra
        p.write("flag", "2")
        r, d = p.json_run(["run", "t", "--json"])
        check(d.get("status") == "cache-hit", f"expected cache-hit for flag2: {d}")
        check(r.returncode == 0 and not p.exists("out/extra") and p.exists("out/fixed"), f"stale output not removed on restore: {list((p.root/'out').glob('*')) if p.exists('out') else []}")
    finally:
        p.close()

    # missing literal output and outputless cache semantics
    p = Project()
    try:
        p.config({"missing": {"command": "true", "outputs": ["nope.txt"], "cache": True}})
        r, d = p.json_run(["run", "missing", "--json"], expect_rc=1)
        check(d.get("status") == "failed" and "does not exist" in d.get("error", ""), f"missing output failure: {d}")
        check(not p.exists(".nift/task-cache/v1/objects") or not list((p.root/".nift/task-cache/v1/objects").rglob("*")), "missing output should not publish object")
    finally:
        p.close()


def test_cache_corruption_security():
    p = Project()
    try:
        p.config({"t": {"command": "mkdir -p out && printf content > out/a && printf content2 > out/b", "inputs": ["in"], "outputs": ["out/a", "out/b"], "cache": True}})
        p.write("in", "1")
        r, d = p.json_run(["run", "t", "--json"])
        cache = p.root / ".nift/task-cache"
        entries = list((cache / "v1").rglob("*.json"))
        entries = [x for x in entries if "entries" in x.parts]
        check(len(entries) == 1, f"expected one entry, got {entries}")
        entry = entries[0]
        objdir = cache / "v1/objects"
        objs = [x for x in objdir.rglob("*") if x.is_file()]
        check(len(objs) >= 2, "expected objects")
        # verify ok
        r, st = p.json_run(["cache", "verify", "--json"])
        check(r.returncode == 0 and st.get("ok") is True, f"cache verify: {st}")
        # corrupt one object; restore should fail integrity and fall back to execute, not trust corrupted
        target = objs[0]
        original = target.read_bytes()
        target.write_bytes(b"corrupt")
        shutil.rmtree(p.root / "out")
        r, d = p.json_run(["run", "t", "--json"])
        check(r.returncode == 0 and p.read("out/a") == "content" and p.read("out/b") == "content2", f"corrupt cache fallback: {r.returncode} {d}")
        reasons = [x.get("type") for x in d.get("reasons", [])]
        check("cache-corrupt" in reasons, f"corrupt cache reason missing: {reasons}")
        r, st = p.json_run(["cache", "verify", "--json"], expect_rc=0)
        check(st.get("ok") is True, f"publish should repair corrupt object: {st}")
        # corrupt manifest JSON -> fallback and invalidated/rewritten
        entry.write_text("{not json")
        shutil.rmtree(p.root / "out")
        r, d = p.json_run(["run", "t", "--json"])
        check(r.returncode == 0 and p.read("out/a") == "content", f"corrupt manifest fallback: {d}")
        check(any(x.get("type") == "cache-corrupt" for x in d.get("reasons", [])), f"corrupt manifest reason: {d}")
        # malicious manifest path traversal must not write outside or delete; invalid manifest => fallback
        entry = [x for x in (cache / "v1").rglob("*.json") if "entries" in x.parts][0]
        man = json.loads(entry.read_text())
        # choose a file entry and replace path
        for out in man["outputs"]:
            if out["type"] == "file":
                out["path"] = "../escaped.txt"
                break
        entry.write_text(json.dumps(man))
        shutil.rmtree(p.root / "out")
        outside = p.root.parent / "escaped.txt"
        if outside.exists(): outside.unlink()
        r, d = p.json_run(["run", "t", "--json"])
        check(not outside.exists(), "malicious manifest wrote outside project")
        check(p.read("out/a") == "content", "fallback after malicious manifest outputs")
        # missing declared literal output manifest invalid
        entry = [x for x in (cache / "v1").rglob("*.json") if "entries" in x.parts][0]
        man = json.loads(entry.read_text())
        man["outputs"] = [o for o in man["outputs"] if not (o["type"] == "file" and o["path"].endswith("a"))]
        man["outputless"] = False
        entry.write_text(json.dumps(man))
        shutil.rmtree(p.root / "out")
        r, d = p.json_run(["run", "t", "--json"])
        check(r.returncode == 0 and p.read("out/a") == "content", "missing declared output cache must not hit")
        check(d.get("status") == "executed", f"missing literal output manifest should execute: {d}")
        # verify cache status/prune/clean
        r, st = p.json_run(["cache", "status", "--json"])
        check(st.get("entries", 0) >= 1, f"cache status: {st}")
        r, pr = p.json_run(["cache", "prune", "--max-bytes=1", "--json"])
        check(pr.get("removed_entries", 0) >= 1 and pr.get("removed_objects", 0) >= 1, f"prune did not evict: {pr}")
        r, st = p.json_run(["cache", "status", "--json"])
        check(st.get("entries", 1) == 0 and st.get("objects", 1) == 0, f"cache not empty after prune: {st}")
        r, cl = p.json_run(["cache", "clean", "--json"])
        check(cl.get("cleaned") is True, "cache clean")
    finally:
        p.close()


def test_shared_worktrees_and_dedup():
    # Shared cache across two project roots (simulating worktrees) and portable false isolation
    base = tempfile.TemporaryDirectory(prefix="nift-v425-shared-")
    shared = pathlib.Path(base.name) / "shared-cache"
    try:
        def mk(root, portable=True, cmd="printf shared > out.txt", cache_dir=None, namespace="shared-ns"):
            p = Project(root)
            extra = {"task-cache-dir": str(shared) if cache_dir is None else cache_dir}
            if namespace is not None:
                extra["task-cache-namespace"] = namespace
            p.config({"t": {"command": cmd, "inputs": ["in.txt"], "outputs": ["out.txt"], "cache": True, "portable": portable, "args": []}}, **extra)
            p.write("in.txt", "same")
            return p
        a = mk(pathlib.Path(base.name) / "wtA")
        b = mk(pathlib.Path(base.name) / "wtB")
        # Without an explicit shared namespace, unrelated projects are isolated
        # even when they point at the same shared cache directory.
        iso_a = mk(pathlib.Path(base.name) / "isoA", namespace=None)
        iso_b = mk(pathlib.Path(base.name) / "isoB", namespace=None)
        r, da = iso_a.json_run(["run", "t", "--json"])
        check(da.get("status") == "executed", f"unrelated project A isolated: {da}")
        r, db = iso_b.json_run(["run", "t", "--json"])
        check(db.get("status") == "executed", f"unrelated project B shared without namespace: {db}")
        r, d = a.json_run(["run", "t", "--json"])
        check(d.get("status") == "executed", f"wtA run: {d}")
        r, d = b.json_run(["run", "t", "--json"])
        check(d.get("status") == "cache-hit" and d.get("source") == "shared-local", f"portable task not shared across worktrees: {d}")
        check(b.read("out.txt") == "shared", "shared restore output")
        # mutate restored artifact; shared cache object must stay intact
        b.write("out.txt", "mutated")
        r, d = b.json_run(["run", "t", "--json"])
        check(d.get("status") == "cache-hit" and b.read("out.txt") == "shared", f"restored output mutation corrupted cache or not restored: {d} {b.read('out.txt') if b.exists('out.txt') else ''}")
        # portable false must not share
        c = mk(pathlib.Path(base.name) / "wtC", portable=False)
        r, d = c.json_run(["run", "t", "--json"])
        check(d.get("status") == "executed", f"portable:false task should not share: {d}")
        # in-flight dedup: 3 concurrent processes same task
        p = Project(pathlib.Path(base.name) / "dedup")
        p.config({"slow": {"command": "printf x >> runs && sleep 1.0 && mkdir -p out && printf done > out/result", "inputs": ["in"], "outputs": ["out/result"], "cache": True}}, **{"task-cache-dir": str(shared)})
        p.write("in", "z")
        def run_one(_):
            return p.run(["run", "slow", "--json"], timeout=20)
        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as ex:
            results = list(ex.map(run_one, range(3)))
        rc_ok = all(x.returncode == 0 for x in results)
        data = []
        for x in results:
            try: data.append(json.loads(x.stdout))
            except Exception: pass
        check(rc_ok and len(data) == 3, f"concurrent dedup failed rc={[x.returncode for x in results]} errs={[x.stderr[:200] for x in results]}")
        check(p.read("runs") == "x", f"in-flight dedup executed more than once: {p.read('runs') if p.exists('runs') else 'none'}")
        statuses = sorted(d.get("status") for d in data)
        check(statuses == ["cache-hit", "cache-hit", "executed"], f"dedup statuses: {statuses} {data}")
        check(all(p.read("out/result") == "done" for _ in [0]), "dedup restore output")
        # Higher concurrency in one worktree: restore staging must not collide.
        p.config({"many": {"command": "printf x >> manyruns && sleep 0.5 && printf done > many.out",
                           "inputs": ["in"], "outputs": ["many.out"], "cache": True}},
                 **{"task-cache-dir": str(shared)})
        def run_many(_):
            return p.run(["run", "many", "--json"], timeout=20)

        with concurrent.futures.ThreadPoolExecutor(max_workers=12) as ex:
            many_results = list(ex.map(run_many, range(12)))
        many_data = []
        for x in many_results:
            try:
                many_data.append(json.loads(x.stdout))
            except Exception:
                pass
        check(all(x.returncode == 0 for x in many_results) and len(many_data) == 12,
              f"12-way dedup rc/data: {[x.returncode for x in many_results]}")
        check(p.exists("manyruns") and p.read("manyruns") == "x",
              f"12-way dedup executed more than once: {p.read('manyruns') if p.exists('manyruns') else 'none'}")
        many_statuses = sorted(d.get("status") for d in many_data)
        check(many_statuses.count("executed") == 1 and many_statuses.count("cache-hit") == 11,
              f"12-way dedup statuses: {many_statuses}")
        # concurrent different tasks both run
        p.config({"one": {"command": "sleep 0.7; printf one >> diff", "cache": True}, "two": {"command": "sleep 0.7; printf two >> diff", "cache": True}}, **{"task-cache-dir": str(shared)})
        t0 = time.monotonic()
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as ex:
            f1 = ex.submit(p.run, ["run", "one", "--json"], None, 20)
            f2 = ex.submit(p.run, ["run", "two", "--json"], None, 20)
            r1, r2 = f1.result(), f2.result()
        dt = time.monotonic() - t0
        check(r1.returncode == 0 and r2.returncode == 0 and dt < 1.3, f"different concurrent tasks: {dt:.2f}s")
        # failure propagation among concurrent equivalent tasks
        p.config({"f": {"command": "printf f >> fruns; sleep 0.6; exit 11", "cache": True, "inputs": ["finput"]}}, **{"task-cache-dir": str(shared)})
        p.write("finput", "1")
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as ex:
            fa = ex.submit(p.run, ["run", "f", "--json"], None, 20)
            time.sleep(0.1)
            fb = ex.submit(p.run, ["run", "f", "--json"], None, 20)
            ra, rb = fa.result(), fb.result()
        check(ra.returncode == 11 and rb.returncode != 0, f"failure propagation rc: {ra.returncode}/{rb.returncode}")
        check(p.read("fruns") == "f", f"failed dedup should execute once: {p.read('fruns')}")
        try:
            jb = json.loads(rb.stdout)
            check(any(x.get("type") == "in-flight-failed" for x in jb.get("reasons", [])), f"waiter missing in-flight-failed reason: {jb}")
        except Exception: pass
    finally:
        base.cleanup()


def test_cache_management_and_leaks():
    p = Project()
    try:
        # multiple tasks to test LRU prunes all and GCs objects, no unrelated removal
        tasks = {}
        for i in range(4):
            tasks[f"t{i}"] = {"command": f"printf data{i} > o{i}.txt", "outputs": [f"o{i}.txt"], "cache": True}
        p.config(tasks)
        for i in range(4):
            p.json_run(["run", f"t{i}", "--json"])
            time.sleep(0.02)
        cache = p.root / ".nift/task-cache"
        r, st = p.json_run(["cache", "status", "--json"])
        check(st["entries"] == 4 and st["objects"] == 4, f"status before prune: {st}")
        check(st["object_bytes"] >= 8, f"object bytes: {st}")
        # prune max bytes: keep roughly half? limit larger than 1 entry but less than all
        total = st["object_bytes"] + st["entry_bytes"]
        r, pr = p.json_run(["cache", "prune", f"--max-bytes={total // 2}", "--json"])
        check(pr["removed_entries"] >= 2 and pr["removed_objects"] >= 2, f"prune LRU expected >=2: {pr}")
        r, st2 = p.json_run(["cache", "status", "--json"])
        check(st2["object_bytes"] + st2["entry_bytes"] <= total // 2 + 200, f"prune limit not respected: {st2} limit={total//2}")
        check(st2["entries"] == 4 - pr["removed_entries"], "entry count mismatch after prune")
        # clean only current namespace (other namespace stays)
        store = p.root / ".nift/shared2"
        p.config({"t": {"command": "printf x > x.txt", "outputs": ["x.txt"], "cache": True}}, **{"task-cache-dir": str(store), "task-cache-namespace": "nsA"})
        p.json_run(["run", "t", "--json"])
        p.config({"t": {"command": "printf y > y.txt", "outputs": ["y.txt"], "cache": True}}, **{"task-cache-dir": str(store), "task-cache-namespace": "nsB"})
        p.json_run(["run", "t", "--json"])
        # cache clean uses current config (nsB) should leave nsA entries and shared objects
        p.config({"t": {"command": "printf y > y.txt", "outputs": ["y.txt"], "cache": True}}, **{"task-cache-dir": str(store), "task-cache-namespace": "nsB"})
        r, cl = p.json_run(["cache", "clean", "--json"])
        entries_after = list((store / "v1").glob("ns-*/entries/**/*.json"))
        check(len(entries_after) == 1, f"namespace clean removed other namespace: {entries_after}")
        r, cl = p.json_run(["cache", "clean", "--all-namespaces", "--json"])
        check(not (store / "v1/objects").exists() or not list((store / "v1/objects").rglob("*")), "all-namespaces clean left objects")
        # cache dir traversal / namespace validation
        p.config({"t": "true"}, **{"task-cache-dir": str(store), "task-cache-namespace": "../evil"})
        r = p.run(["run", "t"])
        check(r.returncode == 0 or "namespace" in r.stderr, "namespace test") # namespace gets hashed now? check later
        # prune doesn't remove unrelated file outside cache
        keep = p.root / "keep.txt"; keep.write_text("keep")
        p.json_run(["cache", "prune", "--max-bytes=0", "--json"])
        check(keep.read_text() == "keep", "prune touched unrelated file")
    finally:
        p.close()


def test_cancellation():
    p = Project()
    try:
        p.config({"long": {"command": "printf start > started; sleep 30 & echo $! > sleeppid; wait $!; printf done > done.txt", "outputs": ["done.txt"], "cache": True}})
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "long"], cwd=p.root, env=e, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        for _ in range(100):
            if p.exists("started") and p.exists("sleeppid"): break
            time.sleep(0.05)
        check(p.exists("started"), "long task did not start")
        time.sleep(0.2)
        sleep_pid = int(p.read("sleeppid").strip())
        proc.send_signal(signal.SIGINT)
        try:
            out, err = proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill(); proc.communicate()
            check(False, "cancelled task did not exit")
            return
        check(proc.returncode == 130, f"cancel exit code expected 130, got {proc.returncode}")
        check(not p.exists("done.txt"), "cancelled task output was published")
        # no cache manifest for cancelled task
        entries = [x for x in (p.root / ".nift").rglob("*.json") if "entries" in x.parts]
        check(not entries, f"cancelled task cached manifest: {entries}")
        # child sleep should be gone
        gone = False
        for _ in range(20):
            try:
                os.kill(sleep_pid, 0)
            except ProcessLookupError:
                gone = True
                break
            time.sleep(0.05)
        check(gone, f"orphan child sleep remains: pid {sleep_pid}")
        # next run should execute cleanly
        p.config({"long": {"command": "printf quick > done.txt", "outputs": ["done.txt"], "cache": True}})
        r, d = p.json_run(["run", "long", "--json"])
        check(r.returncode == 0 and p.read("done.txt") == "quick", f"post-cancel run: {d}")
    finally:
        p.close()


def test_website_isolation():
    """Ordinary website builds must not touch task runner state when tasks are present."""
    p = Project()
    try:
        p.write("content/index.html", "hello\n")
        p.write("templates/page.html", "@content\n")
        (p.root / ".nift/tracked.json").write_text(json.dumps({"tracked": [{"name": "/", "title": "Home", "template": "templates/page.html"}]}))
        p.config({"never": {"command": "exit 99", "cache": True, "inputs": ["src/**"], "outputs": ["out/**"]}}, **{"task-cache-dir": "shared-cache", "task-workers": 2})
        r = p.run(["build", "--all"])
        check(r.returncode == 0 and p.read("public/index.html").strip() == "hello", f"website build with tasks failed: {r.stderr}")
        check(not (p.root / ".nift/task-cache").exists(), "website build created project task cache")
        check(not (p.root / "shared-cache").exists(), "website build created shared task cache")
        check(not (p.root / ".nift/tasks").exists(), "website build created task state")
    finally:
        p.close()



def test_more_cache_security_and_params():
    p = Project()
    try:
        # Unicode and nested long paths, parameterized tasks, transitive interruption reuse
        p.config({
            "p": {"command": "mkdir -p \"dir space\" && printf '%s' \"$*\" > \"dir space/out-é.txt\"", "args": ["fixed"], "inputs": ["src/**"], "outputs": ["dir space/out-é.txt"], "cache": True},
            "walk": {"command": "find src -type f -print > files.list && wc -c < files.list > count.txt", "inputs": ["src/**"], "outputs": ["files.list", "count.txt"], "cache": True},
        })
        p.write("src/é.txt", "one")
        p.write("src/deep/" + "a"*120 + "/f.txt", "two")
        r, d = p.json_run(["run", "p", "--json"])
        check(r.returncode == 0 and p.read("dir space/out-é.txt") == "fixed", f"unicode output: {d} {r.stderr}")
        r, d = p.json_run(["run", "p", "--json"])
        check(d.get("status") == "up-to-date", f"unicode skip: {d}")
        r, d = p.json_run(["run", "p", "--json", "--", "changed"])
        check(r.returncode == 0 and p.read("dir space/out-é.txt") == "fixed changed", f"parameterized forwarded arg: {d} {r.stderr}")
        r, d = p.json_run(["run", "p", "--json"])
        check(d.get("status") in ("cache-hit", "up-to-date"), f"param cache current: {d}")
        # ** inputs must ignore .nift task cache/state so cache does not self-invalidate
        r, d = p.json_run(["run", "walk", "--json"])
        check(r.returncode == 0, f"walk first: {d}")
        # create task state/cache writes elsewhere; walk's inputs only src so unaffected
        r, d = p.json_run(["run", "walk", "--json"])
        check(d.get("status") == "up-to-date", f"walk skip: {d}")
        p.write("src/new.txt", "three")
        r, d = p.json_run(["run", "walk", "--json"])
        check(d.get("status") == "executed" and "new.txt" in p.read("files.list"), f"walk new input: {d}")
        # explicitly polluted .nift should not match ** inputs
        p.write(".nift/should-not-count.txt", "secret")
        p.write("**", "bad") if False else None
        p.config({
            "wild": {"command": "printf ok > wild.out", "inputs": ["**/*.txt"], "outputs": ["wild.out"], "cache": True},
        })
        r, d = p.json_run(["run", "wild", "--json"])
        check(r.returncode == 0, f"wild **: {d}")
        # changing .nift file must NOT invalidate **/*.txt
        p.write(".nift/extra.txt", "more")
        r, d = p.json_run(["run", "wild", "--json"])
        check(d.get("status") == "up-to-date", f"private .nift input polluted wildcard cache key: {d}")
    finally:
        p.close()

    # interrupted graph: keep completed work, recover after fixing failure
    p = Project()
    try:
        p.config({
            "ok": {"command": "printf ok >> okruns; printf ok > ok.out", "outputs": ["ok.out"], "cache": True},
            "bad": {"command": "printf bad >> badruns; test -f fixflag", "dependsOn": ["ok"], "cache": True},
            "after": {"command": "printf after >> afterruns; test -f fixflag", "dependsOn": ["bad"], "cache": True},
        })
        r, d = p.json_run(["run", "after", "--json"], expect_rc=1)
        check(p.read("okruns") == "ok" and p.read("badruns") == "bad" and not p.exists("afterruns"), f"partial graph first run: {r.returncode} {d}")
        check(any(t.get("task") == "after" and t.get("status") == "blocked" for t in d.get("tasks", [])), f"blocked report: {d}")
        p.write("fixflag", "1")
        r, d = p.json_run(["run", "after", "--json"])
        check(r.returncode == 0 and p.read("okruns") == "ok" and p.read("badruns") == "badbad" and p.read("afterruns") == "after", f"recovery: okruns={p.read('okruns') if p.exists('okruns') else ''} badruns={p.read('badruns') if p.exists('badruns') else ''} after={p.exists('afterruns')} {d}")
        # failed state removed: bad should rerun, ok reused
    finally:
        p.close()

    # symlink ancestor / manifest schema / duplicate / malformed
    p = Project()
    try:
        p.write("outside/keep.txt", "keep")
        (p.root / "out").symlink_to(p.root / "outside", target_is_directory=True)
        p.config({"t": {"command": "printf x > out/x", "outputs": ["out/x", "out/x2"], "cache": True}})
        r, d = p.json_run(["run", "t", "--json"])
        check(r.returncode == 0 and d.get("status") == "executed", f"symlink ancestor task: {d}")
        check(not list((p.root/".nift/task-cache").rglob("*.json")) if (p.root/".nift/task-cache").exists() else True, "symlink output should not be cached")
        # restore through symlink ancestor even with valid manifest must be refused/fallback
        p.config({"s": {"command": "printf hi > safe.txt", "outputs": ["safe.txt"], "cache": True}})
        r, d = p.json_run(["run", "s", "--json"])
        check(d.get("status") == "executed", "safe first")
        entry = [x for x in (p.root/".nift/task-cache/v1").rglob("*.json") if "entries" in x.parts][0]
        man = json.loads(entry.read_text())
        # change output path to out/evil and clear safe output so key? manifest key still same but path validation rejects
        man["outputs"][0]["path"] = "out/evil"
        entry.write_text(json.dumps(man))
        (p.root / "safe.txt").unlink()
        r, d = p.json_run(["run", "s", "--json"])
        check(r.returncode == 0 and p.read("safe.txt") == "hi" and not (p.root/"outside/evil").exists(), f"symlink restore should fallback safely: {d}")
        # manifest schema mismatch
        p.config({"m": {"command": "printf m > m.txt", "outputs": ["m.txt"], "cache": True}})
        p.json_run(["run", "m", "--json"])
        entry = next(x for x in (p.root/".nift/task-cache/v1").rglob("*.json") if "entries" in x.parts and json.loads(x.read_text()).get("task") == "m")
        man = json.loads(entry.read_text()); man["schema"] = 999; entry.write_text(json.dumps(man))
        (p.root / "m.txt").unlink()
        r, d = p.json_run(["run", "m", "--json"])
        check(r.returncode == 0 and p.read("m.txt") == "m" and d.get("status") == "executed", f"schema mismatch fallback: {d}")
        # verify detects malformed manifest
        entry = next(x for x in (p.root/".nift/task-cache/v1").rglob("*.json") if "entries" in x.parts and json.loads(x.read_text()).get("task") == "m")
        entry.write_text("not json")
        r, st = p.json_run(["cache", "verify", "--json"], expect_rc=1)
        check(r.returncode == 1 and st.get("ok") is False, f"verify should detect malformed manifest: {st}")
    finally:
        p.close()


def test_git_worktrees_and_concurrent_maintenance():
    if shutil.which("git") is None:
        return
    base = tempfile.TemporaryDirectory(prefix="nift-v425-worktrees-")
    try:
        root = pathlib.Path(base.name)
        shared = root / "shared-cache"
        repo = root / "repo"
        repo.mkdir()
        env = os.environ.copy(); env.update({"GIT_AUTHOR_NAME":"t","GIT_AUTHOR_EMAIL":"t@t","GIT_COMMITTER_NAME":"t","GIT_COMMITTER_EMAIL":"t@t"})
        subprocess.run(["git", "init", "-q"], cwd=repo, env=env, check=True)
        (repo / ".nift").mkdir()
        (repo / ".nift/config.json").write_text(json.dumps({"config":{"tasks":{"wt":{"command":"printf wt > out.txt","inputs":["in"],"outputs":["out.txt"],"cache":True,"portable":True}}}}))
        (repo / "in").write_text("1")
        subprocess.run(["git", "add", "."], cwd=repo, env=env, check=True)
        subprocess.run(["git", "commit", "-qm", "init"], cwd=repo, env=env, check=True)
        wt = root / "wt2"
        subprocess.run(["git", "worktree", "add", "-q", str(wt)], cwd=repo, env=env, check=True)
        cenv = {"NIFT_TASK_CACHE_DIR": str(shared)}
        p1 = Project(repo); p2 = Project(wt)
        r, d = p1.json_run(["run", "wt", "--json"], env=cenv)
        check(d.get("status") == "executed", f"git wt1: {d}")
        r, d = p2.json_run(["run", "wt", "--json"], env=cenv)
        check(d.get("status") == "cache-hit" and d.get("source") == "shared-local", f"git worktree shared cache: {d}")
        check(p2.read("out.txt") == "wt", "git worktree restored output")
        # concurrent prune during task execution/publication doesn't corrupt
        p1.config({"slow": {"command": "sleep 0.3 && printf z > slow.out", "outputs": ["slow.out"], "cache": True}}, **{"task-cache-dir": str(shared)})
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as ex:
            fs = ex.submit(p1.run, ["run", "slow", "--json"], None, 20)
            time.sleep(0.05)
            fp = ex.submit(p1.run, ["cache", "prune", "--max-bytes=1", "--json"], None, 20)
            rs, rp = fs.result(), fp.result()
        check(rs.returncode == 0 and p1.read("slow.out") == "z" and rp.returncode == 0, f"concurrent prune: run={rs.returncode} prune={rp.returncode} {rs.stderr} {rp.stderr}")
        # after prune, task can still execute/cache cleanly
        (p1.root/"slow.out").unlink()
        r, d = p1.json_run(["run", "slow", "--json"])
        check(r.returncode == 0 and p1.read("slow.out") == "z", f"post-prune run: {d}")
    finally:
        base.cleanup()

def test_scheduler_stress_and_cancellation_edges():
    p = Project()
    try:
        tasks = {"n0": {"command": "true"}}
        for i in range(1, 1000):
            tasks[f"n{i}"] = {"command": "true", "dependsOn": [f"n{i-1}"]}
        p.config(tasks)
        for attempt in range(2):
            r, d = p.json_run(["run", "n999", "--dry-run", "--json"], timeout=30)
            check(r.returncode == 0 and len(d.get("tasks", [])) == 1000,
                  f"1000-node chain dry-run {attempt}: rc={r.returncode} n={len(d.get('tasks', []))} {r.stderr[:200]}")
        indep = {f"p{i}": {"command": f"mkdir -p out && printf x > out/p{i}.txt", "outputs": [f"out/p{i}.txt"]}
                 for i in range(64)}
        p.config(indep)
        t0 = time.monotonic()
        r, d = p.json_run(["run", "--roots", *[f"p{i}" for i in range(64)], "--jobs", "16", "--json"], timeout=60)
        dt = time.monotonic() - t0
        check(r.returncode == 0 and len(d.get("tasks", [])) == 64 and
              all(p.exists(f"out/p{i}.txt") for i in range(64)),
              f"64 independent parallel: rc={r.returncode} dt={dt:.2f} {r.stderr[:200]}")
        check(dt < 20, f"64 independent parallel too slow: {dt:.2f}s")
    finally:
        p.close()

    p = Project()
    try:
        p.config({"long": {"command": "printf start > started; sleep 30 & echo $! > sleeppid; wait $!; printf done > done.txt",
                           "outputs": ["done.txt"], "cache": True}})
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "long"], cwd=p.root, env=e, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 10
        while time.time() < deadline and not (p.exists("started") and p.exists("sleeppid")):
            time.sleep(0.05)
        check(p.exists("started") and p.exists("sleeppid"), "SIGTERM test task did not start")
        sleep_pid = int(p.read("sleeppid").strip())
        proc.send_signal(signal.SIGTERM)
        out, err = proc.communicate(timeout=15)
        check(proc.returncode == 128 + signal.SIGTERM, f"SIGTERM exit code: {proc.returncode} {err[:200]}")
        check(not p.exists("done.txt"), "cancelled SIGTERM task wrote output")
        cache_root = p.root / ".nift/task-cache"
        entries = [x for x in (cache_root / "v1").rglob("*.json") if "entries" in x.parts] if cache_root.exists() else []
        check(not entries, f"SIGTERM cancelled task published manifest: {entries}")
        clean = False
        for _ in range(20):
            try:
                os.kill(sleep_pid, 0)
            except ProcessLookupError:
                clean = True
                break
            time.sleep(0.05)
        check(clean, f"orphan child after SIGTERM: pid {sleep_pid}")
    finally:
        p.close()

    p = Project()
    try:
        p.config({"k": {"command": "sleep 1.2; printf ok > k.out", "inputs": ["in"],
                        "outputs": ["k.out"], "cache": True}})
        p.write("in", "1")
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        producer = subprocess.Popen([NIFT, "run", "k", "--json"], cwd=p.root, env=e, text=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(0.25)
        producer.kill(); producer.wait(timeout=5)
        r, d = p.json_run(["run", "k", "--json"], timeout=20)
        check(r.returncode == 0 and d.get("status") == "executed" and p.read("k.out") == "ok",
              f"SIGKILL stale-lock recovery: {d} {r.stderr[:200]}")
    finally:
        p.close()


def test_automatic_cache_limit_prune():
    p = Project()
    try:
        p.config({"big": {"command": "mkdir -p out && printf payload > out/a.txt",
                          "outputs": ["out/a.txt"], "cache": True}},
                 **{"task-cache-max-bytes": 1})
        r, d = p.json_run(["run", "big", "--json"])
        check(r.returncode == 0 and p.read("out/a.txt") == "payload", f"auto-prune task output: {d}")
        r, st = p.json_run(["cache", "status", "--json"])
        check(st.get("entries") == 0 and st.get("objects") == 0,
              f"automatic prune did not enforce configured limit: {st}")
        # The task output remains valid even when its cache entry was evicted.
        r, d = p.json_run(["run", "big", "--json"])
        check(r.returncode == 0 and d.get("status") in ("up-to-date", "executed") and
              p.read("out/a.txt") == "payload", f"post-auto-prune run: {d}")
    finally:
        p.close()


def test_empty_directory_and_waiting_cancellation():
    p = Project()
    try:
        p.config({"d": {"command": "mkdir -p out/empty/sub && printf x > out/f",
                        "outputs": ["out"], "cache": True}})
        r, d = p.json_run(["run", "d", "--json"], timeout=30)
        check(r.returncode == 0 and (p.root / "out/empty/sub").is_dir(), f"empty dir create: {d}")
        shutil.rmtree(p.root / "out")
        r, d = p.json_run(["run", "d", "--json"], timeout=30)
        check(d.get("status") == "cache-hit" and (p.root / "out/empty/sub").is_dir() and
              (p.root / "out/f").read_text() == "x", f"empty dir restore: {d}")
    finally:
        p.close()

    p = Project()
    try:
        p.config({"w": {"command": "printf x >> wruns; printf start > started; sleep 1.5; printf ok > w.out",
                        "inputs": ["in"], "outputs": ["w.out"], "cache": True}})
        p.write("in", "1")
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        producer = subprocess.Popen([NIFT, "run", "w", "--json"], cwd=p.root, env=e,
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 10
        while time.time() < deadline and not p.exists("started"):
            time.sleep(0.02)
        check(p.exists("started"), "lock waiter producer did not start")
        waiter = subprocess.Popen([NIFT, "run", "w", "--json"], cwd=p.root, env=e,
                                  text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(0.25)
        waiter.send_signal(signal.SIGINT)
        out_w, err_w = waiter.communicate(timeout=10)
        check(waiter.returncode == 130, f"lock waiter cancellation rc: {waiter.returncode} {err_w[:200]}")
        out_p, err_p = producer.communicate(timeout=15)
        check(producer.returncode == 0, f"producer after waiter cancel: {producer.returncode} {err_p[:200]}")
        check(p.read("wruns") == "x" and p.read("w.out") == "ok", "waiter ran the task or broke producer")
    finally:
        p.close()


def test_adversarial_manifests_and_secrets():
    p = Project()
    try:
        p.config({"m": {"command": "printf secret-output > m.txt && printf TOPSECRET_LOG",
                        "inputs": ["in"], "outputs": ["m.txt"], "cache": True}})
        p.write("in", "1")
        r, d = p.json_run(["run", "m", "--json"])
        check(r.returncode == 0 and d.get("status") == "executed", f"secret baseline run: {d}")
        cache = p.root / ".nift/task-cache"

        def entry_for(task):
            return next(x for x in (cache / "v1").rglob("*.json")
                        if "entries" in x.parts and json.loads(x.read_text()).get("task") == task)

        entry = entry_for("m")
        raw = entry.read_text()
        check("TOPSECRET_LOG" not in raw, "task stdout persisted in cache manifest by default")
        base = json.loads(raw)
        variants = []
        for field in ("platform", "commandSha", "configSha", "durationMs", "exitCode", "outputless"):
            m = json.loads(json.dumps(base)); m.pop(field, None); variants.append((f"missing {field}", m, True))
        m = json.loads(json.dumps(base)); m["configSha"] = "xyz"; variants.append(("bad configSha", m, True))
        m = json.loads(json.dumps(base)); m["platform"] = "not-a-platform"
        variants.append(("wrong platform", m, False))
        m = json.loads(json.dumps(base)); m["outputs"].append(dict(m["outputs"][0]))
        variants.append(("duplicate output", m, True))
        m = json.loads(json.dumps(base)); m["outputs"][0]["path"] = "../escape.txt"
        variants.append(("traversal output", m, True))
        m = json.loads(json.dumps(base)); m["outputs"][0].pop("mode", None)
        variants.append(("missing mode", m, True))
        m = json.loads(json.dumps(base)); m["schema"] = 1.9
        variants.append(("fractional schema", m, True))
        m = json.loads(json.dumps(base)); m["durationMs"] = 1.5
        variants.append(("fractional duration", m, True))
        for name, man, verify_rejects in variants:
            entry.write_text(json.dumps(man))
            r, st = p.json_run(["cache", "verify", "--json"], expect_rc=1 if verify_rejects else 0)
            if verify_rejects:
                check(st.get("ok") is False and st.get("problems"), f"verify failed to reject {name}: {st}")
            if p.exists("m.txt"):
                (p.root / "m.txt").unlink()
            r, d = p.json_run(["run", "m", "--json"])
            check(r.returncode == 0 and d.get("status") == "executed" and p.read("m.txt") == "secret-output",
                  f"malformed {name} not recovered: {d} {r.stderr[:120]}")
            r, st = p.json_run(["cache", "verify", "--json"])
            check(st.get("ok") is True, f"verify after recovery {name}: {st}")
            entry = entry_for("m")
            base = json.loads(entry.read_text())

        p.config({"m": {"command": "printf secret-output > m.txt && printf TOPSECRET_LOG",
                        "inputs": ["in"], "outputs": ["m.txt"], "cache": True}},
                 **{"task-cache-retain-logs": True})
        p.write("in", "2")
        r, d = p.json_run(["run", "m", "--json"])
        check(r.returncode == 0, f"retain logs run: {d}")
        m_entries = [x for x in (cache / "v1").rglob("*.json")
                     if "entries" in x.parts and json.loads(x.read_text()).get("task") == "m"]
        check(any("TOPSECRET_LOG" in x.read_text() for x in m_entries), "opt-in logs not retained in manifest")

        # Cross-namespace verification
        store = p.root / ".nift/shared-verify"
        p.config({"x": {"command": "printf x > x.txt", "outputs": ["x.txt"], "cache": True}},
                 **{"task-cache-dir": str(store), "task-cache-namespace": "nsA"})
        p.json_run(["run", "x", "--json"])
        p.config({"x": {"command": "printf x > x.txt", "outputs": ["x.txt"], "cache": True}},
                 **{"task-cache-dir": str(store), "task-cache-namespace": "nsB"})
        p.json_run(["run", "x", "--json", "--force"])
        ns_a = store / "v1" / ("ns-" + hashlib.sha256(b"nsA").hexdigest()[:16]) / "entries"
        bad_entry = next(x for x in ns_a.rglob("*.json"))
        bad_entry.write_text("{broken")
        r, st = p.json_run(["cache", "verify", "--json", "--cache-dir", str(store)])
        check(r.returncode == 0 and st.get("ok") is True, f"current namespace verify affected by other namespace: {st}")
        r, st = p.json_run(["cache", "verify", "--json", "--cache-dir", str(store), "--all-namespaces"],
                           expect_rc=1)
        check(st.get("ok") is False and st.get("problems") and st.get("checked_entries", 0) >= 2,
              f"all-namespaces verify missed corrupt entry: {st}")

        p.config({"m": "true"}, **{"task-cache-retain-logs": "yes"})
        r = p.run(["tasks"])
        check(r.returncode != 0 and "boolean" in (r.stderr + r.stdout).lower(),
              f"invalid retain-logs config accepted: {r.stderr}")
    finally:
        p.close()

    p = Project()
    try:
        p.config({"e": {"command": "printf '%s' \"$BUILD_FLAG\" > e.out", "envInputs": ["BUILD_FLAG"],
                        "inputs": ["in"], "outputs": ["e.out"], "cache": True}})
        p.write("in", "1")
        r, d = p.json_run(["run", "e", "--json"], env={"BUILD_FLAG": "alpha_secret"})
        check(r.returncode == 0 and p.read("e.out") == "alpha_secret", f"envInputs run: {d}")
        raw = "".join(x.read_text() for x in (p.root / ".nift/task-cache/v1/entries").rglob("*.json"))
        check("alpha_secret" not in raw, "env value leaked into cache manifest")
        r, d = p.json_run(["run", "e", "--json"], env={"BUILD_FLAG": "beta_secret"})
        check(d.get("status") == "executed" and p.read("e.out") == "beta_secret", f"envInputs change: {d}")
        r, d = p.json_run(["run", "e", "--json"], env={"BUILD_FLAG": "alpha_secret"})
        check(d.get("status") == "cache-hit" and p.read("e.out") == "alpha_secret", f"envInputs A->B->A: {d}")
        raw = "".join(x.read_text() for x in (p.root / ".nift/task-cache/v1/entries").rglob("*.json"))
        check("alpha_secret" not in raw and "beta_secret" not in raw, "env secret leaked in cache entries")
        r = p.run(["run", "e", "--json"], env={"BUILD_FLAG": "gamma_secret"})
        check("gamma_secret" not in r.stdout and "gamma_secret" not in r.stderr,
              f"env value leaked in JSON report: {r.stdout[:300]} {r.stderr[:300]}")
    finally:
        p.close()


def test_cache_stress_multi_process():
    base = tempfile.TemporaryDirectory(prefix="nift-v425-stress-")
    try:
        root = pathlib.Path(base.name)
        shared = root / "shared"
        p = Project(root / "proj")
        tasks = {}
        for i in range(6):
            tasks[f"s{i}"] = {
                "command": f"sleep 0.12; printf payload{i} > out{i}.dat",
                "inputs": ["in"],
                "outputs": [f"out{i}.dat"],
                "cache": True,
            }
        p.config(tasks, **{"task-cache-dir": str(shared), "task-cache-namespace": "stress"})
        p.write("in", "1")

        def run_task(i):
            return i, p.run(["run", f"s{i}", "--json"], timeout=30)

        def pruner():
            results = []
            for _ in range(8):
                results.append(p.run(["cache", "prune", "--max-bytes=120", "--json"], timeout=30))
                time.sleep(0.03)
            return results

        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
            task_futures = [ex.submit(run_task, i) for i in range(6)]
            prune_future = ex.submit(pruner)
            task_results = [f.result() for f in task_futures]
            prune_results = prune_future.result()
        for i, r in task_results:
            check(r.returncode == 0 and p.read(f"out{i}.dat") == f"payload{i}",
                  f"stress task s{i}: rc={r.returncode} {r.stderr[:200]}")
        for r in prune_results:
            check(r.returncode == 0, f"concurrent prune failed: {r.returncode} {r.stderr[:200]}")
        r, st = p.json_run(["cache", "verify", "--json"])
        check(r.returncode == 0 and st.get("ok") is True, f"stress cache verify: {st}")

        # Interrupted temporary residue is cleaned by prune under the maintenance lock
        tmp = shared / "v1/tmp"
        tmp.mkdir(parents=True, exist_ok=True)
        stale = tmp / "obj-stale"
        stale.write_text("partial")
        r, pr = p.json_run(["cache", "prune", "--json"])
        check(r.returncode == 0 and not stale.exists(), f"prune did not remove stale temporary: {pr}")
    finally:
        base.cleanup()


def test_review_cache_regressions():
    # Input changes during task execution must prevent publication and state success.
    p = Project()
    try:
        p.config({"race": {"command": "printf started > started; sleep 0.5; cat in.txt > out.txt",
                           "inputs": ["in.txt"], "outputs": ["out.txt"], "cache": True}})
        p.write("in.txt", "A")
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "race", "--json"], cwd=p.root, env=e,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 10
        while time.time() < deadline and not p.exists("started"):
            time.sleep(0.02)
        p.write("in.txt", "B")
        out, err = proc.communicate(timeout=15)
        check(proc.returncode != 0 and "changed during execution" in (out + err),
              f"input race not rejected: rc={proc.returncode} out={out[-400:]} err={err[-300:]}")
        entries = [x for x in (p.root / ".nift/task-cache/v1").rglob("*.json")
                   if "entries" in x.parts] if (p.root / ".nift/task-cache").exists() else []
        check(not entries, f"input race published manifest: {entries}")
        p.write("in.txt", "A")
        if p.exists("out.txt"):
            (p.root / "out.txt").unlink()
        r, d = p.json_run(["run", "race", "--json"], timeout=20)
        check(r.returncode == 0 and d.get("status") == "executed" and p.read("out.txt") == "A",
              f"recovery after input race: {d}")
    finally:
        p.close()

    # Empty directories and directory existence participate in inputs.
    p = Project()
    try:
        p.config({"dircheck": {
            "command": "if [ -d indir ]; then printf present > out.txt; else printf absent > out.txt; fi",
            "inputs": ["indir"], "outputs": ["out.txt"], "cache": True}})
        (p.root / "indir").mkdir()
        r, d = p.json_run(["run", "dircheck", "--json"])
        check(r.returncode == 0 and p.read("out.txt") == "present", f"empty dir present: {d}")
        shutil.rmtree(p.root / "indir")
        r, d = p.json_run(["run", "dircheck", "--json"])
        check(r.returncode == 0 and d.get("status") == "executed" and p.read("out.txt") == "absent",
              f"removed empty directory not detected: {d}")
        (p.root / "indir").mkdir()
        r, d = p.json_run(["run", "dircheck", "--json"])
        check(r.returncode == 0 and d.get("status") == "cache-hit" and p.read("out.txt") == "present",
              f"empty directory restore: {d}")
    finally:
        p.close()

    # Toolchain probe output larger than the old 1 MiB capture cap must be deterministic.
    p = Project()
    try:
        p.config({"toolbig": {"command": "head -c 1 toolver > out.txt",
                              "outputs": ["out.txt"], "toolchain": ["cat toolver"], "cache": True}})
        p.write("toolver", "A" * 1100000)
        r, d = p.json_run(["run", "toolbig", "--json"])
        check(r.returncode == 0 and p.read("out.txt") == "A", f"toolbig A: {d}")
        p.write("toolver", "B" * 1100000)
        r, d = p.json_run(["run", "toolbig", "--json"])
        check(r.returncode == 0 and d.get("status") == "executed" and p.read("out.txt") == "B",
              f"toolbig change missed: {d}")
        p.write("toolver", "A" * 1100000)
        r, d = p.json_run(["run", "toolbig", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out.txt") == "A", f"toolbig A restore: {d}")
    finally:
        p.close()

    # Input executable mode participates in identity.
    p = Project()
    try:
        p.config({"mode": {"command": "./runner.sh > out.txt", "inputs": ["runner.sh"],
                           "outputs": ["out.txt"], "cache": True}})
        p.write("runner.sh", "#!/bin/sh\nprintf ok\n", mode=0o755)
        r, d = p.json_run(["run", "mode", "--json"])
        check(r.returncode == 0 and p.read("out.txt") == "ok", f"mode baseline: {d}")
        os.chmod(p.root / "runner.sh", 0o644)
        (p.root / "out.txt").unlink()
        r, d = p.json_run(["run", "mode", "--json"], expect_rc=126)
        check(d.get("status") == "failed", f"non-executable input falsely cached: {d}")
        os.chmod(p.root / "runner.sh", 0o755)
        r, d = p.json_run(["run", "mode", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out.txt") == "ok", f"mode restore: {d}")
    finally:
        p.close()

    # Custom cache directory inside project must not self-invalidate recursive inputs.
    p = Project()
    try:
        p.config({"self": {"command": "printf ok > out.txt", "inputs": ["src/**"],
                           "outputs": ["out.txt"], "cache": True}},
                 **{"task-cache-dir": "src/.cache"})
        p.write("src/a.txt", "a")
        r, d = p.json_run(["run", "self", "--json"])
        check(d.get("status") == "executed", f"self-cache first: {d}")
        r, d = p.json_run(["run", "self", "--json"])
        check(d.get("status") == "up-to-date", f"self-cache second not skipped: {d}")
        r, st = p.json_run(["cache", "status", "--json"])
        check(st.get("entries") == 1, f"self-cache accumulated entries: {st}")
    finally:
        p.close()

    # envInputs unset and literal "<unset>" must not collide.
    p = Project()
    try:
        var = "NIFT_REVIEW_ENV_SENTINEL"
        p.config({"envsent": {"command": "if [ \"${%s+x}\" = x ]; then printf 'set:%%s' \"$%s\"; else printf unset; fi > out.txt" % (var, var),
                              "envInputs": [var], "outputs": ["out.txt"], "cache": True}})
        env = {k: v for k, v in os.environ.items() if k != var}
        r = subprocess.run([NIFT, "run", "envsent", "--json"], cwd=p.root, env={**env, "NIFT_BIN": NIFT},
                           text=True, capture_output=True, timeout=30)
        check(r.returncode == 0 and p.read("out.txt") == "unset", f"env sentinel unset: {r.stderr}")
        r2, d = p.json_run(["run", "envsent", "--json"], env={var: "<unset>"})
        check(r2.returncode == 0 and d.get("status") == "executed" and p.read("out.txt") == "set:<unset>",
              f"env sentinel collided: {d} out={p.read('out.txt')}")
    finally:
        p.close()

    # Prune refcount for duplicate objects inside one manifest, namespace-local scope,
    # explicit --max-bytes 0, and failure-gated automatic prune.
    base = tempfile.TemporaryDirectory(prefix="nift-v425-review-prune-")
    try:
        shared = pathlib.Path(base.name) / "shared"
        pa = Project(pathlib.Path(base.name) / "pa")
        pa.config({"t": {"command": "mkdir -p out && printf same > out/a && printf same > out/b",
                         "outputs": ["out/**"], "cache": True}},
                  **{"task-cache-dir": str(shared), "task-cache-namespace": "nsA"})
        r, d = pa.json_run(["run", "t", "--json"])
        check(r.returncode == 0, f"prune refcount setup: {d}")
        r, pr = pa.json_run(["cache", "prune", "--max-bytes=1", "--json"])
        r2, st = pa.json_run(["cache", "status", "--json"])
        check(pr.get("removed_entries") == 1 and pr.get("removed_objects", 0) >= 1 and
              st.get("entries") == 0 and st.get("objects") == 0,
              f"prune duplicate-object refcount/objects: prune={pr} status={st}")

        # Namespace-local auto prune must not evict another namespace.
        pa.config({"t": {"command": "mkdir -p out && printf alpha-content > out/a",
                         "outputs": ["out/a"], "cache": True}},
                  **{"task-cache-dir": str(shared), "task-cache-namespace": "nsA"})
        r, d = pa.json_run(["run", "t", "--json", "--force"])
        check(r.returncode == 0 and d.get("status") == "executed", f"nsA seed: {d}")
        pb = Project(pathlib.Path(base.name) / "pb")
        pb.config({"t": {"command": "mkdir -p out && printf beta > out/b", "outputs": ["out/b"], "cache": True}},
                  **{"task-cache-dir": str(shared), "task-cache-namespace": "nsB",
                     "task-cache-max-bytes": 1})
        r, d = pb.json_run(["run", "t", "--json"])
        check(r.returncode == 0, f"nsB auto-prune run: {d}")
        r, stb = pb.json_run(["cache", "status", "--json"])
        check(stb.get("entries") == 0 and stb.get("objects") == 0, f"nsB status after prune: {stb}")
        (pa.root / "out/a").unlink()
        r, d = pa.json_run(["run", "t", "--json"])
        check(d.get("status") == "cache-hit" and pa.read("out/a") == "alpha-content",
              f"namespace-local prune evicted other namespace: {d}")
        r, sta = pa.json_run(["cache", "status", "--json"])
        check(sta.get("entries") == 1 and sta.get("objects") == 1, f"nsA status scope: {sta}")

        # Explicit --max-bytes 0 overrides a configured/env limit.
        r, pr = pa.json_run(["cache", "prune", "--max-bytes=0", "--json"],
                            env={"NIFT_TASK_CACHE_MAX_BYTES": "1"})
        r2, st = pa.json_run(["cache", "status", "--json"])
        check(pr.get("removed_entries") == 0 and st.get("entries") == 1,
              f"--max-bytes 0 did not mean unlimited: prune={pr} status={st}")

        # Failed invocation does not auto-prune; successful invocation does.
        pf = Project(pathlib.Path(base.name) / "pf")
        pf.config({"t": {"command": "printf t > out.txt", "outputs": ["out.txt"], "cache": True},
                   "f": {"command": "exit 7", "cache": True}})
        pf.json_run(["run", "t", "--json"])
        pf.config({"t": {"command": "printf t > out.txt", "outputs": ["out.txt"], "cache": True},
                   "f": {"command": "exit 7", "cache": True}}, **{"task-cache-max-bytes": 1})
        r, d = pf.json_run(["run", "f", "--json"], expect_rc=7)
        r2, st = pf.json_run(["cache", "status", "--json"])
        check(st.get("entries") == 1, f"failed invocation auto-pruned cache: {st}")
        r, d = pf.json_run(["run", "t", "--json", "--force"])
        r2, st = pf.json_run(["cache", "status", "--json"])
        check(st.get("entries") == 0, f"successful invocation did not auto-prune: {st}")
    finally:
        base.cleanup()

    # `nift cache --cache-dir PATH` defaults to status.
    p = Project()
    try:
        p.config({"t": {"command": "printf x > x.txt", "outputs": ["x.txt"], "cache": True}})
        p.json_run(["run", "t", "--json"])
        r, st = p.json_run(["cache", "--json"])
        check(r.returncode == 0 and st.get("namespace"), f"cache default status: {st} {r.stderr}")
    finally:
        p.close()


def test_review_scheduler_regressions():
    import fcntl

    # Multi-root requires --roots; legacy single-task forwarding stays backward compatible.
    p = Project()
    try:
        p.config({
            "hello": {"command": "printf 'args=%s' \"$*\" > hello.out"},
            "world": {"command": "printf world > world.out"},
        })
        r = p.run(["run", "hello", "world"])
        check(r.returncode == 0 and p.read("hello.out") == "args=world" and not p.exists("world.out"),
              f"legacy forwarded task-named arg changed: rc={r.returncode} out={p.read('hello.out') if p.exists('hello.out') else ''} world={p.exists('world.out')}")
        (p.root / "hello.out").unlink()
        r = p.run(["run", "--roots", "hello", "world"])
        check(r.returncode == 0 and p.read("hello.out") == "args=" and p.read("world.out") == "world",
              f"--roots multi-root: {r.stderr}")
    finally:
        p.close()

    # Inputs-only uncached tasks use incremental state as documented.
    p = Project()
    try:
        p.config({"only": {"command": "printf x >> runs", "inputs": ["in.txt"], "cache": False}})
        p.write("in.txt", "1")
        r, d = p.json_run(["run", "only", "--json"])
        r2, d2 = p.json_run(["run", "only", "--json"])
        check(d.get("status") == "executed" and d2.get("status") == "up-to-date" and p.read("runs") == "x",
              f"inputs-only incremental skip: {d} {d2}")
    finally:
        p.close()

    # Blocked/skipped reports carry nonzero exit_code; recursive reason is emitted.
    p = Project()
    try:
        p.config({"fail": {"command": "exit 9"},
                  "dep": {"command": "true", "dependsOn": ["fail"]}})
        r, d = p.json_run(["run", "dep", "--json"], expect_rc=9)
        tasks = {t["task"]: t for t in d.get("tasks", [])}
        check(tasks.get("dep", {}).get("status") == "blocked" and tasks.get("dep", {}).get("exit_code", 0) != 0,
              f"blocked exit_code: {d}")
    finally:
        p.close()
    p = Project()
    try:
        p.config({"rec": {"command": "true"}})
        stack = str(p.root.resolve()) + "\x1f" + "rec" + "\n"
        r, d = p.json_run(["run", "rec", "--json"], env={"NIFT_TASK_STACK": stack}, expect_rc=1)
        check(any(x.get("type") == "recursive" for x in d.get("reasons", [])),
              f"recursive reason missing: {d}")
    finally:
        p.close()

    # Resource fairness: a large ready task is not starved behind long small chains.
    p = Project()
    try:
        tasks = {"big": {"command": "sleep 0.2", "resources": {"memoryMb": 100}}}
        for chain in ("a", "b"):
            tasks[f"{chain}0"] = {"command": "sleep 0.05", "resources": {"memoryMb": 1}}
            for i in range(1, 10):
                tasks[f"{chain}{i}"] = {"command": "sleep 0.05", "resources": {"memoryMb": 1},
                                        "dependsOn": [f"{chain}{i-1}"]}
        p.config(tasks, **{"task-memory-budget-mb": 100})
        r, d = p.json_run(["run", "--roots", "big", "a9", "b9", "--json"], timeout=20)
        big = next((t for t in d.get("tasks", []) if t.get("task") == "big"), {})
        check(r.returncode == 0 and big.get("queue_ms", 100000) < 150,
              f"large task starved: {big} {d.get('diagnostics', '')}")
    finally:
        p.close()

    # Restore debris temp names are ignored/removed and not cached.
    p = Project()
    try:
        p.config({"t": {"command": "mkdir -p out && printf real > out/real",
                        "outputs": ["out/**"], "cache": True}})
        p.write("out/file.nift-task-restore-99999-0-0", "debris")
        r, d = p.json_run(["run", "t", "--json"])
        check(r.returncode == 0 and not p.exists("out/file.nift-task-restore-99999-0-0"),
                  f"restore debris cached/not removed: {d}")
        shutil.rmtree(p.root / "out")
        r, d = p.json_run(["run", "t", "--json"])
        check(d.get("status") == "cache-hit" and p.read("out/real") == "real" and
              not p.exists("out/file.nift-task-restore-99999-0-0"), f"restore debris recreated: {d}")
    finally:
        p.close()

    # Concurrent symlink restores in one worktree must all succeed without invalidation.
    p = Project()
    try:
        p.config({"links": {"command": "printf x >> runs && mkdir -p out && for i in $(seq 1 80); do printf x > out/f$i; ln -s f$i out/l$i; done",
                            "outputs": ["out/**"], "cache": True}})
        r, d = p.json_run(["run", "links", "--json"], timeout=30)
        check(r.returncode == 0 and p.read("runs") == "x", f"symlink setup: {d}")

        def restore_one(_):
            return p.run(["run", "links", "--json"], timeout=30)

        shutil.rmtree(p.root / "out")
        shutil.rmtree(p.root / ".nift/tasks", ignore_errors=True)
        with concurrent.futures.ThreadPoolExecutor(max_workers=10) as ex:
            results = list(ex.map(restore_one, range(10)))
        statuses = []
        for proc in results:
            try:
                statuses.append(json.loads(proc.stdout).get("status"))
            except Exception:
                statuses.append("bad")
        check(all(proc.returncode == 0 for proc in results) and statuses.count("cache-hit") == 10,
              f"concurrent symlink restore: statuses={statuses} rcs={[x.returncode for x in results]}")
        check(p.read("runs") == "x" and (p.root / "out/l40").is_symlink() and
              os.readlink(p.root / "out/l40") == "f40", f"symlink race executed/invalid: runs={p.read('runs')}")
    finally:
        p.close()

    # Automatic prune waiting on maintenance lock is interruptible.
    p = Project()
    lock_file = None
    try:
        cache = p.root / ".nift/custom-cache"
        (cache / "v1").mkdir(parents=True)
        lock_path = cache / "v1/maintenance.lock"
        lock_file = open(lock_path, "w")
        fcntl.flock(lock_file.fileno(), fcntl.LOCK_SH)
        p.config({"t": {"command": "printf ok > out.txt", "outputs": ["out.txt"], "cache": True}},
                 **{"task-cache-dir": str(cache), "task-cache-max-bytes": 100})
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "t", "--json"], cwd=p.root, env=e,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 10
        while time.time() < deadline and not p.exists("out.txt"):
            time.sleep(0.02)
        time.sleep(0.25)
        check(proc.poll() is None, "auto-prune did not block on held maintenance lock")
        t0 = time.monotonic()
        proc.send_signal(signal.SIGINT)
        out, err = proc.communicate(timeout=8)
        check(proc.returncode == 130 and time.monotonic() - t0 < 3.0,
              f"auto-prune wait not cancellable: rc={proc.returncode} dt={time.monotonic()-t0:.2f} {err[-200:]}")
    finally:
        if lock_file is not None:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)
            lock_file.close()
        p.close()

    # Cancellation during output snapshot/collection must not persist success state.
    p = Project()
    try:
        p.config({"snap": {"command": "printf done > child_done", "outputs": ["out/**"], "cache": True}})
        (p.root / "out").mkdir()
        for i in range(16):
            with (p.root / f"out/f{i}").open("wb") as f:
                f.truncate(8 * 1024 * 1024)
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "snap", "--json"], cwd=p.root, env=e,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 10
        while time.time() < deadline and not p.exists("child_done"):
            time.sleep(0.002)
        check(p.exists("child_done"), "snapshot cancellation task started")
        proc.send_signal(signal.SIGINT)
        out, err = proc.communicate(timeout=15)
        check(proc.returncode == 130 and "cancelled" in out,
              f"cancellation during snapshot: rc={proc.returncode} out={out[-300:]} err={err[-200:]}")
        state = list((p.root / ".nift/tasks/state").glob("*.json")) if (p.root / ".nift/tasks/state").exists() else []
        entries = [x for x in (p.root / ".nift/task-cache/v1").rglob("*.json")
                   if "entries" in x.parts] if (p.root / ".nift/task-cache").exists() else []
        check(not state and not entries, f"snapshot cancellation persisted state/cache: state={state} entries={entries}")
        r, d = p.json_run(["run", "snap", "--json"], timeout=30)
        check(r.returncode == 0 and d.get("status") == "executed", f"post-snapshot-cancel retry: {d}")
    finally:
        p.close()

    # Legacy string task cancellation escalates when descendants ignore signals.
    p = Project()
    try:
        p.config({"stubborn": "trap '' TERM INT; sleep 30 & echo $! > childpid; wait"})
        e = os.environ.copy(); e["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "run", "stubborn"], cwd=p.root, env=e,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        deadline = time.time() + 10
        while time.time() < deadline and not p.exists("childpid"):
            time.sleep(0.02)
        check(p.exists("childpid"), "legacy stubborn task did not start")
        child_pid = int(p.read("childpid").strip())
        t0 = time.monotonic()
        proc.send_signal(signal.SIGTERM)
        out, err = proc.communicate(timeout=8)
        check(proc.returncode == 143 and time.monotonic() - t0 < 5.0,
              f"legacy cancellation escalation: rc={proc.returncode} dt={time.monotonic()-t0:.2f} {err[-200:]}")
        gone = False
        for _ in range(20):
            try:
                os.kill(child_pid, 0)
            except ProcessLookupError:
                gone = True
                break
            time.sleep(0.05)
        check(gone, f"legacy child remains after escalation: {child_pid}")
    finally:
        p.close()


def main():
    if not IS_POSIX:
        print("SKIP: v425 task runner POSIX integration suite")
        return 0
    checks = [
        ("config/legacy", test_config_and_legacy),
        ("graph/scheduling", test_graph_scheduling),
        ("dry-run/explain/graph", test_dry_run_explain_graph),
        ("cache", run_cache_tests),
        ("cache corruption/security", test_cache_corruption_security),
        ("shared worktrees/dedup", test_shared_worktrees_and_dedup),
        ("cache management", test_cache_management_and_leaks),
        ("cancellation", test_cancellation),
        ("website isolation", test_website_isolation),
        ("more security/params", test_more_cache_security_and_params),
        ("git worktrees/maintenance", test_git_worktrees_and_concurrent_maintenance),
        ("scheduler stress/cancellation", test_scheduler_stress_and_cancellation_edges),
        ("auto cache prune", test_automatic_cache_limit_prune),
        ("empty dirs/waiting cancel", test_empty_directory_and_waiting_cancellation),
        ("adversarial manifests/secrets", test_adversarial_manifests_and_secrets),
        ("cache stress", test_cache_stress_multi_process),
        ("review cache regressions", test_review_cache_regressions),
        ("review scheduler regressions", test_review_scheduler_regressions),
    ]
    for name, fn in checks:
        print("===", name, flush=True)
        try:
            fn()
        except Exception as e:
            import traceback; traceback.print_exc()
            failures.append(f"{name}: exception {e}")
    print(f"\nv425 task runner: {passes} checks passed, {len(failures)} failures")
    for f in failures[:30]:
        print(" -", f)
    return 1 if failures else 0

if __name__ == "__main__":
    sys.exit(main())
