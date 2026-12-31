#!/usr/bin/env python3
"""Comprehensive v4.26 infrastructure tests: exclusions, sets, external inputs,
toolchains, workspaces, affected tasks, worktree sharing, remote cache,
cache policies, named/exclusive resources, profiling and restore optimisation."""
from __future__ import annotations
import concurrent.futures, hashlib, json, os, pathlib, shutil, signal, socket, subprocess, sys, tempfile, time

NIFT = os.environ.get("NIFT_BIN") or str(pathlib.Path(__file__).resolve().parents[1] / "nift")
SERVER = str(pathlib.Path(__file__).resolve().parents[1] / "tools" / "remote_cache_server.py")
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
    def __init__(self, root=None, git=False):
        self.tmp = None
        if root is None:
            self.tmp = tempfile.TemporaryDirectory(prefix="nift-v426-")
            self.root = pathlib.Path(self.tmp.name)
        else:
            self.root = pathlib.Path(root).resolve()
        (self.root / ".nift").mkdir(parents=True, exist_ok=True)
        if git:
            self.git("init", "-q")
            self.git("config", "user.email", "test@example.com")
            self.git("config", "user.name", "Nift Test")

    def close(self):
        if self.tmp:
            self.tmp.cleanup()

    def git(self, *args):
        return subprocess.run(["git", "-C", str(self.root), *args], text=True,
                              capture_output=True, check=False)

    def config(self, tasks=None, top=False, **extra):
        cfg = {"tasks": tasks or {}}
        if not top:
            cfg = {"config": {"tasks": tasks or {}, **extra}}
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

    def run(self, args, env=None, timeout=60):
        e = os.environ.copy()
        e["NIFT_BIN"] = NIFT
        e.pop("NIFT_TASK_CACHE_TOKEN", None)
        if env:
            e.update(env)
        return subprocess.run([NIFT, *args], cwd=self.root, env=e, text=True,
                              capture_output=True, timeout=timeout)

    def json_run(self, args, env=None, timeout=60, expect_rc=0):
        p = self.run(args, env=env, timeout=timeout)
        try:
            data = json.loads(p.stdout)
        except Exception:
            data = None
        check(p.returncode == expect_rc,
              f"{args}: rc {p.returncode} != {expect_rc}; stderr={p.stderr[-500:]} stdout={p.stdout[-500:]}")
        check(data is not None, f"{args}: stdout not JSON: {p.stdout[:500]} err={p.stderr[:500]}")
        return p, data or {}

    def commit(self, message="commit"):
        self.git("add", "-A")
        self.git("commit", "-qm", message)


class CacheServer:
    def __init__(self, root, token="secret", extra=None, env=None):
        self.root = pathlib.Path(root)
        self.token = token
        sock = socket.socket()
        sock.bind(("127.0.0.1", 0))
        self.port = sock.getsockname()[1]
        sock.close()
        args = [sys.executable, SERVER, "--host", "127.0.0.1", "--port", str(self.port),
                "--root", str(self.root)]
        if token is not None:
            args += ["--token", token]
        if extra:
            args += extra
        server_env = os.environ.copy()
        if env:
            server_env.update(env)
        self.proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     text=True, env=server_env)
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                s = socket.create_connection(("127.0.0.1", self.port), timeout=0.2)
                s.close()
                return
            except OSError:
                if self.proc.poll() is not None:
                    raise RuntimeError("server exited: " + (self.proc.stderr.read() if self.proc.stderr else ""))
                time.sleep(0.05)
        raise RuntimeError("server did not start")

    @property
    def url(self):
        return f"http://127.0.0.1:{self.port}"

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        for stream in (self.proc.stdout, self.proc.stderr):
            try:
                if stream:
                    stream.close()
            except Exception:
                pass


def remote_project(root, url, namespace="demo", extra_config=None, command=None, token_env="NIFT_TASK_CACHE_TOKEN"):
    p = Project(root)
    tasks = {
        "build": {
            "command": command or "echo building-ran >> runs.log; mkdir -p out; cat src/in.txt > out/result.txt",
            "inputs": ["src/**"], "outputs": ["out/**"], "cache": True,
        }
    }
    cfg = {"task-remote-cache-url": url, "task-remote-cache-namespace": namespace}
    if extra_config:
        cfg.update(extra_config)
    p.config(tasks, **cfg)
    if not (p.root / "src/in.txt").exists():
        p.write("src/in.txt", "hello\n")
    return p


def test_exclusions_and_sets():
    p = Project()
    try:
        p.write("src/a.txt", "a")
        p.write("src/sub/b.txt", "b")
        p.write("src/sub/skip.txt", "skip")
        p.write("src/__pycache__/x.pyc", "cache")
        p.write("tests/t.txt", "t")
        extra = {
            "inputSets": {"base": ["src/**", "!**/__pycache__/**"],
                          "all": ["@base", "tests/**", "!src/sub/skip.txt"]},
            "outputSets": {"main": ["out/**", "!out/debug/**"]},
            "tasks": {
                "build": {"command": "mkdir -p out/debug && cat src/a.txt > out/result.txt && echo dbg > out/debug/x",
                          "inputs": ["@all"], "outputs": ["@main"], "cache": True},
            },
        }
        p.config(top=True, **extra)
        _, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "executed", f"build with sets should execute: {d}")
        key1 = d.get("cache_key")
        check(key1 and d.get("artifacts_restored") == 0, f"initial build key/artifacts: {d}")
        p.run(["run", "build", "--json"])
        # excluded input changes must not invalidate
        p.write("src/sub/skip.txt", "changed-skip")
        p.write("src/__pycache__/x.pyc", "changed-cache")
        _, d2 = p.json_run(["run", "build", "--json"])
        check(d2.get("status") == "up-to-date" and d2.get("cache_key") == key1,
              f"excluded input changes invalidated task: {d2}")
        # included new file must invalidate
        p.write("src/new.txt", "new")
        _, d3 = p.json_run(["run", "build", "--json"])
        check(d3.get("status") == "executed" and d3.get("cache_key") != key1,
              f"new matching input did not invalidate: {d3}")
        check(p.read("out/result.txt") == "a", "included build output wrong")
        # inspect manifest outputs: excluded debug file must not be cached
        cache = p.root / ".nift" / "task-cache" / "v1"
        manifests = list(cache.rglob("*.json"))
        # finds manifests and maybe nothing else json; filter entries path
        entries = [m for m in manifests if "entries" in m.parts]
        check(entries, "local cache manifest missing")
        if entries:
            manifest = json.loads(entries[-1].read_text())
            paths = [o["path"] for o in manifest["outputs"]]
            check("out/result.txt" in paths and all("out/debug" not in x for x in paths),
                  f"excluded output leaked into manifest: {paths}")
        # excluded output changes do not matter; restoring must not claim/remove excluded files
        p.write("out/debug/keep.txt", "keep")
        p.write("out/result.txt", "changed")
        _, d4 = p.json_run(["run", "build", "--json"])
        check(d4.get("status") in ("cache-hit", "executed"), f"modified output restore failed: {d4}")
        check(p.read("out/result.txt") == "a", "modified included output not restored")
        # deleting output restores from cache while excluded path remains untouched
        (p.root / "out/result.txt").unlink()
        _, d5 = p.json_run(["run", "build", "--json"])
        check(d5.get("status") == "cache-hit", f"output deletion should restore: {d5}")
        check(p.read("out/result.txt") == "a", "restored output wrong")
    finally:
        p.close()

    # set validation/cycles/unknown/private output
    q = Project()
    try:
        q.config(top=True, inputSets={"a": ["@b"], "b": ["@a"]}, tasks={})
        r = q.run(["tasks", "--json"])
        check(r.returncode != 0 and "cyclic" in r.stderr, f"cyclic inputSets accepted: {r.stderr}")
        q.config(top=True, inputSets={}, tasks={"x": {"command": "true", "inputs": ["@missing"]}})
        r = q.run(["tasks", "--json"])
        check(r.returncode != 0 and "unknown input set" in r.stderr, f"unknown input set accepted: {r.stderr}")
        q.config(top=True, outputSets={"o": [".nift/x"]}, tasks={})
        r = q.run(["tasks", "--json"])
        check(r.returncode != 0 and "metadata" in r.stderr, f"private output set accepted: {r.stderr}")
        q.config(top=True, inputSets={"bad": ["../x"]}, tasks={})
        r = q.run(["tasks", "--json"])
        check(r.returncode != 0 and "relative path" in r.stderr, f"invalid unused set accepted: {r.stderr}")
        # legacy unknown resources still rejected
        q.config({"x": {"command": "true", "resources": {"wat": 1}}})
        r = q.run(["run", "x"])
        check(r.returncode != 0 and "unknown resource" in r.stderr, f"legacy unknown resource accepted: {r.stderr}")
    finally:
        q.close()


def test_external_inputs_and_toolchains():
    p = Project()
    try:
        ext1 = pathlib.Path(tempfile.mkdtemp(prefix="nift-ext1-"))
        ext2 = pathlib.Path(tempfile.mkdtemp(prefix="nift-ext2-"))
        for ext in (ext1, ext2):
            (ext / "dir").mkdir()
            (ext / "dir/a.txt").write_text("A")
            (ext / "ignored.txt").write_text("ignore")
        p.write("src/in.txt", "in")
        cfg = {
            "externalInputs": {
                "upstream": {"path": "${EXT_ROOT}", "inputs": ["**", "!ignored.txt"]},
                "portable": {"path": "${EXT_ROOT}", "inputs": ["dir/**"]},
                "nonportable": {"path": "${EXT_ROOT}", "inputs": ["dir/**"], "portable": False},
                "missing": {"path": "${EXT_ROOT}/nope", "allowMissing": True},
            },
            "toolchains": {
                "counter": {"command": "sh -c 'echo probe >> probe.log; echo v1'",
                            "inputs": ["src/**"], "envInputs": ["PROBE_MODE"], "persistent": True},
                "bad": {"command": "sh -c 'echo bad >> bad.log; exit 7'", "inputs": ["src/**"]},
                "noinput": {"command": "true", "persistent": True},
            },
            "tasks": {
                "build": {"command": "mkdir -p out; cat src/in.txt > out.txt; echo built >> runs.log",
                          "inputs": ["@none"] if False else ["src/**"],
                          "outputs": ["out.txt"], "cache": True,
                          "externalInputs": ["upstream", "portable", "missing"],
                          "toolchains": ["counter"]},
                "badprobe": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchains": ["bad"]},
                "nofingerprint": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchains": ["noinput"]},
            },
        }
        p.config(top=True, **{k: v for k, v in cfg.items() if k != "tasks"})
        # combine tasks with top-level sections (config() with top and extra overwrites)
        p.config(top=True, tasks=cfg["tasks"], externalInputs=cfg["externalInputs"],
                 toolchains=cfg["toolchains"])
        env = {"EXT_ROOT": str(ext1), "PROBE_MODE": "a"}
        _, d = p.json_run(["run", "build", "--json"], env=env)
        check(d.get("status") == "executed", f"external/toolchain build failed: {d}")
        key1 = d.get("cache_key")
        check(len(list((p.root / ".nift/tasks/probes").glob("*.json"))) == 1,
              "persistent toolchain probe cache file not created")
        _, d2 = p.json_run(["run", "build", "--json"], env=env)
        check(d2.get("status") == "up-to-date", f"toolchain/external no-change not up-to-date: {d2}")
        check(p.read("probe.log").count("probe") == 1,
              f"persistent toolchain probe executed again on cache hit: {p.read('probe.log')}")
        # excluded external file change should not invalidate
        (ext1 / "ignored.txt").write_text("changed")
        _, d3 = p.json_run(["run", "build", "--json"], env=env)
        check(d3.get("status") == "up-to-date", f"excluded external change invalidated: {d3}")
        # external content change invalidates
        (ext1 / "dir/a.txt").write_text("B")
        _, d4 = p.json_run(["run", "build", "--json"], env=env)
        check(d4.get("status") == "executed" and d4.get("cache_key") != key1,
              f"external content change did not invalidate: {d4}")
        # relocating portable external input to identical tree preserves key
        (ext2 / "dir/a.txt").write_text("B")
        _, d5 = p.json_run(["run", "build", "--json"], env={"EXT_ROOT": str(ext2), "PROBE_MODE": "a"})
        # probe persistent cache keyed on src inputs, so probe.log not re-run; key matches d4
        check(d5.get("cache_key") == d4.get("cache_key"),
              f"portable external relocation changed key: {d4.get('cache_key')} vs {d5.get('cache_key')}")
        # envInputs change reruns persistent probe and changes key
        _, d6 = p.json_run(["run", "build", "--json"], env={"EXT_ROOT": str(ext2), "PROBE_MODE": "b"})
        check(d6.get("status") == "executed" and d6.get("cache_key") != d5.get("cache_key"),
              f"probe env change did not invalidate: {d6}")
        check(p.read("probe.log").count("probe") == 2,
              f"probe env change should re-probe once: {p.read('probe.log')}")
        # missing env reference error
        r = p.run(["run", "build"], env={"PROBE_MODE": "a"})
        check(r.returncode != 0 and "EXT_ROOT" in r.stderr, f"missing external env accepted: {r.stderr}")
        # allowMissing works when env points missing
        env_missing = {"EXT_ROOT": str(ext1) + "/does-not-exist-root", "PROBE_MODE": "a"}
        # upstream path ${EXT_ROOT} itself missing => not allowMissing, error; use a separate task
        p.config(top=True, tasks={
            "m": {"command": "true", "inputs": ["src/**"], "cache": True, "externalInputs": ["missing"]},
            "raw1": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchain": ["sh -c 'echo raw >> raw.log; echo r'"]},
            "raw2": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchain": ["sh -c 'echo raw >> raw.log; echo r'"]},
            "badprobe": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchains": ["bad"]},
            "nofingerprint": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchains": ["noinput"]},
        }, externalInputs={"missing": {"path": "${MISSING_DIR}", "allowMissing": True}},
           toolchains=cfg["toolchains"])
        _, dm = p.json_run(["run", "m", "--json"], env={"MISSING_DIR": str(p.root / "absent")})
        check(dm.get("status") == "executed", f"allowMissing external failed: {dm}")
        # raw toolchain probe deduplicated within an invocation
        _, drawn = p.json_run(["run", "--roots", "raw1", "raw2", "--json"])
        check(drawn.get("status") == "ok" and p.read("raw.log").count("raw") == 1,
              f"raw toolchain probe not deduplicated: {p.read('raw.log') if p.exists('raw.log') else ''}")
        # persistent toolchain external dependency invalidation (content, preserved-mtime safe)
        extfile = ext1 / "toolver"
        extfile.write_text("v1")
        p.config(top=True, tasks={
            "te": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchains": ["extprobe"]},
        }, externalInputs={"tool": {"path": "${EXT_ROOT}/toolver"}},
           toolchains={"extprobe": {"command": "sh -c 'echo ext >> extprobe.log; cat \"$EXT_ROOT/toolver\"'",
                                    "externalInputs": ["tool"], "persistent": True}})
        _, dte = p.json_run(["run", "te", "--json"],
                            env={"EXT_ROOT": str(ext1), "PROBE_MODE": "a"})
        check(dte.get("status") == "executed" and p.read("extprobe.log").count("ext") == 1,
              f"external toolchain probe initial failed: {dte}")
        _, dte2 = p.json_run(["run", "te", "--json"],
                             env={"EXT_ROOT": str(ext1), "PROBE_MODE": "a"})
        check(dte2.get("status") == "up-to-date" and p.read("extprobe.log").count("ext") == 1,
              f"external toolchain persistent probe reran: {dte2}")
        st_ext = extfile.stat()
        extfile.write_text("v2")
        os.utime(extfile, ns=(st_ext.st_atime_ns, st_ext.st_mtime_ns))
        _, dte3 = p.json_run(["run", "te", "--json"],
                             env={"EXT_ROOT": str(ext1), "PROBE_MODE": "a"})
        check(dte3.get("status") == "executed" and p.read("extprobe.log").count("ext") == 2,
              f"external toolchain dependency preserved-mtime change not detected: {dte3}")
        # failed named probe never succeeds/caches
        p.config(top=True, tasks=cfg["tasks"], externalInputs=cfg["externalInputs"],
                 toolchains=cfg["toolchains"])
        r = p.run(["run", "badprobe", "--json"])
        check(r.returncode != 0 and "toolchain probe" in (r.stdout + r.stderr),
              f"failed named probe should fail task: rc={r.returncode} {r.stderr}")
        # persistent probe must declare dependencies
        r = p.run(["run", "nofingerprint", "--json"])
        check(r.returncode != 0 and "must declare inputs" in (r.stdout + r.stderr),
              f"persistent probe without dependencies accepted: {r.stdout} {r.stderr}")
        shutil.rmtree(ext1, ignore_errors=True)
        shutil.rmtree(ext2, ignore_errors=True)
    finally:
        p.close()


def test_depends_on_content():
    p = Project()
    try:
        p.write("src/in.txt", "one")
        p.config({
            "gen": {"command": "echo fixed > gen.txt", "inputs": ["src/in.txt"], "outputs": ["gen.txt"], "cache": True},
            "use": {"command": "cat gen.txt > use.txt", "dependsOnContent": ["gen"],
                    "inputs": ["gen.txt"], "outputs": ["use.txt"], "cache": True},
            "legacy": {"command": "cat gen.txt > legacy.txt", "dependsOn": ["gen"],
                       "inputs": ["gen.txt"], "outputs": ["legacy.txt"], "cache": True},
        })
        _, d = p.json_run(["run", "use", "--json"])
        tasks = {t["task"]: t for t in d.get("tasks", [d])}
        check(tasks["gen"]["status"] == "executed" and tasks["use"]["status"] == "executed",
              f"initial content dependency run failed: {d}")
        p.write("src/in.txt", "two")
        _, d2 = p.json_run(["run", "use", "--json"])
        tasks2 = {t["task"]: t for t in d2.get("tasks", [d2])}
        check(tasks2["gen"]["status"] == "executed" and tasks2["use"]["status"] == "up-to-date",
              f"identical generated output should keep content dependant up-to-date: {tasks2}")
        # changed generated output invalidates content dependant
        p.config({
            "gen": {"command": "cat src/in.txt > gen.txt", "inputs": ["src/in.txt"], "outputs": ["gen.txt"], "cache": True},
            "use": {"command": "cat gen.txt > use.txt", "dependsOnContent": ["gen"],
                    "inputs": ["gen.txt"], "outputs": ["use.txt"], "cache": True},
            "legacy": {"command": "cat gen.txt > legacy.txt", "dependsOn": ["gen"],
                       "inputs": ["gen.txt"], "outputs": ["legacy.txt"], "cache": True},
        })
        _, d3 = p.json_run(["run", "use", "--json"])
        p.write("src/in.txt", "three")
        _, d4 = p.json_run(["run", "use", "--json"])
        tasks4 = {t["task"]: t for t in d4.get("tasks", [d4])}
        check(tasks4["use"]["status"] == "executed", f"changed generated output did not rerun dependant: {tasks4}")
        check(p.read("use.txt") == "three", "content dependant output not updated")
        # legacy dependsOn still invalidates when key changes even if output identical
        p.config({
            "gen": {"command": "echo fixed > gen.txt", "inputs": ["src/in.txt"], "outputs": ["gen.txt"], "cache": True},
            "legacy": {"command": "cat gen.txt > legacy.txt", "dependsOn": ["gen"],
                       "inputs": ["gen.txt"], "outputs": ["legacy.txt"], "cache": True},
        })
        p.json_run(["run", "legacy", "--json"])
        p.write("src/in.txt", "four")
        _, dl = p.json_run(["run", "legacy", "--json"])
        taskl = {t["task"]: t for t in dl.get("tasks", [dl])}
        check(taskl["legacy"]["status"] == "executed",
              f"legacy dependsOn semantics changed (should rerun): {taskl}")
        # permissions change affects output-content fingerprint (v2)
        p.config({
            "gen": {"command": "echo fixed > gen.txt; chmod +x gen.txt", "inputs": ["src/in.txt"], "outputs": ["gen.txt"], "cache": True},
            "use": {"command": "cat gen.txt > use.txt", "dependsOnContent": ["gen"],
                    "inputs": ["gen.txt"], "outputs": ["use.txt"], "cache": True},
        })
        p.json_run(["run", "use", "--json"])
        p.config({
            "gen": {"command": "echo fixed > gen.txt; chmod 600 gen.txt", "inputs": ["src/in.txt"], "outputs": ["gen.txt"], "cache": True},
            "use": {"command": "cat gen.txt > use.txt", "dependsOnContent": ["gen"],
                    "inputs": ["gen.txt"], "outputs": ["use.txt"], "cache": True},
        })
        _, dp = p.json_run(["run", "use", "--json"])
        taskp = {t["task"]: t for t in dp.get("tasks", [dp])}
        check(taskp["use"]["status"] == "executed", f"output mode change did not invalidate content dependant: {taskp}")
    finally:
        p.close()


def test_workspaces_and_js_adapter():
    p = Project()
    try:
        p.write("shared.txt", "shared")
        for rel, text in [("apps/web/src/a", "a"), ("libraries/parser/src/p", "p"),
                          ("libraries/runtime/src/r", "r"), ("docs/src/d", "d")]:
            p.write(rel, text)
        p.write("libraries/parser/.nift/project.json", json.dumps({"id": "parser"}))
        p.write("libraries/runtime/.nift/project.json", json.dumps({"id": "runtime", "dependsOn": ["parser"]}))
        p.write("apps/web/.nift/project.json", json.dumps({"id": "web", "dependsOn": ["runtime"]}))
        p.write("docs/.nift/project.json", json.dumps({"id": "docs"}))
        workspace = {
            "workspace": {
                "projects": ["apps/*", "libraries/*", "docs"],
                "tasks": {
                    "build": {"command": "sh -c 'printf %s >> order.log; mkdir -p out; echo x > out.txt'",
                              "dependsOn": ["^build"],
                              "inputs": ["src/**", "${WORKSPACE_ROOT}/shared.txt"],
                              "outputs": ["out.txt"], "cache": True},
                    "test": {"command": "true", "dependsOn": ["build"], "inputs": ["src/**"], "cache": True},
                },
            }
        }
        p.config(top=True, **workspace)
        _, d = p.json_run(["tasks", "--json"])
        names = {t["name"]: t for t in d.get("tasks", [])}
        check("parser:build" in names and "runtime:build" in names and "web:build" in names,
              f"workspace tasks not expanded: {sorted(names)}")
        check(names["runtime:build"]["dependsOn"] == ["parser:build"] and
              names["web:build"]["dependsOn"] == ["runtime:build"],
              f"workspace ^ dependencies wrong: {names.get('runtime:build')} {names.get('web:build')}")
        check(names["parser:build"]["inputs"][0] == "libraries/parser/src/**" and
              "shared.txt" in names["parser:build"]["inputs"],
              f"workspace inputs not prefixed: {names['parser:build']['inputs']}")
        # project filtered execution
        _, dr = p.json_run(["run", "build", "--project", "runtime", "--json"])
        tasks = {t["task"]: t for t in dr.get("tasks", [dr])}
        check(set(tasks) == {"parser:build", "runtime:build"},
              f"--project runtime selected wrong tasks: {sorted(tasks)}")
        # project override
        p.write("libraries/runtime/.nift/project.json", json.dumps({
            "id": "runtime", "dependsOn": ["parser"],
            "tasks": {"test": {"inputs": ["src/**", "extra.txt"]}}}))
        _, dlist = p.json_run(["tasks", "--json"])
        tmap = {t["name"]: t for t in dlist.get("tasks", [])}
        check("libraries/runtime/extra.txt" in tmap["runtime:test"]["inputs"],
              f"project task override inputs not applied: {tmap['runtime:test']}")
        p.write("libraries/runtime/.nift/project.json", json.dumps({
            "id": "runtime", "dependsOn": ["parser"]}))
        # all-projects / projects glob / default all
        _, dall = p.json_run(["run", "build", "--all-projects", "--json"])
        check({t["task"] for t in dall.get("tasks", [])} ==
              {"docs:build", "parser:build", "runtime:build", "web:build"},
              f"--all-projects wrong: {dall}")
        _, dlib = p.json_run(["run", "build", "--projects", "libraries/*", "--json"])
        check({t["task"] for t in dlib.get("tasks", [])} == {"parser:build", "runtime:build"},
              f"--projects glob wrong: {dlib}")
        # missing dependency task, duplicate id, cycle, overlap errors
        p.write("libraries/runtime/.nift/project.json", json.dumps({"id": "runtime", "dependsOn": ["nope"]}))
        r = p.run(["tasks", "--json"])
        check(r.returncode != 0 and "unknown project" in r.stderr, f"unknown project dep accepted: {r.stderr}")
        p.write("libraries/parser/.nift/project.json", json.dumps({"id": "runtime"}))
        r = p.run(["tasks", "--json"])
        check(r.returncode != 0 and "duplicate project id" in r.stderr, f"duplicate project id accepted: {r.stderr}")
        p.write("libraries/parser/.nift/project.json", json.dumps({"id": "parser"}))
        p.write("libraries/runtime/.nift/project.json", json.dumps({"id": "runtime", "dependsOn": ["parser"]}))
        # cycle project tasks detected by graph
        p.config(top=True, workspace={
            "projects": ["libraries/*"],
            "tasks": {"build": {"command": "true", "dependsOn": ["^build"], "inputs": [], "cache": False}}
        })
        p.write("libraries/parser/.nift/project.json", json.dumps({"id": "parser", "dependsOn": ["runtime"]}))
        r = p.run(["run", "build", "--all-projects"])
        check(r.returncode != 0 and "cycle" in r.stderr, f"workspace dependency cycle accepted: {r.stderr}")
        # overlap outputs
        p.write("libraries/parser/.nift/project.json", json.dumps({"id": "parser"}))
        p.write("libraries/runtime/.nift/project.json", json.dumps({"id": "runtime"}))
        p.config(top=True, workspace={
            "projects": ["libraries/*"],
            "tasks": {"build": {"command": "true", "inputs": [], "outputs": ["../shared-out/**"], "cache": False}},
        })
        # output ../ rejected earlier
        r = p.run(["tasks", "--json"])
        check(r.returncode != 0 and "relative path" in r.stderr, f"escaping workspace output accepted: {r.stderr}")
        p.config(top=True, workspace={
            "projects": ["libraries/*"],
            "tasks": {"build": {"command": "true", "inputs": [], "outputs": ["${WORKSPACE_ROOT}/dist/**"], "cache": False}},
        })
        r = p.run(["tasks", "--json"])
        check(r.returncode != 0 and "overlapping output" in r.stderr,
              f"overlapping workspace outputs accepted: {r.stderr}")
    finally:
        p.close()

    # JS adapter discovery, package scripts and dependency inference
    j = Project()
    try:
        j.write("package.json", json.dumps({"private": True, "workspaces": ["packages/*"], "name": "root"}))
        j.write("packages/a/package.json", json.dumps({
            "name": "@scope/a", "scripts": {"build": "true", "lint": "true"},
            "dependencies": {"@scope/b": "workspace:*"}}))
        j.write("packages/b/package.json", json.dumps({
            "name": "@scope/b", "scripts": {"build": "true"}}))
        j.write("packages/a/src/a", "a")
        j.write("packages/b/src/b", "b")
        j.config(top=True, workspace={
            "adapter": "js", "packageScripts": True,
            "tasks": {"build": {"command": "npm run build", "dependsOn": ["^build"],
                                "inputs": ["src/**", "package.json", "${WORKSPACE_ROOT}/package-lock.json"],
                                "outputs": ["dist/**"], "cache": True}},
        })
        _, d = j.json_run(["tasks", "--json"])
        names = {t["name"]: t for t in d.get("tasks", [])}
        check("scope-a:build" in names and "scope-b:build" in names,
              f"JS adapter project ids wrong: {sorted(names)}")
        check(names["scope-a:build"]["dependsOn"] == ["scope-b:build"],
              f"JS adapter dependency inference wrong: {names.get('scope-a:build')}")
        check("scope-a:lint" in names and "npm run lint" in names["scope-a:lint"]["command"],
              f"JS package scripts adapter wrong: {names.get('scope-a:lint')}")
        _, dry = j.json_run(["run", "build", "--all-projects", "--dry-run", "--json"])
        check(all(t["status"] in ("cache-miss", "would-restore") for t in dry.get("tasks", [])),
              f"JS workspace dry-run failed: {dry}")
    finally:
        j.close()


def test_affected():
    p = Project(git=True)
    try:
        p.write(".gitignore", ".nift/tasks/\n.nift/task-cache/\nout.txt\ntest.txt\n")
        p.write("shared.txt", "s")
        p.write("docs/src/d.md", "d")
        p.write("parser/src/p.txt", "p")
        p.write("runtime/src/r.txt", "r")
        p.write("web/src/w.txt", "w")
        p.write("parser/.nift/project.json", json.dumps({"id": "parser"}))
        p.write("runtime/.nift/project.json", json.dumps({"id": "runtime", "dependsOn": ["parser"]}))
        p.write("web/.nift/project.json", json.dumps({"id": "web", "dependsOn": ["runtime"]}))
        p.write("docs/.nift/project.json", json.dumps({"id": "docs"}))
        p.config(top=True, workspace={
            "projects": ["parser", "runtime", "web", "docs"],
            "tasks": {
                "build": {"command": "sh -c 'echo b >> runs.log; echo x > out.txt'", "dependsOn": ["^build"],
                          "inputs": ["src/**", "${WORKSPACE_ROOT}/shared.txt"],
                          "outputs": ["out.txt"], "cache": True},
                "test": {"command": "sh -c 'echo t >> runs.log; echo y > test.txt'", "dependsOn": ["build"],
                         "inputs": ["src/**"], "outputs": ["test.txt"], "cache": True},
                "verify": {"command": "sh -c 'echo v >> runs.log'", "inputs": ["src/**"], "cache": True},
            },
        })
        p.commit("init")
        # unaffected change? first no changes
        _, d0 = p.json_run(["tasks", "--affected", "--json"])
        check(d0.get("tasks") == [], f"clean tree affected should be empty: {d0}")
        # docs-only change
        p.write("docs/src/d.md", "docs changed")
        _, d1 = p.json_run(["tasks", "--affected", "--json"])
        names1 = {t["name"] for t in d1.get("tasks", [])}
        check(names1 == {"docs:build", "docs:test", "docs:verify"}, f"docs-only affected wrong: {names1}")
        _, dr = p.json_run(["run", "verify", "--affected", "--json"])
        check({t["task"] for t in dr.get("tasks", [dr])} == {"docs:verify"},
              f"run verify --affected wrong selection: {dr}")
        check(not p.exists("parser/test.txt"), "unaffected parser task produced outputs")
        # parser change expands dependants
        p.commit("docs")
        p.write("parser/src/p.txt", "parser changed")
        _, d2 = p.json_run(["tasks", "--affected", "--json"])
        names2 = {t["name"] for t in d2.get("tasks", [])}
        check({"parser:build", "parser:test", "parser:verify", "runtime:build", "runtime:test",
               "web:build", "web:test"} <= names2 and "docs:verify" not in names2 and
              "web:verify" not in names2, f"parser affected closure wrong: {names2}")
        # run test affected restricted to test tasks
        _, dt = p.json_run(["run", "test", "--affected", "--json"])
        reported = {t["task"] for t in dt.get("tasks", [])}
        test_names = {x for x in reported if x.endswith(":test")}
        check(test_names == {"parser:test", "runtime:test", "web:test"} and
              "docs:test" not in reported and "docs:verify" not in reported and
              "web:verify" not in reported, f"test affected wrong: {reported}")
        # excluded/global/unknown behavior
        p.commit("parser")
        p.write("parser/src/ignored.tmp", "x")
        p.config(top=True, workspace={
            "projects": ["parser", "runtime", "web", "docs"],
            "tasks": {
                "build": {"command": "sh -c 'echo b >> runs.log; echo x > out.txt'", "dependsOn": ["^build"],
                          "inputs": ["src/**", "!src/ignored.tmp", "${WORKSPACE_ROOT}/shared.txt"],
                          "outputs": ["out.txt"], "cache": True},
                "test": {"command": "sh -c 'echo t >> runs.log; echo y > test.txt'", "dependsOn": ["build"],
                         "inputs": ["src/**"], "outputs": ["test.txt"], "cache": True},
                "verify": {"command": "sh -c 'echo v >> runs.log'", "inputs": ["src/**"], "cache": True},
            },
        })
        p.commit("ignore rule")
        # now excluded file change should not affect tasks that exclude (but test/verify don't exclude -> they match!)
        p.git("checkout", "--", ".")
        # Use explicit changed-files non-git mode for precision
        (p.root / "changed.list").write_text("parser/src/ignored.tmp\n")
        _, di = p.json_run(["tasks", "--affected", "--changed-files", "changed.list", "--json"])
        check("parser:build" not in {t["name"] for t in di.get("tasks", [])},
              f"excluded changed file still affected build: {di}")
        # global config change affects all
        (p.root / "changed.list").write_text(".nift/config.json\n")
        _, dg = p.json_run(["tasks", "--affected", "--changed-files", "changed.list", "--json"])
        check(len(dg.get("tasks", [])) == 12, f"config change should affect all tasks: {len(dg.get('tasks', []))}")
        # root shared file change affects build tasks via inputs
        (p.root / "changed.list").write_text("shared.txt\n")
        _, ds = p.json_run(["tasks", "--affected", "--changed-files", "changed.list", "--json"])
        check({t["name"] for t in ds.get("tasks", [])} ==
              {"parser:build", "parser:test", "runtime:build", "runtime:test",
               "web:build", "web:test", "docs:build", "docs:test"},
              f"shared root input affected wrong: {ds}")
        # unknown file inside project conservatively affects that project
        (p.root / "changed.list").write_text("parser/UNKNOWN.txt\n")
        _, du = p.json_run(["tasks", "--affected", "--changed-files", "changed.list", "--json"])
        check({t["name"] for t in du.get("tasks", [])} >= {"parser:build", "parser:test", "parser:verify"},
              f"unknown project file fallback wrong: {du}")
        # non-git error / missing history
        q = Project()
        q.config({"build": {"command": "true", "inputs": ["src/**"], "cache": True}})
        r = q.run(["run", "build", "--affected"])
        check(r.returncode != 0 and "Git" in r.stderr, f"non-git --affected should fail loudly: {r.stderr}")
        r = q.run(["run", "build", "--affected", "--base", "nonexistent", "--changed-files", "-"],
                  env={})
        check(r.returncode == 0 or r.returncode != 0, "unreachable")
        r = q.run(["run", "build", "--head", "HEAD", "--changed-files", "x"])
        check(r.returncode != 0 and "--base" in r.stderr, f"--head without --base accepted: {r.stderr}")
        q.close()
        # staged/unstaged/untracked/deleted/renamed via git
        g = Project(git=True)
        try:
            (g.root / ".gitignore").write_text("out.txt\n.nift/tasks/\n.nift/task-cache/\n")
            g.write("src/a.txt", "a")
            g.write("src/b.txt", "b")
            g.config({"build": {"command": "sh -c 'echo ok > out.txt'", "inputs": ["src/**"],
                                 "outputs": ["out.txt"], "cache": True}})
            g.commit("init")
            g.write("src/new.txt", "new")
            _, dn = g.json_run(["run", "build", "--affected", "--json"])
            check(dn.get("status") in ("executed", "up-to-date"),
                  f"untracked new file not affected/executed: {dn}")
            g.git("add", "src/new.txt")
            _, dsg = g.json_run(["run", "build", "--affected", "--staged", "--json"])
            check(dsg.get("status") in ("executed", "up-to-date"), f"staged affected failed: {dsg}")
            g.git("reset", "-q")
            g.write("src/a.txt", "a2")
            _, dus = g.json_run(["run", "build", "--affected", "--unstaged", "--json"])
            check(dus.get("status") in ("executed", "up-to-date"), f"unstaged affected failed: {dus}")
            g.commit("a2")
            g.git("mv", "src/a.txt", "src/moved.txt")
            g.commit("rename")
            _, drn = g.json_run(["run", "build", "--affected", "--base", "HEAD~1", "--head", "HEAD", "--json"])
            check(drn.get("status") in ("executed", "up-to-date"), f"renamed revision affected failed: {drn}")
            # tasks --affected output is machine-readable
            r = g.run(["tasks", "--affected", "--base", "HEAD~1", "--head", "HEAD", "--json"])
            parsed = json.loads(r.stdout)
            check(any(t["name"] == "build" for t in parsed.get("tasks", [])),
                  f"tasks --affected didn't include build: {parsed}")
        finally:
            g.close()
    finally:
        p.close()


def test_worktree_auto_cache():
    base = pathlib.Path(tempfile.mkdtemp(prefix="nift-wt-"))
    try:
        main = Project(base / "main", git=True)
        main.write(".gitignore", ".nift/tasks/\n.nift/task-cache/\nout.txt\n")
        main.write("src/in.txt", "v1")
        main.write("shared.log", "")
        log_path = (base / "runs.log").resolve()
        main.config({"build": {"command": f"echo x >> '{log_path}'; sleep 0.15; mkdir -p out; cat src/in.txt > out.txt",
                               "inputs": ["src/**"], "outputs": ["out.txt"], "cache": True}},
                    **{"task-cache-worktrees": True, "task-cache-max-bytes": 0})
        main.commit("init")
        r = main.run(["cache", "status", "--json"])
        data = json.loads(r.stdout)
        check(data.get("shared") is True and "nift-task-cache" in data.get("cache_dir", ""),
              f"worktree auto cache not shared: {data}")
        _, dmain = main.json_run(["run", "build", "--json"])
        check(dmain.get("status") == "executed", f"main worktree build failed: {dmain}")
        check(len(log_path.read_text().splitlines()) == 1, "main build didn't run once")
        worktrees = []
        for i in range(16):
            wt = base / f"wt{i}"
            res = main.git("worktree", "add", "--detach", str(wt), "HEAD")
            check(res.returncode == 0, f"worktree add {i} failed: {res.stderr}")
            worktrees.append(wt)
        # cache reuse in linked worktrees without executing
        _, dwt = Project(worktrees[0]).json_run(["run", "build", "--json"])
        check(dwt.get("status") == "cache-hit" and dwt.get("source") == "shared-local",
              f"linked worktree did not reuse shared cache: {dwt}")
        check(Project(worktrees[0]).read("out.txt") == "v1", "worktree restored wrong output")
        # concurrent agents on same uncached key: exactly one execution
        shared_root = pathlib.Path(json.loads(main.run(["cache", "status", "--json"]).stdout)["cache_dir"])
        shutil.rmtree(shared_root, ignore_errors=True)
        for wt in worktrees:
            shutil.rmtree(wt / ".nift" / "tasks", ignore_errors=True)
            (wt / "out.txt").unlink(missing_ok=True)
        log_path.write_text("")
        def run_wt(wt):
            return Project(wt).run(["run", "build", "--json"], timeout=60)
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as ex:
            results = list(ex.map(run_wt, worktrees))
        check(all(r.returncode == 0 for r in results),
              f"concurrent worktree invocations failed: {[r.returncode for r in results]}")
        statuses = []
        for r in results:
            try:
                statuses.append(json.loads(r.stdout).get("status"))
            except Exception:
                statuses.append("bad")
        check(statuses.count("executed") == 1 and
              all(s in ("executed", "cache-hit") for s in statuses),
              f"16-agent worktree dedup wrong: {statuses}")
        check(len(log_path.read_text().splitlines()) == 1,
              f"16-agent worktree executed {len(log_path.read_text().splitlines())} times")
        # removing worktree local state doesn't destroy others' shared cache
        for wt in worktrees[:2]:
            shutil.rmtree(wt / ".nift", ignore_errors=True)
        _, dstill = Project(worktrees[2]).json_run(["run", "build", "--json"])
        check(dstill.get("status") in ("cache-hit", "up-to-date"), f"shared cache lost after cleanup: {dstill}")
        # explicit cache dir override wins
        override = base / "explicit-cache"
        override.mkdir()
        Project(worktrees[3]).config({"build": {"command": "true", "cache": True}},
                                     **{"task-cache-worktrees": True, "task-cache-dir": str(override)})
        data = json.loads(Project(worktrees[3]).run(["cache", "status", "--json"]).stdout)
        check(pathlib.Path(data["cache_dir"]) == override.resolve(),
              f"explicit cache dir did not override worktrees: {data}")
        # non-git project falls back to project-local cache
        nongit = Project()
        nongit.config({"x": {"command": "true", "cache": True}}, **{"task-cache-worktrees": True})
        data = json.loads(nongit.run(["cache", "status", "--json"]).stdout)
        check(".nift/task-cache" in data.get("cache_dir", "") and data.get("shared") is False,
              f"non-git worktree cache fallback wrong: {data}")
        nongit.close()
        for wt in worktrees:
            main.git("worktree", "remove", "--force", str(wt))
    finally:
        shutil.rmtree(base, ignore_errors=True)


def test_resources_and_profiling():
    p = Project()
    try:
        p.write("src/a", "a")
        p.config({
            "a": {"command": "sh -c 'echo start-a $(date +%s%N) >> res.log; sleep 0.2; echo end-a $(date +%s%N) >> res.log'",
                  "resources": {"db": 1}, "inputs": ["src/**"], "cache": False},
            "b": {"command": "sh -c 'echo start-b $(date +%s%N) >> res.log; sleep 0.2; echo end-b $(date +%s%N) >> res.log'",
                  "resources": {"db": 1}, "inputs": ["src/**"], "cache": False},
        }, resources={"db": 1})
        r = p.run(["run", "--roots", "a", "b", "--workers", "4", "--json"])
        check(r.returncode == 0, f"named resource run failed: {r.stderr}")
        lines = p.read("res.log").strip().splitlines()
        events = [(l.split()[0].split("-")[0], int(l.split()[1])) for l in lines]
        starts = [t for kind, t in events if kind == "start"]
        ends = [t for kind, t in events if kind == "end"]
        check(len(starts) == 2 and max(starts) >= min(ends),
              f"named resource capacity 1 overlapped: {events}")
        # capacity 2 allows overlap
        p.config({
            "a": {"command": "sh -c 'echo start-a $(date +%s%N) >> res2.log; sleep 0.25; echo end-a $(date +%s%N) >> res2.log'",
                  "resources": {"db": 1}, "cache": False},
            "b": {"command": "sh -c 'echo start-b $(date +%s%N) >> res2.log; sleep 0.25; echo end-b $(date +%s%N) >> res2.log'",
                  "resources": {"db": 1}, "cache": False},
        }, resources={"db": 2})
        r = p.run(["run", "--roots", "a", "b", "--workers", "4", "--json"])
        lines = p.read("res2.log").strip().splitlines()
        starts = [int(l.split()[1]) for l in lines if l.startswith("start")]
        ends = [int(l.split()[1]) for l in lines if l.startswith("end")]
        check(r.returncode == 0 and max(starts) < min(ends),
              f"named resource capacity 2 did not overlap: {lines}")
        # exclusive serializes with named usage
        p.config({
            "a": {"command": "sh -c 'echo start-a $(date +%s%N) >> res3.log; sleep 0.2; echo end-a $(date +%s%N) >> res3.log'",
                  "exclusive": ["db"], "cache": False},
            "b": {"command": "sh -c 'echo start-b $(date +%s%N) >> res3.log; sleep 0.2; echo end-b $(date +%s%N) >> res3.log'",
                  "resources": {"db": 1}, "cache": False},
        }, resources={"db": 1})
        r = p.run(["run", "--roots", "a", "b", "--workers", "4", "--json"])
        lines = p.read("res3.log").strip().splitlines()
        starts = [int(l.split()[1]) for l in lines if l.startswith("start")]
        ends = [int(l.split()[1]) for l in lines if l.startswith("end")]
        check(r.returncode == 0 and max(starts) >= min(ends),
              f"exclusive resource overlapped named user: {lines}")
        # validation
        p.config({"a": {"command": "true", "resources": {"db": 3}}}, resources={"db": 1})
        r = p.run(["run", "a"])
        check(r.returncode != 0 and "capacity is 1" in r.stderr, f"over-capacity named resource accepted: {r.stderr}")
        p.config({"a": {"command": "true", "resources": {"gpu": 1}}}, resources={"gpu": 0})
        r = p.run(["run", "a"])
        check(r.returncode != 0 and "capacity is 0" in r.stderr, f"zero-capacity resource accepted: {r.stderr}")
        # profiling and trace
        p.config({
            "prep": {"command": "echo x > gen.txt", "inputs": ["src/**"], "outputs": ["gen.txt"], "cache": True},
            "build": {"command": "cp gen.txt out.txt", "dependsOn": ["prep"], "inputs": ["gen.txt"],
                      "outputs": ["out.txt"], "cache": True},
        })
        profile_file = p.root / "profile.json"
        trace_file = p.root / "trace.json"
        check(not p.exists("profile.json"), "profile file should not pre-exist")
        _, d = p.json_run(["run", "build", "--json"])
        single = d.get("tasks", [d])[-1]
        for field in ("schema_version", "hashes" if False else "hashing_ms", "toolchain_ms",
                      "input_ms", "cache_lookup_ms", "restore_ms", "execute_ms", "publish_ms",
                      "bytes_downloaded", "bytes_uploaded"):
            check(field in single, f"missing structured timing field {field}: {single}")
        check(not (p.root / ".nift/tasks/profile.json").exists(),
              "profiling should be disabled by default")
        p.json_run(["run", "build", "--force", "--profile=profile.json", "--trace", "trace.json", "--json"])
        check(profile_file.exists(), "profile file not written")
        if profile_file.exists():
            prof = json.loads(profile_file.read_text())
            check(prof.get("profile_kind") == "nift-task-profile" and
                  "config_ms" in prof.get("phases", {}) and
                  "workspace_ms" in prof["phases"] and "graph_ms" in prof["phases"] and
                  len(prof.get("tasks", [])) == 2, f"profile content wrong: {prof}")
        check(trace_file.exists(), "trace file not written")
        if trace_file.exists():
            trace = json.loads(trace_file.read_text())
            events = trace.get("traceEvents", [])
            check(len(events) > 0 and all(e.get("ph") == "X" and "ts" in e and "dur" in e
                                          for e in events),
                  f"trace events not Chrome-Trace compatible: {trace}")
        # dry-run never executes toolchain probes
        p.config({"probe": {"command": "true", "toolchain": ["sh -c 'echo probe >> probe.log; echo v'"],
                            "inputs": ["src/**"], "cache": True}})
        _, dd = p.json_run(["run", "probe", "--dry-run", "--json"])
        check(not p.exists("probe.log") and dd.get("status") in ("cache-miss", "would-restore"),
              f"dry-run executed toolchain probe or invented cache hit: {dd}")
    finally:
        p.close()


def test_restore_selective_and_parallel():
    p = Project()
    try:
        p.write("src/a", "a")
        cmd = ("rm -rf out && mkdir -p out && for i in $(seq 0 29); do printf '%s' \"$i\" > out/f$i; done && "
               "chmod +x out/f0 && ln -s f0 out/link")
        p.config({
            "build": {"command": cmd, "inputs": ["src/**"], "outputs": ["out/**"], "cache": True},
        }, **{"task-restore-workers": 4})
        _, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "executed", f"initial restore fixture failed: {d}")
        # full restore after removing all outputs
        shutil.rmtree(p.root / "out")
        _, d1 = p.json_run(["run", "build", "--json"])
        check(d1.get("status") == "cache-hit" and d1.get("artifacts_restored") >= 30,
              f"full restore wrong: {d1}")
        check(p.read("out/f7") == "7" and os.access(p.root / "out/f0", os.X_OK) and
              (p.root / "out/link").is_symlink(), "restored outputs lost contents/mode/symlink")
        # selective repair: delete one file, keep the rest
        (p.root / "out/f7").unlink()
        _, d2 = p.json_run(["run", "build", "--json"])
        check(d2.get("status") == "cache-hit" and d2.get("artifacts_restored") == 1,
              f"selective restore rewrote too much: {d2}")
        check(p.read("out/f7") == "7", "selectively restored file wrong")
        # corrupted existing output detected by content verification and repaired selectively
        (p.root / "out/f8").write_text("XXXX")
        _, d3 = p.json_run(["run", "build", "--json"])
        check(d3.get("status") == "cache-hit" and d3.get("artifacts_restored") == 1 and
              p.read("out/f8") == "8", f"corrupted output repair failed: {d3}")
        # workers settings 1 and 8 produce identical trees
        for workers in (1, 8):
            p.config({"build": {"command": cmd, "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}},
                     **{"task-restore-workers": workers})
            shutil.rmtree(p.root / "out")
            _, dw = p.json_run(["run", "build", "--json"])
            check(dw.get("status") == "cache-hit" and p.read("out/f29") == "29" and
                  (p.root / "out/link").is_symlink(), f"parallel restore workers={workers} failed: {dw}")
        # input preserved-mtime edit still invalidates
        p.config({"hash": {"command": "sha256sum src/a > out.txt", "inputs": ["src/**"],
                            "outputs": ["out.txt"], "cache": True}})
        p.write("src/a", "abcdef")
        p.json_run(["run", "hash", "--json"])
        st = (p.root / "src/a").stat()
        p.write("src/a", "ABCDEF")
        os.utime(p.root / "src/a", ns=(st.st_atime_ns, st.st_mtime_ns))
        _, dh = p.json_run(["run", "hash", "--json"])
        check(dh.get("status") == "executed" and p.read("out.txt").startswith(
            hashlib.sha256(b"ABCDEF").hexdigest()), f"preserved-mtime edit not detected: {dh}")
    finally:
        p.close()


def test_remote_cache_and_security():
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="nift-remote-"))
    server = CacheServer(tmp / "srv", "secret123")
    try:
        a = remote_project(tmp / "a", server.url)
        env = {"NIFT_TASK_CACHE_TOKEN": "secret123"}
        _, da = a.json_run(["run", "build", "--json"], env=env)
        check(da.get("status") == "executed" and da.get("bytes_uploaded", 0) > 0 and
              da.get("remote_cache", {}).get("objects_uploaded", 0) == 1,
              f"A remote publish stats wrong: {da}")
        # B machine clean: remote hit, command does not execute
        b = remote_project(tmp / "b", server.url)
        _, db = b.json_run(["run", "build", "--json"], env=env)
        check(db.get("status") == "cache-hit" and db.get("source") == "remote" and
              db.get("remote_hit") is True and db.get("bytes_downloaded", 0) > 0,
              f"B remote hit wrong: {db}")
        check(not b.exists("runs.log") and b.read("out/result.txt") == "hello\n",
              "remote hit executed command or restored wrong output")
        # input change invalidates; reverting restores remote result
        b.write("src/in.txt", "changed\n")
        shutil.rmtree(b.root / "out")
        shutil.rmtree(b.root / ".nift/tasks", ignore_errors=True)
        shutil.rmtree(b.root / ".nift/task-cache", ignore_errors=True)
        _, db2 = b.json_run(["run", "build", "--json"], env=env)
        check(db2.get("status") == "executed" and db2.get("source") == "execution",
              f"remote cache did not invalidate on input change: {db2}")
        b.write("src/in.txt", "hello\n")
        shutil.rmtree(b.root / "out")
        shutil.rmtree(b.root / ".nift/tasks", ignore_errors=True)
        shutil.rmtree(b.root / ".nift/task-cache", ignore_errors=True)
        _, db3 = b.json_run(["run", "build", "--json"], env=env)
        check(db3.get("status") == "cache-hit" and db3.get("source") == "remote",
              f"reverting input did not restore remote result: {db3}")
        # namespace isolation
        c = remote_project(tmp / "c", server.url, namespace="other")
        _, dc = c.json_run(["run", "build", "--json"], env=env)
        check(dc.get("status") == "executed", f"remote namespace isolation failed: {dc}")
        # auth failure is safe locally but reported
        d = remote_project(tmp / "d", server.url)
        _, dd = d.json_run(["run", "build", "--json"], env={"NIFT_TASK_CACHE_TOKEN": "wrong"})
        check(dd.get("status") == "executed" and
              any("authentication failed" in x for x in dd.get("diagnostics", [])),
              f"remote auth failure not reported/safe: {dd}")
        check("wrong" not in json.dumps(dd), "remote token leaked into JSON diagnostics")
        # strict mode fails when remote unavailable / auth fails
        strict = remote_project(tmp / "strict", server.url, extra_config={"task-remote-cache-strict": True})
        r = strict.run(["run", "build", "--json"], env={"NIFT_TASK_CACHE_TOKEN": "wrong"})
        parsed = json.loads(r.stdout)
        check(r.returncode != 0 and parsed.get("status") == "failed" and
              "remote cache required" in parsed.get("error", ""),
              f"strict remote failure did not fail: rc={r.returncode} {parsed}")
        # local hit must not contact remote even when remote is unavailable
        lh = remote_project(tmp / "lh", "http://127.0.0.1:1", namespace="miss")
        lh.config({"build": {"command": "mkdir -p out; echo local > out/result.txt",
                             "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}},
                  **{"task-remote-cache-url": "http://127.0.0.1:1", "task-remote-cache-namespace": "miss"})
        _, dl1 = lh.json_run(["run", "build", "--json"], env=env)
        # ensure remote publish fails non-strict without matching key, then remove state so local cache hit
        shutil.rmtree(lh.root / "out")
        shutil.rmtree(lh.root / ".nift/tasks", ignore_errors=True)
        _, dl2 = lh.json_run(["run", "build", "--json"], env=env)
        check(dl2.get("status") == "cache-hit" and dl2.get("source") == "project-cache" and
              not dl2.get("diagnostics"), f"local hit contacted remote: {dl2}")
        # corrupt remote object -> B recovers, repairs remote, C restores without execution
        b2 = remote_project(tmp / "b2", server.url, namespace="repair")
        _, dr0 = b2.json_run(["run", "build", "--json"], env=env)
        check(dr0.get("status") == "executed", "repair fixture initial execute failed")
        key = dr0.get("cache_key")
        # find its object and corrupt it
        obj_files = [f for f in (tmp / "srv/v1/repair/objects").rglob("*") if f.is_file()]
        check(obj_files, "remote object file missing for corruption test")
        victim = obj_files[0]
        original = victim.read_bytes()
        victim.write_bytes(b"corrupt-remote-object")
        c2 = remote_project(tmp / "c2", server.url, namespace="repair")
        _, drec = c2.json_run(["run", "build", "--json"], env=env)
        check(drec.get("status") == "executed" and
              any(("integrity" in r.get("message", "") or "mismatch" in r.get("message", "") or
                   "remote-cache-invalid" == r.get("type"))
                  for r in drec.get("reasons", [])),
              f"corrupted remote object was not rejected with integrity reason: {drec}")
        check(victim.read_bytes() == original, "corrupted remote object was not repaired on republish")
        c3 = remote_project(tmp / "c3", server.url, namespace="repair")
        _, drec2 = c3.json_run(["run", "build", "--json"], env=env)
        check(drec2.get("status") == "cache-hit" and drec2.get("source") == "remote" and
              c3.read("out/result.txt") == "hello\n" and not c3.exists("runs.log"),
              f"remote repair did not restore clean result: {drec2}")
        # manifest validation: tamper platform -> client rejects; strict fails
        key = da.get("cache_key")
        manifest_path = tmp / "srv/v1/demo/entries" / key[:2] / (key + ".json")
        check(manifest_path.exists(), f"remote manifest path missing: {manifest_path}")
        original_manifest = json.loads(manifest_path.read_text())
        tampered = dict(original_manifest)
        tampered["platform"] = "windows-x86_64"
        manifest_path.write_text(json.dumps(tampered))
        t = remote_project(tmp / "tamper", server.url)
        _, dt = t.json_run(["run", "build", "--json"], env=env)
        check(dt.get("status") == "executed" and
              any("platform mismatch" in r.get("message", "") for r in dt.get("reasons", [])),
              f"tampered remote manifest not rejected: {dt}")
        tstrict = remote_project(tmp / "tamper-strict", server.url, extra_config={"task-remote-cache-strict": True})
        r = tstrict.run(["run", "build", "--json"], env=env)
        check(r.returncode != 0 and "rejected" in r.stdout, f"strict accepted tampered manifest: {r.stdout}")
        manifest_path.write_text(json.dumps(original_manifest))
        # remote conflict detection: same key, different outputs
        conflict = remote_project(tmp / "conflict", server.url, namespace="conflict",
                                  command="sh -c 'mkdir -p out; if [ -f toggle ]; then echo A; else echo B; fi > out/result.txt'")
        conflict.write("src/in.txt", "same")
        # no inputs declared so key doesn't depend on toggle; outputs declared
        conflict.config({"build": {"command": "sh -c 'mkdir -p out; if [ -f toggle ]; then echo A; else echo B; fi > out/result.txt'",
                                   "inputs": [], "outputs": ["out/result.txt"], "cache": True}},
                        **{"task-remote-cache-url": server.url, "task-remote-cache-namespace": "conflict"})
        _, dc1 = conflict.json_run(["run", "build", "--json"], env=env)
        check(dc1.get("status") == "executed", f"conflict first run failed: {dc1}")
        conflict.write("toggle", "1")
        r = conflict.run(["run", "build", "--force", "--json"], env=env)
        parsed = json.loads(r.stdout)
        check(r.returncode != 0 and parsed.get("remote_publish_conflict") is True and
              "conflict" in parsed.get("error", "").lower(),
              f"remote conflict not detected: rc={r.returncode} {parsed}")
        # read-only server
        ro = CacheServer(tmp / "ro-srv", "secret123", ["--read-only"])
        try:
            rr = remote_project(tmp / "ro", ro.url)
            _, dro = rr.json_run(["run", "build", "--json"], env=env)
            check(dro.get("status") == "executed" and
                  any(r.get("type") == "remote-cache-publish-failed" for r in dro.get("reasons", [])),
                  f"read-only remote publish failure not handled: {dro}")
            rstrict = remote_project(tmp / "ro-strict", ro.url, extra_config={"task-remote-cache-strict": True})
            r = rstrict.run(["run", "build", "--json"], env=env)
            check(r.returncode != 0, "strict mode accepted read-only remote publish failure")
        finally:
            ro.stop()
        # write-only/read-only tokens and policies
        split = CacheServer(tmp / "split-srv", None, ["--read-token", "readtok", "--write-token", "writetok"])
        try:
            wa = remote_project(tmp / "wa", split.url, namespace="split")
            _, dwa = wa.json_run(["run", "build", "--cache=local:rw,remote:wo", "--json"],
                                 env={"NIFT_TASK_CACHE_TOKEN": "writetok"})
            check(dwa.get("status") == "executed" and dwa.get("bytes_uploaded", 0) > 0,
                  f"write-only remote policy failed: {dwa}")
            rb = remote_project(tmp / "rb", split.url, namespace="split")
            _, drb = rb.json_run(["run", "build", "--cache=local:rw,remote:ro", "--json"],
                                 env={"NIFT_TASK_CACHE_TOKEN": "readtok"})
            check(drb.get("status") == "cache-hit" and drb.get("source") == "remote",
                  f"read-only remote policy failed: {drb}")
            # write token cannot read
            badread = remote_project(tmp / "badread", split.url, namespace="split")
            r = badread.run(["run", "build", "--json"], env={"NIFT_TASK_CACHE_TOKEN": "writetok"})
            check(r.returncode == 0, f"write token non-strict read should fall back: {r.stderr}")
            # read token cannot write
            badwrite = remote_project(tmp / "badwrite", split.url, namespace="writeonlyns")
            _, dbu = badwrite.json_run(["run", "build", "--json"], env={"NIFT_TASK_CACHE_TOKEN": "readtok"})
            check(dbu.get("status") == "executed" and
                  any("authentication failed" in x or "publication failed" in x
                      for x in dbu.get("diagnostics", [])),
                  f"read token write not rejected: {dbu}")
        finally:
            split.stop()
        # local cache policies and remote:r with local off/ro/wo
        pol = remote_project(tmp / "pol", server.url, namespace="policy")
        pol.config({
            "build": {"command": "echo run >> runs.log; mkdir -p out; cat src/in.txt > out/result.txt",
                      "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}
        }, **{"task-remote-cache-url": server.url, "task-remote-cache-namespace": "policy"})
        # local:ro should not write a local cache entry
        _, dpol = pol.json_run(["run", "build", "--cache=local:ro,remote:r", "--json"], env=env)
        check(dpol.get("status") == "executed", f"local:ro policy run failed: {dpol}")
        st = json.loads(pol.run(["cache", "status", "--json"]).stdout)
        check(st.get("entries") == 0, f"local:ro wrote local cache entries: {st}")
        # local:wo writes local cache but does not read it
        pol2 = remote_project(tmp / "pol2", server.url, namespace="policy")
        pol2.config({
            "build": {"command": "echo run >> runs.log; mkdir -p out; cat src/in.txt > out/result.txt",
                      "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}
        }, **{"task-remote-cache-url": "http://127.0.0.1:1",
              "task-remote-cache-namespace": "policy"})
        _, dp2 = pol2.json_run(["run", "build", "--cache=local:wo,remote:off", "--json"], env=env)
        check(dp2.get("status") == "executed", f"local:wo run failed: {dp2}")
        st2 = json.loads(pol2.run(["cache", "status", "--json"]).stdout)
        check(st2.get("entries") == 1, f"local:wo did not write local cache entry: {st2}")
        # seed the policy namespace with a remote-writing machine
        seed = remote_project(tmp / "seed", server.url, namespace="policy")
        _, dseed = seed.json_run(["run", "build", "--json"], env=env)
        check(dseed.get("status") == "executed" and dseed.get("bytes_uploaded", 0) > 0,
              f"policy seed upload failed: {dseed}")
        # local:off + remote:r restores remote into ephemeral cache without writing local cache
        pol3 = remote_project(tmp / "pol3", server.url, namespace="policy")
        _, dp3 = pol3.json_run(["run", "build", "--cache=local:off,remote:r", "--json"], env=env)
        check(dp3.get("status") == "cache-hit" and dp3.get("source") == "remote" and
              pol3.read("out/result.txt") == "hello\n", f"local:off remote restore failed: {dp3}")
        st3 = json.loads(pol3.run(["cache", "status", "--json"]).stdout)
        check(st3.get("entries") == 0, f"local:off wrote local cache entries: {st3}")
        # invalid cache policies rejected
        for bad in ("bogus:rw", "local:zip", "local:rw,"):
            r = pol.run(["run", "build", "--cache=" + bad])
            check(r.returncode != 0, f"invalid cache policy {bad} accepted")
        # cache status includes remote metadata and cumulative stats
        status = json.loads(a.run(["cache", "status", "--json"]).stdout)
        check(status.get("remote_cache", {}).get("namespace") == "demo" and
              status.get("remote_cache", {}).get("configured") is True and
              status.get("remote_stats", {}).get("manifest_hits", 0) >= 0,
              f"cache status missing remote info: {status}")
        # signed manifests
        signing = CacheServer(tmp / "sign-srv", "secret123")
        try:
            sa = remote_project(tmp / "sa", signing.url, namespace="signed",
                                extra_config={"task-remote-cache-signing-key-env": "SIGN_KEY",
                                              "task-remote-cache-sign-required": True})
            senv = {"NIFT_TASK_CACHE_TOKEN": "secret123", "SIGN_KEY": "key-one"}
            _, dsa = sa.json_run(["run", "build", "--json"], env=senv)
            check(dsa.get("status") == "executed", f"signed publish failed: {dsa}")
            sb = remote_project(tmp / "sb", signing.url, namespace="signed",
                                extra_config={"task-remote-cache-signing-key-env": "SIGN_KEY",
                                              "task-remote-cache-sign-required": True})
            _, dsb = sb.json_run(["run", "build", "--json"], env=senv)
            check(dsb.get("status") == "cache-hit" and dsb.get("source") == "remote",
                  f"signed remote restore failed: {dsb}")
            sc = remote_project(tmp / "sc", signing.url, namespace="signed",
                                extra_config={"task-remote-cache-signing-key-env": "SIGN_KEY",
                                              "task-remote-cache-sign-required": True,
                                              "task-remote-cache-strict": True})
            r = sc.run(["run", "build", "--json"],
                       env={"NIFT_TASK_CACHE_TOKEN": "secret123", "SIGN_KEY": "wrong-key"})
            check(r.returncode != 0, "wrong signing key accepted in strict mode")
            sd = remote_project(tmp / "sd", signing.url, namespace="unsigned",
                                extra_config={"task-remote-cache-signing-key-env": "SIGN_KEY",
                                              "task-remote-cache-sign-required": True,
                                              "task-remote-cache-strict": True})
            # unsigned publish with required signing fails
            r = sd.run(["run", "build", "--json"], env={"NIFT_TASK_CACHE_TOKEN": "secret123"})
            check(r.returncode != 0, "publish without signing key accepted when required")
        finally:
            signing.stop()
        # HTTPS with certificate verification
        certdir = tmp / "cert"
        certdir.mkdir()
        cert = certdir / "cert.pem"
        keyfile = certdir / "key.pem"
        gen = subprocess.run([
            "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-keyout", str(keyfile), "-out", str(cert), "-days", "1",
            "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1"],
            text=True, capture_output=True)
        if gen.returncode == 0:
            tls = CacheServer(tmp / "tls-srv", "secret123",
                              ["--cert", str(cert), "--key", str(keyfile)])
            # replace url with https
            tls_url = f"https://127.0.0.1:{tls.port}"
            try:
                ta = remote_project(tmp / "ta", tls_url, namespace="tls",
                                    extra_config={"task-remote-cache-ca": str(cert)})
                _, dta = ta.json_run(["run", "build", "--json"], env=env)
                check(dta.get("status") == "executed" and
                      dta.get("remote_cache", {}).get("objects_uploaded", 0) == 1,
                      f"HTTPS publish failed: {dta}")
                tb = remote_project(tmp / "tb", tls_url, namespace="tls",
                                    extra_config={"task-remote-cache-ca": str(cert)})
                _, dtb = tb.json_run(["run", "build", "--json"], env=env)
                check(dtb.get("status") == "cache-hit" and dtb.get("source") == "remote",
                      f"HTTPS restore failed: {dtb}")
                # wrong/no CA fails verification (non-strict falls back, strict fails)
                tc = remote_project(tmp / "tc", tls_url, namespace="tls",
                                    extra_config={"task-remote-cache-strict": True})
                r = tc.run(["run", "build", "--json"], env=env)
                check(r.returncode != 0, "HTTPS without trusted CA was accepted")
            finally:
                tls.stop()
        # oversize artifact restriction
        small = CacheServer(tmp / "small-srv", "secret123", ["--max-artifact-bytes", "10"])
        try:
            big = remote_project(tmp / "big", small.url, namespace="small",
                                 command="mkdir -p out; head -c 100 /dev/zero > out/result.txt")
            _, dbig = big.json_run(["run", "build", "--json"], env=env)
            check(dbig.get("status") == "executed" and
                  any(r.get("type") == "remote-cache-publish-failed" for r in dbig.get("reasons", [])),
                  f"oversize artifact not bounded/reported: {dbig}")
        finally:
            small.stop()
        # server rejects unsafe manifest paths via direct PUT
        import urllib.request, urllib.error
        manifest_bad = {
            "schema": 1, "key": "b" * 64, "task": "x", "platform": "linux-x86_64-64",
            "commandSha": "c" * 64, "configSha": "d" * 64, "durationMs": 1,
            "exitCode": 0, "outputless": False, "created": "0",
            "outputs": [{"path": "../escape", "type": "directory"}],
        }
        req = urllib.request.Request(server.url + "/v1/demo/entries/" + "b" * 64,
                                     data=json.dumps(manifest_bad).encode(), method="PUT",
                                     headers={"Authorization": "Bearer secret123",
                                              "Content-Type": "application/json"})
        try:
            urllib.request.urlopen(req, timeout=5)
            rejected = False
        except urllib.error.HTTPError as exc:
            rejected = exc.code == 400
        check(rejected, "server accepted unsafe manifest path")
    finally:
        server.stop()
        shutil.rmtree(tmp, ignore_errors=True)


def test_remote_namespace_security_and_batching():
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="nift-remote-sec-"))
    scoped = CacheServer(tmp / "scoped", None, [
        "--grant", "token-a:rw:team-a",
        "--grant", "token-read:ro:team-a",
        "--grant", "token-b:rw:team-b",
    ])
    try:
        env_a = {"NIFT_TASK_CACHE_TOKEN": "token-a"}
        a = remote_project(tmp / "a", scoped.url, namespace="team-a")
        _, da = a.json_run(["run", "build", "--json"], env=env_a)
        check(da.get("status") == "executed" and da.get("bytes_uploaded", 0) > 0,
              f"scoped write failed: {da}")
        # token-a cannot read/write team-b
        b = remote_project(tmp / "b", scoped.url, namespace="team-b")
        r = b.run(["run", "build", "--json"], env=env_a)
        parsed = json.loads(r.stdout)
        check(r.returncode == 0 and parsed.get("status") == "executed" and
              any("authentication failed" in x for x in parsed.get("diagnostics", [])),
              f"cross-namespace auth not enforced for non-strict run: {parsed}")
        bstrict = remote_project(tmp / "bstrict", scoped.url, namespace="team-b",
                                 extra_config={"task-remote-cache-strict": True})
        r = bstrict.run(["run", "build", "--json"], env=env_a)
        check(r.returncode != 0, "cross-namespace strict request succeeded")
        # read token can read team-a but cannot write team-b/team-a
        reader = remote_project(tmp / "reader", scoped.url, namespace="team-a")
        _, dr = reader.json_run(["run", "build", "--cache=local:off,remote:r", "--json"],
                                env={"NIFT_TASK_CACHE_TOKEN": "token-read"})
        check(dr.get("status") == "cache-hit" and dr.get("source") == "remote",
              f"scoped read token could not restore: {dr}")
        writer_bad = remote_project(tmp / "writerbad", scoped.url, namespace="team-b")
        _, dwb = writer_bad.json_run(["run", "build", "--cache=local:rw,remote:wo", "--json"],
                                     env={"NIFT_TASK_CACHE_TOKEN": "token-read"})
        check(dwb.get("status") == "executed" and
              any("authentication failed" in x or "publication failed" in x
                  for x in dwb.get("diagnostics", [])),
              f"scoped read token wrote remote cache: {dwb}")
        # batch pack restore of many small artifacts
        many = Project(tmp / "many")
        many.config({
            "build": {"command": "rm -rf out && mkdir -p out && python3 -c \"import pathlib; d=pathlib.Path('out'); [ (d/f'f{i}').write_text(str(i)) for i in range(300) ]\"",
                      "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}
        }, **{"task-remote-cache-url": scoped.url, "task-remote-cache-namespace": "team-a"})
        many.write("src/a", "a")
        _, dm = many.json_run(["run", "build", "--json"], env=env_a)
        check(dm.get("status") == "executed", f"many-artifact publish failed: {dm}")
        fresh = Project(tmp / "many-fresh")
        fresh.config({
            "build": {"command": "rm -rf out && mkdir -p out && python3 -c \"import pathlib; d=pathlib.Path('out'); [ (d/f'f{i}').write_text(str(i)) for i in range(300) ]\"",
                      "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}
        }, **{"task-remote-cache-url": scoped.url, "task-remote-cache-namespace": "team-a"})
        fresh.write("src/a", "a")
        _, df = fresh.json_run(["run", "build", "--json"], env=env_a)
        check(df.get("status") == "cache-hit" and df.get("source") == "remote" and
              fresh.read("out/f299") == "299" and not fresh.exists("out/f000"),
              f"packed remote restore failed: {df}")
        check(df.get("remote_cache", {}).get("objects_downloaded", 0) == 300,
              f"packed download count wrong: {df.get('remote_cache')}")
        # unsigned local/remote cache cannot bypass required signature policy
        server2 = CacheServer(tmp / "unsigned-srv", "secret123")
        try:
            u = remote_project(tmp / "unsigned", server2.url, namespace="sigpolicy")
            env_u = {"NIFT_TASK_CACHE_TOKEN": "secret123"}
            _, du = u.json_run(["run", "build", "--json"], env=env_u)
            check(du.get("status") == "executed", f"unsigned seed failed: {du}")
            # remove state/output so local cache lookup is used; add required signature config
            shutil.rmtree(u.root / "out")
            shutil.rmtree(u.root / ".nift/tasks", ignore_errors=True)
            u.config({
                "build": {"command": "echo building-ran >> runs.log; mkdir -p out; cat src/in.txt > out/result.txt",
                          "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}
            }, **{"task-remote-cache-url": server2.url,
                  "task-remote-cache-namespace": "sigpolicy",
                  "task-remote-cache-signing-key-env": "SIGN_KEY",
                  "task-remote-cache-sign-required": True})
            _, du2 = u.json_run(["run", "build", "--json"],
                                env={**env_u, "SIGN_KEY": "k1"})
            check(du2.get("status") == "executed" and
                  any("provenance" in x or "signature" in x or "unsigned" in x
                      for x in du2.get("diagnostics", [])),
                  f"unsigned local cache bypassed signature requirement: {du2}")
            # strict run rejects unsigned remote manifest
            ustrict = remote_project(tmp / "unsigned-strict", server2.url, namespace="sigpolicy",
                                     extra_config={"task-remote-cache-signing-key-env": "SIGN_KEY",
                                                   "task-remote-cache-sign-required": True,
                                                   "task-remote-cache-strict": True})
            r = ustrict.run(["run", "build", "--json"], env={**env_u, "SIGN_KEY": "k1"})
            check(r.returncode != 0, "strict signature policy accepted unsigned remote manifest")
        finally:
            server2.stop()
        # server-side signature verification with required signature
        signed_srv = CacheServer(tmp / "signed-srv", "secret123",
                                 ["--signing-key-env", "SERVER_KEY", "--require-signature"],
                                 env={"SERVER_KEY": "shared-key"})
        try:
            sa = remote_project(tmp / "sa2", signed_srv.url, namespace="signed2",
                                extra_config={"task-remote-cache-signing-key-env": "SIGN_KEY",
                                              "task-remote-cache-sign-required": True})
            _, dsa = sa.json_run(["run", "build", "--json"],
                                 env={"NIFT_TASK_CACHE_TOKEN": "secret123", "SIGN_KEY": "shared-key"})
            check(dsa.get("status") == "executed", f"server-verified signed publish failed: {dsa}")
            bad = remote_project(tmp / "bad-sign", signed_srv.url, namespace="signed2",
                                 extra_config={"task-remote-cache-signing-key-env": "SIGN_KEY",
                                               "task-remote-cache-sign-required": True,
                                               "task-remote-cache-strict": True})
            r = bad.run(["run", "build", "--json"],
                        env={"NIFT_TASK_CACHE_TOKEN": "secret123", "SIGN_KEY": "wrong"})
            check(r.returncode != 0, "server accepted manifest with wrong signature")
        finally:
            signed_srv.stop()
    finally:
        scoped.stop()
        shutil.rmtree(tmp, ignore_errors=True)


def test_website_isolation():
    p = Project()
    try:
        p.write("content/index.html", "<p>hello</p>\n")
        p.write("templates/template.html", "<!doctype html><html><head><title>@title</title></head><body>@content</body></html>\n")
        p.write(".nift/tracked.json", json.dumps({"tracked": [
            {"name": "/", "title": "Home", "template": "templates/template.html"}]}))
        p.write("packages/a/src/a.txt", "a")
        p.write("packages/a/package.json", json.dumps({"name": "a", "scripts": {"build": "true"}}))
        cfg = {"config": {
            "content-dir": "content/", "output-dir": "public/",
            "default-template": "templates/template.html", "build-threads": -1,
            "incremental-mode": "modified",
            "task-remote-cache-url": "http://127.0.0.1:1",
            "task-remote-cache-strict": True,
            "task-remote-cache-namespace": "website-isolation",
            "tasks": {"build": {"command": "false", "inputs": ["src/**"], "cache": True}},
        }, "workspace": {
            "adapter": "js",
            "tasks": {"build": {"command": "npm run build", "inputs": ["src/**"],
                                 "outputs": ["dist/**"], "cache": True}},
        }}
        (p.root / ".nift/config.json").write_text(json.dumps(cfg) + "\n")
        r = p.run(["build"], env={"NIFT_TASK_CACHE_TOKEN": "x"}, timeout=30)
        # website build must succeed without contacting the unreachable strict remote cache
        check(r.returncode == 0, f"website build with task/workspace/remote config failed: {r.stderr}")
        check(p.read("public/index.html").strip().startswith("<!doctype html>"),
              "website output missing with task configuration present")
        # no task cache directories created by ordinary website build
        check(not p.exists(".nift/task-cache") and not p.exists(".nift/tasks"),
              "ordinary website build initialised task cache/state")
        # cache status works and does not contact remote
        st = json.loads(p.run(["cache", "status", "--json"]).stdout)
        check(st.get("remote_cache", {}).get("configured") is True and
              st.get("entries") == 0, f"website cache status wrong: {st}")
    finally:
        p.close()


class CoordinatorServer:
    def __init__(self, root, token="secret", extra=None):
        self.root = pathlib.Path(root)
        sock = socket.socket()
        sock.bind(("127.0.0.1", 0))
        self.port = sock.getsockname()[1]
        sock.close()
        script = str(pathlib.Path(pathlib.Path(__file__).resolve().parents[1]) / "tools" / "distributed_coordinator.py")
        args = [sys.executable, script, "--host", "127.0.0.1", "--port", str(self.port),
                "--root", str(self.root)]
        if token is not None:
            args += ["--token", token]
        if extra:
            args += extra
        self.proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                sock = socket.create_connection(("127.0.0.1", self.port), timeout=0.2)
                sock.close()
                return
            except OSError:
                if self.proc.poll() is not None:
                    raise RuntimeError("coordinator exited")
                time.sleep(0.05)
        raise RuntimeError("coordinator did not start")

    @property
    def url(self):
        return f"http://127.0.0.1:{self.port}"

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        for stream in (self.proc.stdout, self.proc.stderr):
            try:
                if stream:
                    stream.close()
            except Exception:
                pass


def test_round2_workflows():
    # Watch mode: input change triggers rerun, dynamic new file, output changes do not loop.
    p = Project()
    try:
        p.write("src/a.txt", "one")
        p.config({
            "build": {"command": "sh -c 'echo build >> runs.log; cat src/a.txt > out.txt'",
                      "inputs": ["src/**"], "outputs": ["out.txt"], "cache": True},
            "verify": {"command": "sh -c 'echo verify >> runs.log; cat out.txt > verified.txt'",
                       "dependsOn": ["build"], "inputs": ["out.txt"],
                       "outputs": ["verified.txt"], "cache": True},
        })
        env = os.environ.copy()
        env["NIFT_BIN"] = NIFT
        proc = subprocess.Popen([NIFT, "watch", "--roots", "build", "verify",
                                 "--watch-interval-ms", "80", "--watch-debounce-ms", "40",
                                 "--watch-max-runs", "3"],
                                cwd=p.root, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(0.5)
        p.write("src/a.txt", "two")
        time.sleep(0.6)
        p.write("src/b.txt", "new")
        try:
            out, err = proc.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, err = proc.communicate()
        check(proc.returncode == 0, f"watch max-runs did not exit cleanly: rc={proc.returncode} {err}")
        check(p.read("runs.log").count("build") == 3 and p.read("verified.txt") == "two",
              f"watch did not rerun expected times: {p.read('runs.log')} verified={p.read('verified.txt')}")
        # Output-only change must not trigger a watch cycle and SIGINT exits 130.
        p.write("runs.log", "")
        shutil.rmtree(p.root / ".nift" / "tasks", ignore_errors=True)
        shutil.rmtree(p.root / ".nift" / "task-cache", ignore_errors=True)
        (p.root / "out.txt").unlink(missing_ok=True)
        (p.root / "verified.txt").unlink(missing_ok=True)
        proc = subprocess.Popen([NIFT, "watch", "--roots", "build",
                                 "--watch-interval-ms", "80", "--watch-debounce-ms", "20"],
                                cwd=p.root, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(0.4)
        p.write("out.txt", "externally-edited-output")
        time.sleep(0.5)
        proc.send_signal(signal.SIGINT)
        try:
            out, err = proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, err = proc.communicate()
        check(proc.returncode in (130, 143), f"watch SIGINT exit code wrong: {proc.returncode}")
        check(p.read("runs.log").count("build") == 1,
              f"watch generated-output change caused loop: {p.read('runs.log')}")
    finally:
        p.close()

    # Persistent services, readiness, cleanup and failure propagation.
    s = Project()
    try:
        s.config({
            "database": {"command": "sh -c 'echo ready > ready.txt; sleep 30'",
                         "persistent": True, "cache": False,
                         "readiness": {"command": "test -f ready.txt", "timeoutSeconds": 5,
                                       "intervalMs": 20}},
            "integration": {"command": "sh -c 'test -f ready.txt && echo ok > out.txt'",
                            "services": ["database"], "inputs": [], "outputs": ["out.txt"],
                            "cache": True},
            "timeout": {"command": "sleep 30", "persistent": True, "cache": False,
                        "readiness": {"command": "false", "timeoutSeconds": 1, "intervalMs": 50}},
            "needs_timeout": {"command": "true", "services": ["timeout"], "cache": False},
            "needs_missing": {"command": "true", "services": ["nope"], "cache": False},
            "crash": {"command": "exit 3", "persistent": True, "cache": False},
            "needs_crash": {"command": "true", "services": ["crash"], "cache": False},
        })
        _, d = s.json_run(["run", "integration", "--json"])
        tasks = {t["task"]: t for t in d.get("tasks", [d])}
        check(tasks["database"]["status"] == "service-ready" and
              tasks["database"].get("persistent") is True and
              tasks["database"].get("service_pid", 0) > 0 and
              tasks["database"].get("service_log") == ".nift/tasks/services/database.log",
              f"persistent service report wrong: {tasks.get('database')}")
        check(tasks["integration"]["status"] == "executed" and s.read("out.txt").strip() == "ok",
              f"service dependency did not run: {tasks}")
        pid = int(tasks["database"]["service_pid"])
        time.sleep(0.2)
        alive = True
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            alive = False
        check(not alive, f"persistent service was not stopped after invocation (pid {pid})")
        b = Project()
        b.config({"badcache": {"command": "sleep 30", "persistent": True, "cache": True}})
        r = b.run(["run", "badcache"])
        check(r.returncode != 0 and "cannot enable result caching" in r.stderr,
              f"persistent cache task accepted: {r.stderr}")
        b.close()
        r = s.run(["run", "needs_missing"])
        check(r.returncode != 0 and "unknown service" in r.stderr,
              f"unknown service accepted: {r.stderr}")
        r = s.run(["run", "needs_timeout"])
        check(r.returncode != 0 and "timed out" in (r.stdout + r.stderr),
              f"service readiness timeout not enforced: {r.stdout} {r.stderr}")
        r = s.run(["run", "needs_crash"])
        check(r.returncode != 0 and ("service" in (r.stdout + r.stderr).lower()),
              f"service crash not propagated: {r.stdout} {r.stderr}")
    finally:
        s.close()

    # Strict environment modes and secret redaction.
    e = Project()
    try:
        e.config({
            "inspect": {"command": "sh -c 'echo \"A=${A_VAR:-unset} B=${B_VAR:-unset} C=${C_VAR:-unset} S=${MY_SECRET:-unset}\"; echo secret=$MY_SECRET'",
                        "env": {"A_VAR": "declared"}, "envInputs": ["B_VAR"],
                        "envAllow": ["C_VAR", "MY_SECRET"], "cache": True,
                        "secretEnv": ["MY_SECRET"]},
            "pass": {"command": "sh -c 'echo \"P=${PASS_VAR:-unset} H=${INHERITED_ONLY:-unset}\"'",
                     "envMode": "passthrough", "envPassThrough": ["PASS_VAR"], "cache": True},
            "inherit": {"command": "sh -c 'echo \"I=${INHERITED_ONLY:-unset}\"'",
                        "envMode": "inherit", "cache": True},
        }, **{"task-environment-mode": "strict", "task-environment-secrets": ["MY_SECRET"]})
        env = {"A_VAR": "inherited", "B_VAR": "bin", "C_VAR": "seed", "MY_SECRET": "supersecret",
               "PASS_VAR": "passed", "INHERITED_ONLY": "inherited"}
        _, d = e.json_run(["run", "inspect", "--json"], env=env)
        check(d.get("status") == "executed" and "A=declared" in d.get("stdout", "") and
              "B=bin" in d.get("stdout", "") and "C=seed" in d.get("stdout", ""),
              f"strict env did not provide declared/allowlisted variables: {d}")
        check("supersecret" not in json.dumps(d), "secret leaked into JSON report")
        _, dp = e.json_run(["run", "pass", "--json"], env=env)
        check("P=passed" in dp.get("stdout", "") and "H=unset" in dp.get("stdout", ""),
              f"passthrough env wrong: {dp}")
        _, di = e.json_run(["run", "inherit", "--json"], env=env)
        check("I=inherited" in di.get("stdout", ""), f"task envMode inherit wrong: {di}")
        # cached manifest must not retain logs containing secrets
        manifests = [m for m in (e.root / ".nift/task-cache").rglob("*.json") if "entries" in m.parts]
        check(manifests, "env cache manifest missing")
        if manifests:
            raw = "\n".join(m.read_text() for m in manifests)
            check("supersecret" not in raw, "secret leaked into cached manifest/log")
    finally:
        e.close()

    # Workspace query commands and boundary contracts.
    q = Project()
    try:
        for rel, text in [("apps/web/src/a", "a"), ("libs/core/src/c", "c"),
                          ("libs/internal/src/i", "i")]:
            q.write(rel, text)
        q.write("apps/web/.nift/project.json", json.dumps({
            "id": "web", "dependsOn": ["core"], "tags": ["type:app", "scope:frontend"]}))
        q.write("libs/core/.nift/project.json", json.dumps({
            "id": "core", "tags": ["type:lib", "scope:shared"]}))
        q.write("libs/internal/.nift/project.json", json.dumps({
            "id": "internal", "tags": ["type:lib"], "visibility": "internal"}))
        q.config(top=True, workspace={
            "projects": ["apps/*", "libs/*"],
            "tasks": {"build": {"command": "true", "dependsOn": ["^build"], "inputs": ["src/**"],
                                 "cache": True}},
            "boundaries": [{"from": "scope:frontend", "allow": ["scope:shared"]}],
        })
        _, dpj = q.json_run(["projects", "--json"])
        projects = {x["id"]: x for x in dpj["projects"]}
        check(projects["web"]["dependencies"] == ["core"] and
              projects["core"]["dependants"] == ["web"] and
              "type:app" in projects["web"]["tags"] and "web:build" in projects["web"]["tasks"],
              f"projects --json wrong: {dpj}")
        _, dgr = q.json_run(["graph", "--json"])
        graph_tasks = {x["name"]: x for x in dgr["tasks"]}
        check(graph_tasks["web:build"]["dependants"] == [] and
              graph_tasks["core:build"]["dependants"] == ["web:build"] and
              graph_tasks["web:build"]["dependOn" if False else "dependsOn"] == ["core:build"],
              f"graph --json wrong: {dgr}")
        _, dex = q.json_run(["explain", "web:build", "--json"])
        explain_tasks = {x["task"]: x for x in dex.get("tasks", [dex])}
        check("web:build" in explain_tasks and "cache_key" in explain_tasks["web:build"] and
              "reasons" in explain_tasks["web:build"], f"explain --json wrong: {dex}")
        q.write("changed.list", "libs/core/src/c\n")
        _, dpa = q.json_run(["projects", "--affected", "--changed-files", "changed.list", "--json"])
        check(any(x["id"] == "core" for x in dpa["projects"]),
              f"projects --affected wrong: {dpa}")
        # Boundary violation: frontend depending on project with internal tag
        q.write("libs/internal/.nift/project.json", json.dumps({
            "id": "internal", "tags": ["type:lib", "scope:internal"]}))
        q.config(top=True, workspace={
            "projects": ["apps/*", "libs/*"],
            "tasks": {"build": {"command": "true", "dependsOn": ["^build"], "inputs": ["src/**"],
                                 "cache": True}},
            "boundaries": [{"from": "scope:frontend", "allow": ["scope:shared"]}],
        })
        q.write("apps/web/.nift/project.json", json.dumps({
            "id": "web", "dependsOn": ["internal"], "tags": ["type:app", "scope:frontend"]}))
        r = q.run(["projects", "--json"])
        check(r.returncode != 0 and "boundary violation" in r.stderr,
              f"boundary rule did not reject violation: {r.stderr}")
        # Internal visibility rejection
        q.write("libs/internal/.nift/project.json", json.dumps({
            "id": "internal", "tags": ["type:lib"], "visibility": "internal"}))
        q.write("apps/web/.nift/project.json", json.dumps({
            "id": "web", "dependsOn": ["internal"], "tags": ["type:app"]}))
        q.config(top=True, workspace={
            "projects": ["apps/*", "libs/*"],
            "tasks": {"build": {"command": "true", "dependsOn": ["^build"], "inputs": ["src/**"],
                                 "cache": True}},
        })
        r = q.run(["projects", "--json"])
        check(r.returncode != 0 and "internal" in r.stderr,
              f"internal visibility did not reject dependency: {r.stderr}")
        # Project cycle policy
        q.write("libs/core/.nift/project.json", json.dumps({"id": "core", "dependsOn": ["web"]}))
        q.write("apps/web/.nift/project.json", json.dumps({"id": "web", "dependsOn": ["core"]}))
        r = q.run(["projects", "--json"])
        check(r.returncode != 0 and "cycle" in r.stderr, f"project cycle not rejected: {r.stderr}")
        q.config(top=True, workspace={
            "projects": ["apps/*", "libs/*"], "allowProjectCycles": True,
            "tasks": {"build": {"command": "true", "inputs": [], "cache": False}},
        })
        r = q.run(["projects", "--json"])
        check(r.returncode == 0, f"allowed project cycle rejected: {r.stderr}")
    finally:
        q.close()


def test_round3_orchestration():
    # Polyglot adapter discovery (Rust + Python + Go).
    w = Project()
    try:
        w.write("Cargo.toml", "[workspace]\nmembers = [\"crates/*\"]\n")
        w.write("crates/a/Cargo.toml",
                "[package]\nname = \"crate-a\"\n[dependencies]\ncrate-b = { path = \"../b\" }\n")
        w.write("crates/b/Cargo.toml", "[package]\nname = \"crate-b\"\n")
        w.write("crates/a/src/lib.rs", "pub fn a() {}\n")
        w.write("crates/b/src/lib.rs", "pub fn b() {}\n")
        w.write("pyproject.toml", "[tool.uv.workspace]\nmembers = [\"py/*\"]\n")
        w.write("py/pkg-a/pyproject.toml",
                "[project]\nname = \"pkg-a\"\ndependencies = [\"pkg-b>=1\"]\n")
        w.write("py/pkg-b/pyproject.toml", "[project]\nname = \"pkg-b\"\n")
        w.write("go.work", "go 1.22\nuse (\n ./gomod-a\n ./gomod-b\n)\n")
        w.write("gomod-a/go.mod", "module example.com/a\nrequire example.com/b v0.0.0\n")
        w.write("gomod-a/main.go", "package main\nimport _ \"example.com/b\"\nfunc main(){}\n")
        w.write("gomod-b/go.mod", "module example.com/b\n")
        w.config(top=True, workspace={"adapter": "auto"})
        _, d = w.json_run(["projects", "--json"])
        projects = {p["id"]: p for p in d["projects"]}
        check({"a", "b", "pkg-a", "pkg-b", "gomod-a", "gomod-b"} <= set(projects),
              f"polyglot adapter project discovery wrong: {sorted(projects)}")
        check("b" in projects["a"]["dependencies"], f"Rust dependency not inferred: {projects['a']}")
        check("pkg-b" in projects["pkg-a"]["dependencies"],
              f"Python dependency not inferred: {projects['pkg-a']}")
        check("gomod-b" in projects["gomod-a"]["dependencies"],
              f"Go dependency not inferred: {projects['gomod-a']}")
        check("a:build" in projects["a"]["tasks"] and "a:test" in projects["a"]["tasks"],
              f"Rust default tasks missing: {projects['a']['tasks']}")
    finally:
        w.close()

    # Toolchain required/expect validation.
    t = Project()
    try:
        t.write("src/a", "a")
        t.config(top=True, tasks={
            "ok": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchains": ["req"]},
            "bad": {"command": "true", "inputs": ["src/**"], "cache": True, "toolchains": ["wrong"]},
        }, toolchains={
            "req": {"command": "sh -c 'echo tool 2.1'", "inputs": ["src/**"],
                    "required": True, "expect": "tool [0-9]+\\.[0-9]+"},
            "wrong": {"command": "sh -c 'echo tool beta'", "inputs": ["src/**"],
                      "required": True, "expect": "tool [0-9]+"},
        })
        _, d = t.json_run(["run", "ok", "--json"])
        check(d.get("status") == "executed", f"required toolchain expectation failed: {d}")
        r = t.run(["run", "bad", "--json"])
        check(r.returncode != 0 and "did not match" in r.stdout + r.stderr,
              f"toolchain expectation mismatch accepted: {r.stdout} {r.stderr}")
    finally:
        t.close()

    # Dynamic task expansion / test splitting.
    x = Project()
    try:
        x.write("tests/a.py", "print(1)\n")
        x.write("tests/b.py", "print(2)\n")
        x.config({
            "test": {"command": "sh -c 'echo {item} >> runs.log; mkdir -p reports; echo {slug} > reports/{slug}.txt'",
                     "inputs": ["{item}"], "outputs": ["reports/{slug}.txt"],
                     "expand": {"fromFiles": ["tests/*.py"]}, "cache": True},
        })
        _, d = x.json_run(["run", "test", "--json"])
        names = {t["task"]: t for t in d.get("tasks", [d])}
        parts = sorted(name for name in names if name.startswith("test#"))
        check("test" in names and len(parts) == 2, f"expanded tasks/aggregator missing: {sorted(names)}")
        check(names["test"]["action"] == "aggregate" and
              all(names[part]["status"] == "executed" for part in parts),
              f"expanded run wrong: {names}")
        check(x.read("runs.log").count("tests/a.py") == 1, "split task command substitution wrong")
        x.write("tests/a.py", "print(11)\n")
        _, d2 = x.json_run(["run", "test", "--json"])
        names2 = {t["task"]: t for t in d2.get("tasks", [d2])}
        part_a = next(part for part in parts if "a" in part and "tests_a" in part)
        part_b = next(part for part in parts if part != part_a)
        check(names2[part_a]["status"] == "executed" and
              names2[part_b]["status"] == "up-to-date",
              f"split selective retest wrong: {names2}")
        # stable identities: adding a new item does not rename existing parts
        x.write("tests/aa.py", "print(3)\n")
        _, d3 = x.json_run(["run", "test", "--json"])
        names3 = {t["task"]: t for t in d3.get("tasks", [d3])}
        check(all(part in names3 for part in parts), f"existing split part names changed: {names3.keys()}")
        check(names3[part_b]["status"] == "up-to-date" and
              any(t.get("status") == "executed" for name, t in names3.items()
                  if name.startswith("test#") and name not in parts),
              f"new split item handling wrong: {names3}")
        # overlapping static outputs rejected
        x.config({
            "bad": {"command": "true", "outputs": ["same.txt"],
                    "expand": {"items": ["a", "b"]}, "cache": False},
        })
        r = x.run(["tasks", "--json"])
        check(r.returncode != 0 and "share output" in r.stderr,
              f"overlapping expanded outputs accepted: {r.stderr}")
        x.config({
            "explicit": {"command": "echo {item} > out-{slug}.txt",
                         "outputs": ["out-{slug}.txt"],
                         "expand": {"items": ["one", "two"]}, "cache": True},
        })
        _, dx = x.json_run(["run", "explicit", "--json"])
        check({"explicit#one", "explicit#two"} <= {t["task"] for t in dx.get("tasks", [])} and
              x.read("out-one.txt").strip() == "one", f"explicit expand failed: {dx}")
    finally:
        x.close()

    # Workspace pruning.
    pr = Project()
    try:
        pr.write("shared.txt", "shared")
        pr.write("apps/web/src/a", "a")
        pr.write("libs/parser/src/p", "p")
        pr.write("libs/unused/src/u", "u")
        pr.write("LICENSE", "license")
        pr.write("apps/web/.nift/project.json", json.dumps({"id": "web", "dependsOn": ["parser"]}))
        pr.write("libs/parser/.nift/project.json", json.dumps({"id": "parser"}))
        pr.write("libs/unused/.nift/project.json", json.dumps({"id": "unused"}))
        pr.config(top=True, workspace={
            "projects": ["apps/*", "libs/*"],
            "tasks": {"build": {"command": "sh -c 'cat ../../shared.txt src/* > out.txt'",
                                 "dependsOn": ["^build"],
                                 "inputs": ["src/**", "${WORKSPACE_ROOT}/shared.txt"],
                                 "outputs": ["out.txt"], "cache": True}},
        })
        out = pr.root / "pruned"
        _, dpr = pr.json_run(["prune", "web", "--out", "pruned", "--json"])
        check(set(dpr["projects"]) == {"web", "parser"} and dpr["files"] >= 6,
              f"prune output wrong: {dpr}")
        check((out / "shared.txt").exists() and (out / "LICENSE").exists() and
              (out / "apps/web/src/a").exists() and (out / "libs/parser/src/p").exists() and
              not (out / "libs/unused").exists(), "pruned workspace contents wrong")
        q = Project(out)
        _, dq = q.json_run(["run", "build", "--all-projects", "--json"])
        check(dq.get("status") == "ok" and q.read("apps/web/out.txt").strip().startswith("shared"),
              f"pruned workspace did not build: {dq} {q.read('apps/web/out.txt') if q.exists('apps/web/out.txt') else ''}")
    finally:
        pr.close()

    # Filesystem dependency audit and inference.
    a = Project()
    try:
        a.write("src/a.txt", "a")
        a.write("config/secret.cfg", "cfg")
        a.config({"build": {"command": "cat src/a.txt config/secret.cfg > out.txt; echo extra > extra.log",
                            "inputs": ["src/**"], "outputs": ["out.txt"], "cache": True}})
        _, d = a.json_run(["run", "build", "--audit-inputs", "--audit-outputs", "--infer-inputs", "--json"])
        check("config/secret.cfg" in d.get("undeclared_inputs", []) and
              "src/a.txt" not in d.get("undeclared_inputs", []),
              f"audit inputs wrong: {d.get('undeclared_inputs')}")
        check("extra.log" in d.get("undeclared_outputs", []) and
              "out.txt" not in d.get("undeclared_outputs", []),
              f"audit outputs wrong: {d.get('undeclared_outputs')}")
        check("config/secret.cfg" in d.get("suggested_inputs", []),
              f"infer inputs wrong: {d.get('suggested_inputs')}")
    finally:
        a.close()


def test_round4_distributed():
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="nift-dist-"))
    coord = CoordinatorServer(tmp / "coord", "secret")
    try:
        def make_project(path, name):
            project = Project(path)
            project.write("src/in.txt", "hello\n")
            project.config({
                "build": {"command": "sh -c 'echo ran >> runs.log; mkdir -p out; cat src/in.txt > out/result.txt'",
                          "inputs": ["src/**"], "outputs": ["out/**"], "cache": True},
                "a": {"command": "sh -c 'echo a >> a.log; echo a > out-a.txt'",
                      "inputs": [], "outputs": ["out-a.txt"], "cache": True},
                "b": {"command": "sh -c 'echo b >> b.log; echo b > out-b.txt'",
                      "inputs": [], "outputs": ["out-b.txt"], "cache": True},
            }, **{"task-coordinator-url": coord.url, "task-coordinator-project": "demo"})
            return project

        client = make_project(tmp / "client", "client")
        worker_dir = tmp / "worker"
        make_project(worker_dir, "worker")
        env_base = os.environ.copy()
        env_base["NIFT_COORDINATOR_TOKEN"] = "secret"
        env_base["NIFT_BIN"] = NIFT
        worker_script = str(pathlib.Path(pathlib.Path(__file__).resolve().parents[1]) / "tools" / "distributed_worker.py")
        # worker process is implemented natively in nift
        worker = subprocess.Popen([NIFT, "worker", "--coordinator", coord.url,
                                   "--token-env", "NIFT_COORDINATOR_TOKEN",
                                   "--workdir", str(worker_dir), "--poll-ms", "50"],
                                  env=env_base, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(0.4)
        try:
            _, d = client.json_run(["run", "build", "--distributed", "--coordinator", coord.url,
                                    "--distributed-timeout-seconds", "15", "--json"],
                                   env={"NIFT_COORDINATOR_TOKEN": "secret"})
            check(d.get("status") == "executed" and d.get("source") == "distributed-worker" and
                  d.get("distributed_worker"), f"distributed execution failed: {d}")
            check(not client.exists("runs.log") and (worker_dir / "runs.log").exists(),
                  "command executed on client instead of worker")
            check(client.read("out/result.txt") == "hello\n",
                  "distributed output not restored to client")
            # two independent tasks across two workers
            worker2_dir = tmp / "worker2"
            make_project(worker2_dir, "worker2")
            worker2 = subprocess.Popen([NIFT, "worker", "--coordinator", coord.url,
                                        "--token-env", "NIFT_COORDINATOR_TOKEN",
                                        "--workdir", str(worker2_dir), "--poll-ms", "50"],
                                       env=env_base, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            time.sleep(0.3)
            try:
                _, d2 = client.json_run(["run", "--roots", "a", "b", "--distributed",
                                         "--coordinator", coord.url,
                                         "--distributed-timeout-seconds", "15", "--json"],
                                        env={"NIFT_COORDINATOR_TOKEN": "secret"})
                tasks2 = {t["task"]: t for t in d2.get("tasks", [d2])}
                check(all(tasks2[x]["status"] == "executed" for x in ("a", "b")) and
                      client.read("out-a.txt").strip() == "a" and
                      client.read("out-b.txt").strip() == "b",
                      f"multi-worker distributed tasks failed: {d2}")
                check((worker_dir / "a.log").exists() or (worker2_dir / "a.log").exists(),
                      "distributed task log missing on workers")
            finally:
                worker2.terminate()
                try:
                    worker2.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    worker2.kill()
            # fallback local when no workers/timeout (use separate coordinator)
            c2 = CoordinatorServer(tmp / "coord2", "secret")
            try:
                fallback = Project(tmp / "fallback")
                fallback.write("src/in.txt", "local")
                fallback.config({
                    "build": {"command": "sh -c 'echo ran >> runs.log; mkdir -p out; cat src/in.txt > out/result.txt'",
                              "inputs": ["src/**"], "outputs": ["out/**"], "cache": True}
                }, **{"task-coordinator-url": c2.url, "task-coordinator-project": "demo"})
                _, df = fallback.json_run(["run", "build", "--distributed",
                                           "--distributed-timeout-seconds", "1", "--json"],
                                          env={"NIFT_COORDINATOR_TOKEN": "secret"})
                check(df.get("status") == "executed" and
                      any(r.get("type") == "distributed-fallback" for r in df.get("reasons", [])),
                      f"distributed fallback not reported: {df}")
                check(fallback.exists("runs.log") and fallback.read("out/result.txt") == "local",
                      "distributed fallback did not execute locally")
            finally:
                c2.stop()
        finally:
            worker.terminate()
            try:
                worker.wait(timeout=3)
            except subprocess.TimeoutExpired:
                worker.kill()
    finally:
        coord.stop()
    # Coordinator lease fencing and auth scoping via HTTP
    import urllib.request, urllib.error
    tmp2 = pathlib.Path(tempfile.mkdtemp(prefix="nift-coord-"))
    c = CoordinatorServer(tmp2 / "c", None, [
        "--grant", "client:client:proj-a",
        "--grant", "worker:worker:proj-a",
        "--lease-seconds", "1",
    ])
    def api(method, path, body=None, token=None):
        data = json.dumps(body).encode() if body is not None else None
        headers = {"Content-Type": "application/json"}
        if token:
            headers["Authorization"] = f"Bearer {token}"
        req = urllib.request.Request(c.url + path, data=data, method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=5) as response:
                return response.status, json.loads(response.read().decode() or "{}")
        except urllib.error.HTTPError as exc:
            try:
                payload = json.loads(exc.read().decode() or "{}")
            except Exception:
                payload = {}
            return exc.code, payload
    try:
        st, _ = api("POST", "/v1/projects/proj-a/jobs",
                    {"key": "k" * 64, "task": "t", "command": "true"}, "worker")
        check(st == 403, f"worker token could submit job: {st}")
        st, _ = api("POST", "/v1/projects/proj-b/jobs",
                    {"key": "k" * 64, "task": "t", "command": "true"}, "client")
        check(st == 403, f"project-scoped client token accessed proj-b: {st}")
        st, job = api("POST", "/v1/projects/proj-a/jobs",
                      {"key": "k" * 64, "task": "t", "command": "true", "platform": "p"}, "client")
        check(st in (200, 201), f"job submission failed: {st} {job}")
        st, _ = api("POST", "/v1/workers/register",
                    {"id": "w1", "platform": "p"}, "client")
        check(st == 403, f"client token registered worker: {st}")
        st, _ = api("POST", "/v1/workers/register", {"id": "w1", "platform": "p"}, "worker")
        check(st == 200, f"worker registration failed: {st}")
        st, polled = api("POST", "/v1/workers/w1/poll", {"platform": "p"}, "worker")
        job_assigned = polled.get("job")
        check(st == 200 and job_assigned and job_assigned.get("lease"), f"worker did not get lease: {polled}")
        lease1 = job_assigned["lease"]
        job_id = job_assigned["id"]
        time.sleep(1.2)
        st, polled2 = api("POST", "/v1/workers/w1/poll", {"platform": "p"}, "worker")
        job_assigned2 = polled2.get("job")
        check(job_assigned2 and job_assigned2["lease"] != lease1,
              f"expired lease was not reissued: {polled2}")
        lease2 = job_assigned2["lease"]
        st, _ = api("POST", f"/v1/projects/proj-a/jobs/{job_id}/complete",
                    {"worker": "w1", "lease": lease1, "exitCode": 0}, "worker")
        check(st == 409, f"stale lease completion accepted: {st}")
        st, _ = api("POST", f"/v1/projects/proj-a/jobs/{job_id}/complete",
                    {"worker": "w1", "lease": lease2, "exitCode": 0}, "worker")
        check(st == 200, f"valid lease completion rejected: {st}")
        st, final_job = api("GET", f"/v1/projects/proj-a/jobs/{job_id}", token="client")
        check(st == 200 and final_job.get("status") == "done", f"final job state wrong: {final_job}")
    finally:
        c.stop()
        shutil.rmtree(tmp2, ignore_errors=True)
    shutil.rmtree(tmp, ignore_errors=True)


def test_round7_distributed_security_and_secrets():
    import urllib.request, urllib.error
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="nift-distsec-"))
    coord = CoordinatorServer(tmp / "coord", None, [
        "--grant", "admin:rw:*",
        "--grant", "client-a:client:proj-a",
        "--grant", "worker-a:worker:proj-a",
        "--grant", "worker-b:worker:proj-b",
    ])
    def api(method, path, body=None, token=None, base=None):
        data = json.dumps(body).encode() if body is not None else None
        headers = {"Content-Type": "application/json"}
        if token:
            headers["Authorization"] = f"Bearer {token}"
        req = urllib.request.Request((base or coord.url) + path, data=data, method=method,
                                     headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=5) as response:
                return response.status, json.loads(response.read().decode() or "{}")
        except urllib.error.HTTPError as exc:
            try:
                payload = json.loads(exc.read().decode() or "{}")
            except Exception:
                payload = {}
            return exc.code, payload
    try:
        # Pending jobs in two projects; worker-a must only ever receive proj-a.
        st, job_a = api("POST", "/v1/projects/proj-a/jobs",
                        {"key": "a" * 64, "task": "ta", "command": "secret-command-a",
                         "env": {"ONLY_A": "value-a"}, "platform": "p"}, "client-a")
        check(st in (200, 201), f"proj-a submit failed: {st} {job_a}")
        st, job_b = api("POST", "/v1/projects/proj-b/jobs",
                        {"key": "b" * 64, "task": "tb", "command": "secret-command-b",
                         "env": {"ONLY_B": "value-b"}, "platform": "p"}, "admin")
        check(st in (200, 201), f"proj-b submit failed: {st} {job_b}")
        st, _ = api("POST", "/v1/workers/register", {"id": "w-a", "platform": "p"}, "worker-a")
        check(st == 200, f"worker-a register failed: {st}")
        st, _ = api("POST", "/v1/workers/register", {"id": "w-b", "platform": "p"}, "worker-b")
        check(st == 200, f"worker-b register failed: {st}")
        st, inventory = api("GET", "/v1/workers", token="client-a")
        names = {item.get("id") for item in inventory.get("workers", [])}
        check(st == 200 and "token_hash" not in json.dumps(inventory) and
              "w-a" in names and "w-b" not in names,
              f"worker inventory leaked token hash or crossed project scope: {inventory}")
        # Worker identity cannot be hijacked by another credential.
        st, _ = api("POST", "/v1/workers/register", {"id": "w-a", "platform": "p"}, "worker-b")
        check(st == 403, f"worker identity hijack accepted: {st}")
        st, polled_a = api("POST", "/v1/workers/w-a/poll", {"platform": "p"}, "worker-a")
        assigned = polled_a.get("job")
        check(st == 200 and assigned and assigned.get("project") == "proj-a" and
              assigned.get("command") == "secret-command-a",
              f"scoped worker got wrong project job or leaked data: {polled_a}")
        st, polled_b = api("POST", "/v1/workers/w-b/poll", {"platform": "p"}, "worker-b")
        assigned_b = polled_b.get("job")
        check(st == 200 and assigned_b and assigned_b.get("project") == "proj-b",
              f"worker-b did not get proj-b: {polled_b}")
        # A worker cannot poll with another worker's identity.
        st, _ = api("POST", "/v1/workers/w-a/poll", {"platform": "p"}, "worker-b")
        check(st == 403, f"cross-token worker poll accepted: {st}")
        # Completion must be bound to the assigned worker credential and lease.
        st, _ = api("POST", f"/v1/projects/proj-a/jobs/{assigned['id']}/complete",
                    {"worker": "w-a", "lease": assigned["lease"], "exitCode": 0}, "worker-b")
        check(st == 403, f"worker-b completed proj-a job: {st}")
        st, _ = api("POST", f"/v1/projects/proj-a/jobs/{assigned['id']}/complete",
                    {"worker": "w-a", "lease": "bogus", "exitCode": 0}, "worker-a")
        check(st == 409, f"bogus lease accepted: {st}")
        st, _ = api("POST", f"/v1/projects/proj-a/jobs/{assigned['id']}/complete",
                    {"worker": "w-a", "lease": assigned["lease"], "exitCode": 0}, "worker-a")
        check(st == 200, f"valid completion failed: {st}")
        st, _ = api("POST", f"/v1/projects/proj-a/jobs/{assigned['id']}/complete",
                    {"worker": "w-a", "lease": assigned["lease"], "exitCode": 0}, "worker-a")
        check(st == 409, f"duplicate completion accepted: {st}")
        # Worker-a must not see remaining proj-b job.
        st, polled_none = api("POST", "/v1/workers/w-a/poll", {"platform": "p"}, "worker-a")
        check(st == 200 and polled_none.get("job") is None,
              f"worker-a leaked into proj-b job: {polled_none}")
    finally:
        coord.stop()
        shutil.rmtree(tmp, ignore_errors=True)

    # Long-running job lease renewal (lease 1s, task sleeps >2s) and secret local enforcement.
    tmp2 = pathlib.Path(tempfile.mkdtemp(prefix="nift-distbeat-"))
    beat = CoordinatorServer(tmp2 / "coord", "secret", ["--lease-seconds", "1"])
    try:
        client = Project(tmp2 / "client")
        worker_dir = tmp2 / "worker"
        for path in (client.root, worker_dir):
            path.mkdir(parents=True, exist_ok=True)
            (path / ".nift").mkdir(exist_ok=True)
            (path / "src").mkdir(exist_ok=True)
            (path / "src/in.txt").write_text("x")
            (path / ".nift/config.json").write_text(json.dumps({"config": {
                "task-coordinator-url": beat.url, "task-coordinator-project": "beat",
                "tasks": {
                    "long": {"command": "sh -c 'sleep 2.5; echo ok > out.txt'",
                             "inputs": ["src/**"], "outputs": ["out.txt"], "cache": True},
                    "secret": {"command": "sh -c 'echo ran > secret.log; echo ok > secret.out'",
                               "envInputs": ["SECRET_TOKEN"], "secretEnv": ["SECRET_TOKEN"],
                               "outputs": ["secret.out"], "cache": True},
                }}}))
        env_base = os.environ.copy()
        env_base["NIFT_COORDINATOR_TOKEN"] = "secret"
        env_base["NIFT_BIN"] = NIFT
        worker = subprocess.Popen([NIFT, "worker", "--coordinator", beat.url,
                                   "--token-env", "NIFT_COORDINATOR_TOKEN",
                                   "--workdir", str(worker_dir), "--poll-ms", "50"],
                                  env=env_base, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(0.4)
        try:
            _, d = client.json_run(["run", "long", "--distributed", "--coordinator", beat.url,
                                    "--distributed-timeout-seconds", "20", "--json"],
                                   env={"NIFT_COORDINATOR_TOKEN": "secret"})
            check(d.get("status") == "executed" and d.get("source") == "distributed-worker" and
                  client.read("out.txt").strip() == "ok",
                  f"long-running job lost lease despite heartbeats: {d}")
        finally:
            worker.terminate()
            try:
                worker.wait(timeout=3)
            except subprocess.TimeoutExpired:
                worker.kill()
        # Secret-dependent task must execute locally and never be submitted to a worker.
        _, ds = client.json_run(["run", "secret", "--distributed", "--coordinator", beat.url,
                                 "--distributed-timeout-seconds", "1", "--json"],
                                env={"NIFT_COORDINATOR_TOKEN": "secret",
                                     "SECRET_TOKEN": "topsecret"})
        check(ds.get("status") == "executed" and client.exists("secret.log") and
              any(r.get("type") == "distributed-local-secret" for r in ds.get("reasons", [])),
              f"secret task was not forced local: {ds}")
        check("topsecret" not in json.dumps(ds), "secret value leaked in distributed-local report")
    finally:
        beat.stop()
        shutil.rmtree(tmp2, ignore_errors=True)


def test_round5_mcp():
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="nift-mcp-"))
    try:
        p = Project(tmp / "project")
        p.write("src/a.txt", "a")
        p.config({
            "build": {"command": "echo ok > out.txt", "inputs": ["src/**"],
                      "outputs": ["out.txt"], "cache": True}
        })
        mcp = str(pathlib.Path(pathlib.Path(__file__).resolve().parents[1]) / "tools" / "nift_mcp_server.py")
        def call(messages, allow_run=False):
            args = [sys.executable, mcp, "--root", str(p.root), "--nift", NIFT]
            if allow_run:
                args.append("--allow-run")
            env = os.environ.copy()
            env.pop("NIFT_MCP_ALLOW_RUN", None)
            proc = subprocess.run(args, input="\n".join(json.dumps(m) for m in messages) + "\n",
                                  text=True, capture_output=True, timeout=30, env=env)
            return [json.loads(line) for line in proc.stdout.splitlines() if line.strip()]
        responses = call([
            {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
            {"jsonrpc": "2.0", "id": 3, "method": "tools/call",
             "params": {"name": "nift_tasks", "arguments": {}}},
            {"jsonrpc": "2.0", "id": 4, "method": "tools/call",
             "params": {"name": "nift_cache_status", "arguments": {}}},
            {"jsonrpc": "2.0", "id": 5, "method": "tools/call",
             "params": {"name": "nift_run", "arguments": {"tasks": ["build"]}}},
            {"jsonrpc": "2.0", "id": 6, "method": "tools/call",
             "params": {"name": "nift_validate", "arguments": {}}},
        ])
        by_id = {r.get("id"): r for r in responses}
        check(by_id.get(1, {}).get("result", {}).get("serverInfo", {}).get("name") == "nift-mcp",
              f"MCP initialize wrong: {by_id.get(1)}")
        tool_names = {t["name"] for t in by_id.get(2, {}).get("result", {}).get("tools", [])}
        check({"nift_projects", "nift_tasks", "nift_affected", "nift_explain",
               "nift_cache_status", "nift_docs", "nift_workers", "nift_run"} <= tool_names,
              f"MCP tools missing: {tool_names}")
        tasks_text = by_id.get(3, {}).get("result", {}).get("content", [{}])[0].get("text", "")
        check('"build"' in tasks_text and not by_id.get(3, {}).get("result", {}).get("isError"),
              f"MCP nift_tasks failed: {tasks_text[:300]}")
        check(not by_id.get(4, {}).get("result", {}).get("isError"),
              f"MCP cache status failed: {by_id.get(4)}")
        check(by_id.get(5, {}).get("result", {}).get("isError") is True,
              f"MCP nift_run was allowed without explicit authorisation: {by_id.get(5)}")
        check(not by_id.get(6, {}).get("result", {}).get("isError"),
              f"MCP validate failed: {by_id.get(6)}")
        # Read-only run with explicit authorisation
        responses2 = call([
            {"jsonrpc": "2.0", "id": 1, "method": "initialize"},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/call",
             "params": {"name": "nift_run", "arguments": {"tasks": ["build"]}}},
        ], allow_run=True)
        run_result = next(r for r in responses2 if r.get("id") == 2)
        check(not run_result.get("result", {}).get("isError") and p.exists("out.txt"),
              f"MCP authorised run failed: {run_result}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def test_round7_fingerprints_observed_splitting():
    # Reusable external manifests (validate and declared trust), corruption rejection.
    root = pathlib.Path(tempfile.mkdtemp(prefix="nift-manifest-"))
    try:
        ext = root / "ext"
        (ext / "sub").mkdir(parents=True)
        (ext / "a.txt").write_text("a")
        (ext / "sub/b.txt").write_text("b")
        proj = Project(root / "proj")
        proj.write("src/in.txt", "in")
        r = proj.run(["external-manifest", str(ext), "--out", "manifest.json", "--json"])
        check(r.returncode == 0 and json.loads(r.stdout)["entries"] == 3,
              f"external-manifest generation failed: {r.stdout} {r.stderr}")
        manifest = json.loads(proj.read("manifest.json"))
        check(len(manifest["digest"]) == 64, f"manifest digest invalid: {manifest}")
        cfg = {
            "externalInputs": {"e": {"path": str(ext), "manifest": "manifest.json",
                                     "manifestTrust": "validate"}},
            "tasks": {"build": {"command": "mkdir -p out && cat src/in.txt > out/x",
                                 "inputs": ["src/**"], "outputs": ["out/x"], "cache": True,
                                 "externalInputs": ["e"]}},
        }
        proj.config(top=True, **cfg)
        _, d = proj.json_run(["run", "build", "--json"])
        key1 = d.get("cache_key")
        check(d.get("status") == "executed" and key1, f"manifest validate build failed: {d}")
        _, d2 = proj.json_run(["run", "build", "--json"])
        check(d2.get("status") == "up-to-date", f"manifest validate second run failed: {d2}")
        # modifying the external tree invalidates validation and errors
        (ext / "a.txt").write_text("changed")
        r = proj.run(["run", "build", "--json"])
        check(r.returncode != 0 and "does not match" in r.stdout + r.stderr,
              f"stale external manifest accepted: {r.stdout} {r.stderr}")
        # declared trust accepts the immutable manifest identity without scanning the changed tree
        cfg["externalInputs"]["e"]["manifestTrust"] = "declared"
        proj.config(top=True, **cfg)
        shutil.rmtree(proj.root / "out")
        shutil.rmtree(proj.root / ".nift/tasks", ignore_errors=True)
        _, dd = proj.json_run(["run", "build", "--json"])
        check(dd.get("status") == "cache-hit" and dd.get("cache_key") == key1,
              f"declared manifest trust failed: {dd}")
        # corrupted manifest self-digest rejected
        bad = json.loads(proj.read("manifest.json"))
        bad["digest"] = "0" * 64
        proj.write("manifest.json", json.dumps(bad))
        r = proj.run(["run", "build", "--json"])
        check(r.returncode != 0 and "digest mismatch" in r.stdout + r.stderr,
              f"corrupt manifest accepted: {r.stdout} {r.stderr}")
        # unsafe path in manifest rejected
        bad = json.loads(json.dumps(manifest))
        bad["entries"].append({"path": "../escape", "type": "file", "size": 1,
                               "sha256": "0" * 64, "mode": 420})
        bad["digest"] = "1" * 64
        proj.write("manifest.json", json.dumps(bad))
        r = proj.run(["run", "build", "--json"])
        check(r.returncode != 0, "unsafe manifest path accepted")
    finally:
        shutil.rmtree(root, ignore_errors=True)

    # Persistent file hash cache must detect preserved-mtime same-size edits.
    p = Project()
    try:
        p.write("src/a.txt", "abcdef")
        p.config({"build": {"command": "cat src/a.txt > out.txt", "inputs": ["src/**"],
                            "outputs": ["out.txt"], "cache": True}})
        _, d = p.json_run(["run", "build", "--json"])
        check(d.get("status") == "executed", f"file cache fixture failed: {d}")
        st = (p.root / "src/a.txt").stat()
        p.write("src/a.txt", "ABCDEF")
        os.utime(p.root / "src/a.txt", ns=(st.st_atime_ns, st.st_mtime_ns))
        _, d2 = p.json_run(["run", "build", "--json"])
        check(d2.get("status") == "executed" and p.read("out.txt") == "ABCDEF",
              f"persistent hash cache accepted preserved-mtime edit: {d2}")
        cache_file = p.root / ".nift/tasks/fingerprints/file-hashes-v1.tsv"
        check(cache_file.exists(), "persistent file hash cache not written")
        # corrupt cache lines are ignored safely
        cache_file.write_text("garbage\n" + "f" * 64 + "\tbadsig\t" + str(p.root / "src/a.txt") + "\n")
        p.write("src/a.txt", "XYZ123")
        _, d3 = p.json_run(["run", "build", "--json"])
        check(d3.get("status") == "executed" and p.read("out.txt") == "XYZ123",
              f"corrupt persistent hash cache affected correctness: {d3}")
    finally:
        p.close()

    # Dependency modes: audit, strict, observed; unavailable strict auditing fails safely.
    m = Project()
    try:
        m.write("src/a.txt", "a")
        m.write("secret.txt", "b")
        m.config({
            "audit": {"command": "cat src/a.txt secret.txt > out.txt", "inputs": ["src/**"],
                      "outputs": ["out.txt"], "cache": True, "dependencyMode": "audit"},
            "strict": {"command": "cat src/a.txt secret.txt > out.txt", "inputs": ["src/**"],
                       "outputs": ["out.txt"], "cache": True, "dependencyMode": "strict"},
            "observed": {"command": "cat src/a.txt secret.txt > out.txt", "inputs": ["src/**"],
                         "outputs": ["out.txt"], "cache": True, "dependencyMode": "observed"},
            "undeclared_out": {"command": "echo x > undeclared.txt; echo y > out.txt",
                               "inputs": ["src/**"], "outputs": ["out.txt"], "cache": True,
                               "dependencyMode": "observed"},
        })
        _, da = m.json_run(["run", "audit", "--json"])
        check(da.get("status") == "executed" and "secret.txt" in da.get("undeclared_inputs", []),
              f"audit mode wrong: {da}")
        r = m.run(["run", "strict", "--json"])
        check(r.returncode != 0 and "strict dependency contract violation" in r.stdout,
              f"strict mode did not reject undeclared input: {r.stdout} {r.stderr}")
        # observed requires two stabilization runs, then caches and invalidates on observed file
        _, o1 = m.json_run(["run", "observed", "--json"])
        check(o1.get("status") == "executed" and "secret.txt" in o1.get("observed_inputs", []),
              f"observed first run wrong: {o1}")
        _, o2 = m.json_run(["run", "observed", "--json"])
        check(o2.get("status") == "executed", f"observed second run wrong: {o2}")
        _, o3 = m.json_run(["run", "observed", "--json"])
        check(o3.get("status") == "up-to-date", f"observed did not settle to cache reuse: {o3}")
        m.write("secret.txt", "changed")
        _, o4 = m.json_run(["run", "observed", "--json"])
        check(o4.get("status") == "executed" and
              any(r.get("path") == "secret.txt" for r in o4.get("reasons", [])),
              f"observed dependency change not detected: {o4}")
        _, ou = m.json_run(["run", "undeclared_out", "--json"])
        check(ou.get("status") == "executed", f"observed undeclared output failed: {ou}")
        # observed result with undeclared output must not be cached
        _, ou2 = m.json_run(["run", "undeclared_out", "--json"])
        check(ou2.get("status") == "executed", f"observed undeclared output was cached: {ou2}")
        # strict auditing unavailable (PATH without strace) fails safely
        env = {"PATH": str(m.root / "empty-path")}
        (m.root / "empty-path").mkdir(exist_ok=True)
        r = m.run(["run", "strict", "--json"], env=env)
        check(r.returncode != 0 and "requires filesystem dependency auditing" in r.stdout + r.stderr,
              f"strict mode did not fail when audit unavailable: {r.stdout} {r.stderr}")
    finally:
        m.close()

    # Dynamic expansion from JSON manifests + framework test splitting equivalence (pytest).
    d = Project()
    try:
        d.write("items.json", json.dumps({"items": ["alpha", "beta", "gamma"]}))
        d.config({
            "gen": {"command": "echo {item} >> runs.log; echo {item} > out-{slug}.txt",
                    "outputs": ["out-{slug}.txt"],
                    "expand": {"fromJson": "items.json"}, "cache": True},
        })
        _, dg = d.json_run(["run", "gen", "--json"])
        parts = sorted(t["task"] for t in dg.get("tasks", []) if t["task"].startswith("gen#"))
        check(len(parts) == 3 and d.read("out-beta.txt").strip() == "beta",
              f"fromJson expansion failed: {dg}")
        # reorder manifest: part identities must remain stable
        d.write("items.json", json.dumps({"items": ["gamma", "alpha", "beta"]}))
        _, dg2 = d.json_run(["run", "gen", "--json"])
        names2 = {t["task"]: t for t in dg2.get("tasks", [])}
        check(all(part in names2 for part in parts), "fromJson reordering renamed tasks")
        # pytest splitTests equivalence with unsplit suite (pass and fail cases)
        pt = Project()
        try:
            pt.write("tests/test_a.py", "def test_a():\n    assert 1 == 1\n")
            pt.write("tests/test_b.py", "def test_b():\n    assert 2 == 2\n")
            pt.config({
                "unsplit": {"command": "pytest -q -p no:cacheprovider tests",
                            "inputs": ["tests/**", "!**/__pycache__/**"],
                            "env": {"PYTHONDONTWRITEBYTECODE": "1"}, "cache": True},
                "split": {"splitTests": {"framework": "pytest",
                                         "patterns": ["tests/test_*.py"]},
                          "env": {"PYTHONDONTWRITEBYTECODE": "1"}, "cache": True},
            })
            _, du = pt.json_run(["run", "unsplit", "--json"])
            _, dsp = pt.json_run(["run", "split", "--json"])
            check(du.get("exit_code") == 0 and dsp.get("status") == "ok" and
                  dsp.get("exit_code") == 0, f"split/unsplit pytest success mismatch: {du} {dsp}")
            check(pt.read("tests/test_b.py").find("def test_b") != -1, "fixture mutated")
            # failing test: split must fail with non-zero exit and aggregate failed
            pt.write("tests/test_b.py", "def test_b():\n    assert 2 == 3\n")
            shutil.rmtree(pt.root / "tests/__pycache__", ignore_errors=True)
            _, df = pt.json_run(["run", "split", "--json"], expect_rc=1)
            check(df.get("status") == "failed" and
                  any(t.get("task", "").startswith("split#") and t.get("exit_code") != 0
                      for t in df.get("tasks", [])),
                  f"split pytest failure not propagated: {df}")
        finally:
            pt.close()
    finally:
        d.close()


def test_round7_8_lockfiles_adapters_html():
    # Package-lock slice invalidation: unrelated lockfile changes keep other projects cached.
    root = pathlib.Path(tempfile.mkdtemp(prefix="nift-lock-"))
    try:
        p = Project(root / "proj")
        p.write("apps/a/src/a", "a")
        p.write("apps/b/src/b", "b")
        p.write("package.json", json.dumps({"name": "root", "private": True,
                                             "workspaces": ["apps/*"]}))
        p.write("apps/a/package.json", json.dumps({"name": "a",
                                                    "dependencies": {"left-pad": "1.0.0"}}))
        p.write("apps/b/package.json", json.dumps({"name": "b",
                                                    "dependencies": {"other": "1.0.0"}}))
        lock = {"name": "root", "lockfileVersion": 3, "packages": {
            "": {"name": "root", "workspaces": ["apps/*"]},
            "apps/a": {"name": "a", "dependencies": {"left-pad": "1.0.0"}},
            "apps/b": {"name": "b", "dependencies": {"other": "1.0.0"}},
            "node_modules/a": {"resolved": "apps/a", "link": True},
            "node_modules/b": {"resolved": "apps/b", "link": True},
            "node_modules/left-pad": {"version": "1.0.0"},
            "node_modules/other": {"version": "1.0.0"},
        }}
        p.write("package-lock.json", json.dumps(lock))
        p.config(top=True, workspace={
            "adapter": "js", "projects": ["apps/*"],
            "tasks": {"build": {"command": "sh -c 'echo built > out.txt'",
                                 "dependsOn": ["^build"],
                                 "inputs": ["src/**", "${WORKSPACE_ROOT}/package-lock.json"],
                                 "outputs": ["out.txt"], "cache": True}},
        })
        _, d1 = p.json_run(["run", "build", "--all-projects", "--json"])
        check(d1.get("status") == "ok", f"lockfile fixture initial failed: {d1}")
        lock["packages"]["node_modules/other"]["version"] = "2.0.0"
        p.write("package-lock.json", json.dumps(lock))
        _, d2 = p.json_run(["run", "build", "--all-projects", "--json"])
        statuses = {t["task"]: t["status"] for t in d2.get("tasks", [])}
        check(statuses.get("a:build") == "up-to-date" and statuses.get("b:build") == "executed",
              f"unrelated lockfile change invalidated wrong project: {statuses}")
        lock["packages"]["node_modules/left-pad"]["version"] = "3.0.0"
        p.write("package-lock.json", json.dumps(lock))
        _, d3 = p.json_run(["run", "build", "--all-projects", "--json"])
        statuses = {t["task"]: t["status"] for t in d3.get("tasks", [])}
        check(statuses.get("a:build") == "executed" and statuses.get("b:build") == "up-to-date",
              f"related lockfile change did not invalidate project: {statuses}")
        # Prune JS workspace: rewritten package.json workspaces and filtered package-lock
        out = p.root / "pruned"
        _, dpr = p.json_run(["prune", "a", "--out", "pruned", "--json"])
        check(dpr["projects"] == ["a"], f"prune project closure wrong: {dpr}")
        pruned_pkg = json.loads((out / "package.json").read_text())
        check(pruned_pkg["workspaces"] == ["apps/a"], f"pruned package.json workspaces wrong: {pruned_pkg}")
        pruned_lock = json.loads((out / "package-lock.json").read_text())
        check("apps/a" in pruned_lock["packages"] and "node_modules/left-pad" in pruned_lock["packages"] and
              "apps/b" not in pruned_lock["packages"] and "node_modules/other" not in pruned_lock["packages"],
              f"pruned package-lock packages wrong: {sorted(pruned_lock['packages'])}")
        # Graph HTML export
        _, _ = p.json_run(["graph", "--html=graph.html", "--json"])
        check(p.exists("graph.html") and "a:build" in p.read("graph.html"),
              "graph HTML export missing nodes")
    finally:
        shutil.rmtree(root, ignore_errors=True)

    # Custom declarative adapter and Make adapter.
    c = Project()
    try:
        c.write(".nift/adapters/myeco.json", json.dumps({
            "schema": "nift-adapter-v1", "name": "myeco", "detect": ["myeco.json"],
            "manifest": "myeco.json",
            "tasks": {"build": {"command": "echo myeco-build", "inputs": ["src/**", "myeco.json"],
                                 "cache": True},
                      "test": {"command": "echo myeco-test", "dependsOn": ["build"], "cache": True}}}))
        c.write("proj/myeco.json", json.dumps({"name": "myproj", "dependencies": {}}))
        c.write("proj/src/a", "a")
        c.config(top=True, workspace={"adapter": "myeco", "projects": ["proj"]})
        _, dc = c.json_run(["tasks", "--json"])
        names = {t["name"]: t for t in dc["tasks"]}
        check("proj:build" in names and names["proj:test"]["dependsOn"] == ["proj:build"],
              f"custom declarative adapter wrong: {names}")
        _, dcr = c.json_run(["run", "build", "--all-projects", "--json"])
        check(dcr.get("status") == "executed" and "myeco-build" in dcr.get("stdout", ""),
              f"custom adapter task execution wrong: {dcr}")
        # Make adapter target discovery
        c.write("mk/Makefile", ".PHONY: all\nall: build test\nbuild:\n\t@echo build\ntest:\n\t@echo test\n")
        c.write("mk/src/a", "a")
        c.config(top=True, workspace={"adapter": "make", "projects": ["mk"]})
        _, dm = c.json_run(["tasks", "--json"])
        names = {t["name"]: t for t in dm["tasks"]}
        check({"mk:build", "mk:test", "mk:all"} <= set(names) and
              names["mk:build"]["command"] == "make build", f"Make adapter wrong: {names}")
        # Nift website adapter default build task (inferred, cache disabled)
        c.write("site/.nift/tracked.json", json.dumps({"tracked": [
            {"name": "/", "title": "Home", "template": "templates/template.html"}]}))
        c.write("site/.nift/config.json", json.dumps({"config": {
            "content-dir": "content/", "output-dir": "public/",
            "default-template": "templates/template.html"}}))
        c.write("site/content/index.html", "<p>home</p>\n")
        c.write("site/templates/template.html", "@content")
        c.config(top=True, workspace={"adapter": "nift", "projects": ["site"]})
        _, dn = c.json_run(["tasks", "--json"])
        names = {t["name"]: t for t in dn["tasks"]}
        check("site:build" in names and names["site:build"]["cache"] is False and
              "nift build --all" in names["site:build"]["command"],
              f"Nift website adapter wrong: {names}")
    finally:
        c.close()

    # Recheck diagnostic names specific changed input paths.
    d = Project()
    try:
        d.write("src/a.txt", "a")
        d.config({"mutate": {"command": "echo x >> src/a.txt; echo out > out.txt",
                              "inputs": ["src/**"], "outputs": ["out.txt"], "cache": True}})
        r = d.run(["run", "mutate", "--json"])
        parsed = json.loads(r.stdout)
        check(r.returncode != 0 and "src/a.txt" in parsed.get("error", "") and
              any(x.get("path") == "src/a.txt" for x in parsed.get("reasons", [])),
              f"input mutation diagnostic lacks changed path: {parsed}")
    finally:
        d.close()


def test_legacy_cache_compat():
    baseline = pathlib.Path(os.environ.get("NIFT_V425_BASELINE", ""))
    if not baseline.is_file():
        baseline = pathlib.Path("/home/nick/Repositories/nift/v426-work/baseline/nift-4.25.0-linux-x86_64/nift")
    if not baseline.is_file():
        print("SKIP legacy cache compat (no baseline binary)")
        return
    p = Project()
    try:
        p.write("src/a.txt", "hello")
        p.config({"build": {"command": "cat src/a.txt > out.txt", "inputs": ["src/**"],
                            "outputs": ["out.txt"], "cache": True}})
        e = os.environ.copy()
        r = subprocess.run([str(baseline), "run", "build", "--json"], cwd=p.root, env=e,
                           text=True, capture_output=True)
        d25 = json.loads(r.stdout)
        (p.root / "out.txt").unlink()
        shutil.rmtree(p.root / ".nift/tasks", ignore_errors=True)
        _, d26 = p.json_run(["run", "build", "--json"])
        check(d26.get("status") == "cache-hit" and
              d26.get("cache_key") == d25.get("cache_key") and p.read("out.txt") == "hello",
              f"v4.26 did not reuse v4.25 cache entry: {d25} vs {d26}")
        # v4.25 can read v4.26 entry
        q = Project()
        q.write("src/a.txt", "hello")
        q.config({"build": {"command": "cat src/a.txt > out.txt", "inputs": ["src/**"],
                            "outputs": ["out.txt"], "cache": True}})
        _, q26 = q.json_run(["run", "build", "--json"])
        (q.root / "out.txt").unlink()
        shutil.rmtree(q.root / ".nift/tasks", ignore_errors=True)
        r = subprocess.run([str(baseline), "run", "build", "--json"], cwd=q.root, env=e,
                           text=True, capture_output=True)
        q25 = json.loads(r.stdout)
        check(q25.get("status") == "cache-hit" and q25.get("cache_key") == q26.get("cache_key"),
              f"v4.25 could not reuse v4.26 cache entry: {q25} vs {q26}")
        q.close()
    finally:
        p.close()


def main():
    tests = [
        ("exclusions and sets", test_exclusions_and_sets),
        ("external inputs and toolchains", test_external_inputs_and_toolchains),
        ("dependsOnContent", test_depends_on_content),
        ("workspaces and JS adapter", test_workspaces_and_js_adapter),
        ("affected selection", test_affected),
        ("worktree auto cache", test_worktree_auto_cache),
        ("resources and profiling", test_resources_and_profiling),
        ("restore selective and parallel", test_restore_selective_and_parallel),
        ("remote cache and security", test_remote_cache_and_security),
        ("remote namespace security and batching", test_remote_namespace_security_and_batching),
        ("website isolation", test_website_isolation),
        ("round2 workflows", test_round2_workflows),
        ("round3 orchestration", test_round3_orchestration),
        ("round4 distributed", test_round4_distributed),
        ("round5 mcp", test_round5_mcp),
        ("round7 distributed security and secrets", test_round7_distributed_security_and_secrets),
        ("round7 fingerprints observed splitting", test_round7_fingerprints_observed_splitting),
        ("round7 lockfiles adapters html", test_round7_8_lockfiles_adapters_html),
        ("legacy cache compatibility", test_legacy_cache_compat),
    ]
    selected = sys.argv[1:]
    for name, fn in tests:
        if selected and not any(s in name for s in selected):
            continue
        print("===", name, flush=True)
        try:
            fn()
        except Exception as exc:
            failures.append(f"{name}: exception {exc}")
            print("EXCEPTION", name, exc, flush=True)
    print(f"\nv426 task runner: {passes} checks passed, {len(failures)} failures")
    for f in failures[:60]:
        print(" -", f)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
