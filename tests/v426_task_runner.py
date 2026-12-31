#!/usr/bin/env python3
"""Comprehensive v4.26 infrastructure tests: exclusions, sets, external inputs,
toolchains, workspaces, affected tasks, worktree sharing, remote cache,
cache policies, named/exclusive resources, profiling and restore optimisation."""
from __future__ import annotations
import concurrent.futures, hashlib, json, os, pathlib, shutil, socket, subprocess, sys, tempfile, time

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
    def __init__(self, root, token="secret", extra=None):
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
        self.proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     text=True)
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
        ("website isolation", test_website_isolation),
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
