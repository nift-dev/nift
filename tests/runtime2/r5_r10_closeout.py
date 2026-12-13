#!/usr/bin/env python3
"""R5/R10 closeout: VM Host observation, build-write ownership and path policy.

The website renderer stays legacy (D-053). These tests cover VM build scripts
through the explicit NIFT_VM_BUILD_SCRIPTS=1 runner opt-in and ordinary
standalone scripts through the VM default. A build script is executed by the
VM with the same PageObserver, write guard and path policy as the legacy build
runner, so dependency recording, output ownership and per-context paths are
proven where the VM actually runs (VM executions > 0, legacy executions 0).
"""
import argparse
import json
import os
import resource
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

FAILURES = []
PASSES = 0


def bounded():
    for kind, value in ((resource.RLIMIT_FSIZE, 256 << 20), (resource.RLIMIT_AS, 4 << 30)):
        try:
            hard = resource.getrlimit(kind)[1]
            if hard != resource.RLIM_INFINITY:
                value = min(value, hard)
            resource.setrlimit(kind, (value, value))
        except (OSError, ValueError):
            # macOS does not support every rlimit in a preexec_fn; the
            # platform subset records that environmental limit separately.
            pass


class Harness:
    def __init__(self, nift):
        self.nift = str(Path(nift).resolve())
        self.base = Path(tempfile.mkdtemp(prefix="nift-r5-r10-"))

    def close(self):
        shutil.rmtree(self.base, ignore_errors=True)

    def project(self, name, script, extra_tracked=None, files=None, config=None):
        root = self.base / name
        for d in (".nift", "content", "public", "data", "scripts"):
            (root / d).mkdir(parents=True, exist_ok=True)
        for rel, text in (files or {}).items():
            path = root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            if isinstance(text, bytes):
                path.write_bytes(text)
            else:
                path.write_text(text)
        (root / "main.f").write_text(script)
        (root / "content" / "a.html").write_text("R:unused\n")
        (root / "content" / "other.html").write_text("O:other\n")
        tracked = [{"name": "a", "title": "a", "template": "", "build": "main.f"},
                   {"name": "other", "title": "other", "template": ""}]
        tracked.extend(extra_tracked or [])
        (root / ".nift" / "config.json").write_text(json.dumps({"config": {
            "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
            "output-ext": ".html", "default-template": "", "build-threads": 1,
            "incremental-mode": "hash", "minify-exts": []}}))
        (root / ".nift" / "tracked.json").write_text(json.dumps({"tracked": tracked}))
        if config:
            (root / ".nift" / "config.json").write_text(json.dumps({"config": config}))
        return root

    def run(self, root, args, env=None, stdin=None, timeout=60, pass_fds=()):
        run_env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
        run_env.update(env or {})
        proc = subprocess.run([self.nift, *args], cwd=root, env=run_env, input=stdin,
                              capture_output=True, text=True, timeout=timeout, preexec_fn=bounded,
                              pass_fds=pass_fds)
        return proc

    def vm_build(self, root, extra_env=None, stats=True, all_pages=True):
        env = {"NIFT_VM_BUILD_SCRIPTS": "1"}
        stats_path = root / "vm-stats.jsonl"
        if stats_path.exists():
            stats_path.unlink()
        if stats:
            env["NIFT_VM_STATS"] = str(stats_path)
        env.update(extra_env or {})
        proc = self.run(root, ["build", "--all"] if all_pages else ["build"], env)
        rows = [json.loads(line) for line in stats_path.read_text().splitlines() if line.strip()] \
            if stats and stats_path.exists() else []
        return proc, rows

    def build(self, root, mode=False, extra_env=None):
        env = {"NIFT_VM_BUILD_SCRIPTS": "1"} if mode else {}
        env.update(extra_env or {})
        return self.run(root, ["build", "--all"], env)


def pass_(name):
    global PASSES
    PASSES += 1
    print("PASS " + name)


def fail(name, detail):
    FAILURES.append(name)
    print("FAIL " + name + ": " + detail)


def check(condition, name, detail=""):
    if condition:
        pass_(name)
    else:
        fail(name, detail)


def info(root):
    path = root / ".nift" / "public" / "a.info.json"
    return json.loads(path.read_text()) if path.exists() else {}


def vm_only(rows):
    return bool(rows) and all(row.get("outcome") == "vm" and row.get("vm_executions") == 1 and
                              row.get("legacy_executions") == 0 for row in rows)


def vm_executed(rows):
    return bool(rows) and all(row.get("vm_executions") == 1 and row.get("legacy_executions") == 0
                              for row in rows)


def observer_cases(h):
    script = '''
a := open("data/r.txt")
b := open_bytes("data/b.bin")
c := native::cat("data/r.txt")
d := sha256_file("data/r.txt")
f := file("data/r.txt"); f.open("r"); e := f.read_all(); f.close()
g := ifstream("data/stream.txt"); line := g.read_line(); close(g)
i := exists("data/r.txt")
j := stat("data/r.txt")
k := native::ls("data")
l := native::ls("data/*.txt")
m := getenv("R5_VISIBLE")
n := platform()
o := inject("data/inj.json")
missing := exists("data/missing.txt")
failed := 0
try { open("data/missing2.txt") } catch(err) { failed = 1 }
native::cp("data/cp-src.txt", "data/cp-copy.txt")
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << "ok"; close(out)
'''
    root = h.project("observer", script, files={
        "data/r.txt": "one\n", "data/b.bin": b"bin\n", "data/stream.txt": "stream\n",
        "data/inj.json": '{"v": 7}\n', "data/cp-src.txt": "cp-source\n"})
    proc, rows = h.vm_build(root, {"R5_VISIBLE": "visible"})
    page = info(root)
    deps = set(page.get("dependencies", []))
    check(proc.returncode == 0 and vm_only(rows),
          "observer: VM build script executes on the VM only",
          f"rc={proc.returncode} stdout={proc.stdout!r} stderr={proc.stderr!r} rows={rows[-1:]}")
    for dep in ("data/r.txt", "data/b.bin", "data/stream.txt", "data/inj.json", "data/cp-src.txt"):
        check(dep in deps, "observer: read dependency " + dep, str(sorted(deps)))
    check("data/missing.txt" in page.get("absent", []) and "data/missing2.txt" in page.get("absent", []),
          "observer: failed reads record absence", str(page.get("absent")))
    check(page.get("kinds", {}).get("data/r.txt") == "file", "observer: metadata kind recorded", str(page.get("kinds")))
    check(len(page.get("listings", {})) == 2, "observer: directory and glob listings recorded",
          str(page.get("listings")))
    check(page.get("environment", {}).get("R5_VISIBLE") == "visible",
          "observer: environment value recorded", str(page.get("environment")))
    check(page.get("platform") == "native", "observer: platform recorded", str(page.get("platform")))

    (root / "data" / "r.txt").write_text("two\n")
    proc, rows = h.vm_build(root, all_pages=False)
    check("data/r.txt" in proc.stdout and proc.returncode == 0,
          "observer: edited read dependency invalidates the page", proc.stdout + proc.stderr)
    (root / "data" / "missing.txt").write_text("appeared\n")
    proc, _ = h.vm_build(root, all_pages=False)
    check("data/missing.txt" in proc.stdout, "observer: absent path appearance invalidates the page", proc.stdout)
    (root / "data" / "new.txt").write_text("new\n")
    proc, _ = h.vm_build(root, all_pages=False)
    check("data/new.txt" in proc.stdout or "data/" in proc.stdout,
          "observer: listing/glob change invalidates the page", proc.stdout)
    (root / "data" / "stream.txt").write_text("stream-edit\n")
    proc, _ = h.vm_build(root, all_pages=False)
    check("data/stream.txt" in proc.stdout, "observer: stream open invalidates the page", proc.stdout)
    (root / "data" / "cp-src.txt").write_text("cp-edit\n")
    proc, _ = h.vm_build(root, all_pages=False)
    check("data/cp-src.txt" in proc.stdout, "observer: cp source invalidates the page", proc.stdout)
    (root / "data" / "inj.json").write_text('{"v": 8}\n')
    proc, _ = h.vm_build(root, all_pages=False)
    check("data/inj.json" in proc.stdout, "observer: inject source invalidates the page", proc.stdout)
    (root / "data" / "r.txt").write_text("two\n")
    proc, _ = h.vm_build(root, {"R5_VISIBLE": "visible"}, all_pages=False)
    check(proc.returncode == 0, "observer: repeated build succeeds", proc.stderr)

    # Writes are outputs, not dependencies: a page that writes a file it also
    # reads must still report up to date afterwards.
    write_root = h.project("observer-writes", '''
f := file("data/w.txt"); f.open("w"); f.write("written"); f.save(); f.close()
native::touch("data/touched.txt")
native::mkdir("data/made")
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << open("data/w.txt"); close(out)
''', files={"data/w.txt": "old\n"})
    proc, rows = h.vm_build(write_root)
    status = h.run(write_root, ["status"], {"NIFT_VM_BUILD_SCRIPTS": "1"}).stdout
    check(proc.returncode == 0 and "up to date" in status,
          "observer: own writes/removals do not create dependencies", proc.stderr + status)

    # Process output consumed by inject: both execute on the VM, and the
    # produced JSON remains a dependency.
    child = "import sys, pathlib\npathlib.Path(sys.argv[1]).write_text('side')"
    process_root = h.project("observer-process", '''
r := run(getenv("R5_PY"), "child.py", "data/side.txt")
print(r.exit_code)
a := inject("data/produced.json")
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << a.v; close(out)
''', files={"child.py": child, "data/produced.json": '{"v": 9}\n'})
    proc, rows = h.vm_build(process_root, {"R5_PY": sys.executable})
    check(proc.returncode == 0 and vm_only(rows) and "data/produced.json" in info(process_root).get("dependencies", []),
          "observer: process and inject execute on the VM and record the injected file",
          f"rc={proc.returncode} {proc.stderr} {rows[-1:]}")
    (process_root / "data" / "produced.json").write_text('{"v": 10}\n')
    proc, _ = h.vm_build(process_root, {"R5_PY": sys.executable}, all_pages=False)
    check(proc.returncode == 0 and "data/produced.json" in proc.stdout,
          "observer: injected process output invalidates the page", proc.stdout + proc.stderr)

    # A statically imported module is a read dependency of the build script:
    # changing helper.f must rebuild the page, exactly as legacy does.
    import_root = h.project("observer-imports", '''
import("helper.f")
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << HELPER; close(out)
''', files={"helper.f": 'HELPER := "helper-one"\nexport(HELPER)\n'})
    proc, rows = h.vm_build(import_root)
    check(proc.returncode == 0 and vm_only(rows) and "helper.f" in info(import_root).get("dependencies", []),
          "observer: imported module is a build-script dependency",
          f"rc={proc.returncode} {proc.stderr} deps={info(import_root).get('dependencies')}")
    (import_root / "helper.f").write_text('HELPER := "helper-two"\nexport(HELPER)\n')
    proc, _ = h.vm_build(import_root, all_pages=False)
    check(proc.returncode == 0 and "helper.f" in proc.stdout,
          "observer: imported-module edit invalidates the page", proc.stdout + proc.stderr)


def ownership_cases(h):
    root = h.project("ownership", 'native::cp("data/r.txt", getenv("NIFT_HOOK_OUTPUT"))\n',
                     files={"data/r.txt": "payload\n"})
    os.symlink("public", root / "linked-public")
    h.build(root, mode=True)
    good = (root / "public" / "other.html").read_bytes()

    def refused(name, body, marker="the build output of tracked page 'other'"):
        (root / "main.f").write_text(body + "\n")
        (root / "public" / "other.html").write_bytes(good)
        (root / "data" / "r.txt").write_text("payload\n")
        proc, rows = h.vm_build(root)
        check(proc.returncode != 0 and marker in proc.stderr and
              (root / "public" / "other.html").read_bytes() == good and
              not (root / ".nift" / "escaped.txt").exists() and vm_executed(rows),
              "ownership: refused " + name, f"rc={proc.returncode} {proc.stderr} {rows[-1:]}")

    refused("cp onto another page's output", 'native::cp("data/r.txt", "public/other.html")')
    refused("file().copy onto another page's output",
            'f := file("data/r.txt"); f.copy("public/other.html")')
    refused("cp through a symlinked directory",
            'native::cp("data/r.txt", "linked-public/other.html")')
    refused("cp through a .. spelling",
            'native::cp("data/r.txt", "data/../public/other.html")')
    refused("cp through an absolute spelling",
            f'native::cp("data/r.txt", "{root}/public/other.html")')
    refused("mv onto another page's output", 'native::mv("data/r.txt", "public/other.html")')
    refused("mv another page's output away", 'native::mv("public/other.html", "data/moved.html")')
    refused("file().move another page's output away",
            'f := file("public/other.html"); f.move("data/moved.html")')
    refused("rm another page's output", 'native::rm("public/other.html")',
            "the build output of tracked page 'other'")
    refused("file().remove another page's output",
            'f := file("public/other.html"); f.remove()')
    refused("save onto another page's output", '''
f := file("public/other.html"); f.open("w"); f.write("x"); f.save(); f.close()
'''.strip())
    refused("ofstream onto another page's output", 'o := ofstream("public/other.html"); close(o)')
    refused("touch another page's output", 'native::touch("public/other.html")')
    refused("mkdir under another page's output", 'native::mkdir("public/other.html")')
    refused("cp into .nift metadata", 'native::cp("data/r.txt", ".nift/tracked.json")',
            "refusing to write Nift build metadata")
    refused("ofstream into .nift metadata", 'o := ofstream(".nift/x"); close(o)',
            "refusing to write Nift build metadata")

    # A refused file().move must finish both of its HostCalls: neither may be
    # left to report a spurious internal.host_call at destruction.
    trace_path = root / "move-trace.jsonl"
    (root / "main.f").write_text('f := file("public/other.html"); f.move("data/moved.html")\n')
    (root / "public" / "other.html").write_bytes(good)
    with open(trace_path, "wb") as trace_file:
        proc = h.run(root, ["build", "--all"],
                     {"NIFT_VM_BUILD_SCRIPTS": "1", "NIFT_TRACE_HOST": str(trace_file.fileno()),
                      "NIFT_TRACE_HOST_VERSION": "2"}, pass_fds=(trace_file.fileno(),))
    trace = trace_path.read_text(errors="replace")
    check(proc.returncode != 0 and "internal.host_call" not in trace and
          "move-from" in trace and (root / "public" / "other.html").read_bytes() == good,
          "ownership: a refused file().move source completes both HostCalls", trace[-800:] + proc.stderr)
    (root / "main.f").write_text('f := file("data/r.txt"); f.move("public/other.html")\n')
    (root / "public" / "other.html").write_bytes(good)
    with open(trace_path, "wb") as trace_file:
        proc = h.run(root, ["build", "--all"],
                     {"NIFT_VM_BUILD_SCRIPTS": "1", "NIFT_TRACE_HOST": str(trace_file.fileno()),
                      "NIFT_TRACE_HOST_VERSION": "2"}, pass_fds=(trace_file.fileno(),))
    trace = trace_path.read_text(errors="replace")
    check(proc.returncode != 0 and "internal.host_call" not in trace and
          "move-to" in trace and (root / "public" / "other.html").read_bytes() == good,
          "ownership: a refused file().move destination completes both HostCalls", trace[-800:] + proc.stderr)

    # The page's own output, unowned public files and paths outside the project
    # stay writable. A custom build must still produce its own output.
    allowed = [
        ('cp to own output', 'native::cp("data/r.txt", getenv("NIFT_HOOK_OUTPUT"))'),
        ('cp to unowned public', 'native::cp("data/r.txt", "public/extra.txt")\n'
                                 'native::cp("data/r.txt", getenv("NIFT_HOOK_OUTPUT"))'),
        ('cp outside the project', f'native::cp("data/r.txt", "{root.parent}/outside.txt")\n'
                                   'native::cp("data/r.txt", getenv("NIFT_HOOK_OUTPUT"))'),
    ]
    for name, body in allowed:
        (root / "main.f").write_text(body + "\n")
        proc, rows = h.vm_build(root)
        check(proc.returncode == 0 and vm_only(rows), "ownership: allowed " + name,
              f"rc={proc.returncode} {proc.stderr}")

    # A standalone script has no page context and stays unrestricted.
    standalone = root / "standalone.f"
    standalone.write_text('native::cp("data/r.txt", "public/other.html")\nprint("ok")\n')
    (root / "public" / "other.html").write_bytes(good)
    proc = h.run(root, ["standalone.f"])
    check((root / "public" / "other.html").read_text() == "payload\n",
          "ownership: standalone scripts are unrestricted", proc.stderr)

    # Parallel tasks use the same guard.
    (root / "main.f").write_text('''
fn(attack()) { native::cp("data/r.txt", "public/other.html") }
t := thread(attack)
t.join()
native::cp("data/r.txt", getenv("NIFT_HOOK_OUTPUT"))
''')
    (root / "public" / "other.html").write_bytes(good)
    proc, rows = h.vm_build(root)
    check(proc.returncode != 0 and "the build output of tracked page 'other'" in proc.stderr and
          (root / "public" / "other.html").read_bytes() == good,
          "ownership: a thread write is guarded", f"rc={proc.returncode} {proc.stderr}")


def path_cases(h):
    root = h.project("paths", '''
print("PWD:" + pwd())
print("REL:" + open("data/r.txt").trim())
print("HOME:" + exists("~/.marker").stringify())
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << "ok"; close(out)
''', files={"data/r.txt": "root-relative\n"})
    (root / "home").mkdir()
    (root / "home" / ".marker").write_text("home\n")
    (root / "sub").mkdir()
    (root / "sub" / "r.txt").write_text("cwd-relative\n")
    (root / "sub" / "s.f").write_text('''
print("PWD:" + pwd())
print("REL:" + open("r.txt").trim())
print("HOME:" + exists("~/.marker").stringify())
cd("..")
print("CD:" + exists("data/r.txt").stringify())
''')
    proc = h.run(root / "sub", ["s.f"], {"HOME": str(root / "home")})
    out = proc.stdout
    check(proc.returncode == 0 and str(root / "sub") in out and "REL:cwd-relative" in out and
          "HOME:true" in out and "CD:true" in out,
          "paths: standalone pwd/cd/~ use the script cwd", proc.stderr + out)
    proc, rows = h.vm_build(root, {"HOME": str(root / "home")})
    check(proc.returncode == 0 and vm_only(rows) and str(root) in proc.stdout and
          "REL:root-relative" in proc.stdout and "HOME:false" in proc.stdout,
          "paths: build scripts use the project root and do not expand ~", proc.stderr + proc.stdout)

    # A relative glob is displayed against the context base, not the process
    # cwd: running the build from sub/ must still print data/r.txt.
    glob_root = h.project("paths-glob", '''
l := native::ls("data/*.txt")
print(l.join(","))
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << "ok"; close(out)
''', files={"data/r.txt": "root-relative\n"})
    (glob_root / "sub").mkdir()
    proc = h.run(glob_root / "sub", ["build", "--all"], {"NIFT_VM_BUILD_SCRIPTS": "1"})
    check(proc.returncode == 0 and "data/r.txt" in proc.stdout and "../data/r.txt" not in proc.stdout,
          "paths: subdirectory build globs display against the project root", proc.stderr + proc.stdout)

    # Legacy build scripts keep the default invocation binding cmd == "<repl>".
    cmd_root = h.project("paths-cmd",
                         'out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << cmd; close(out)\n')
    proc, rows = h.vm_build(cmd_root)
    check(proc.returncode == 0 and (cmd_root / "public" / "a.html").read_text().strip() == "<repl>",
          "paths: VM build scripts get legacy's cmd binding", proc.stderr +
          ((cmd_root / "public" / "a.html").read_text() if (cmd_root / "public" / "a.html").exists() else ""))

    (root / "main.f").write_text('cd("data")\n')
    proc, rows = h.vm_build(root)
    check(proc.returncode != 0 and "cd: only available in standalone Nift scripts/shell" in proc.stderr and
          vm_executed(rows), "paths: cd is refused in a build script", proc.stderr)
    (root / "main.f").write_text('out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << "ok"; close(out)\n')

    (root.parent / "outside.txt").write_text("outside\n")
    (root / "main.f").write_text('''
print(open("../outside.txt"))
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << "ok"; close(out)
''')
    proc, _ = h.vm_build(root, {"NIFT_FS_ROOT": str(root)})
    check(proc.returncode != 0 and "path escapes configured filesystem root" in proc.stderr,
          "paths: NIFT_FS_ROOT constrains a build script", proc.stderr)
    proc = h.run(root, ["-e", 'print(open("../outside.txt"))'], {"NIFT_FS_ROOT": str(root)})
    check(proc.returncode != 0 and "path escapes configured filesystem root" in proc.stderr,
          "paths: NIFT_FS_ROOT constrains a standalone script", proc.stderr)

    # A symlink inside the root to a target outside it is still an escape:
    # the opt-in policy resolves symlinks exactly as legacy does.
    os.symlink(root.parent / "outside.txt", root / "data" / "link.txt")
    (root / "main.f").write_text('''
print(open("data/link.txt").trim())
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << "ok"; close(out)
''')
    proc, _ = h.vm_build(root, {"NIFT_FS_ROOT": str(root)})
    check(proc.returncode != 0 and "path escapes configured filesystem root" in proc.stderr,
          "paths: a symlink target outside NIFT_FS_ROOT is refused", proc.stderr + proc.stdout)

    # No opt-in root: outside paths are allowed, as for the legacy engine.
    proc, _ = h.vm_build(root)
    check(proc.returncode == 0 and "outside" in proc.stdout,
          "paths: build scripts are unrestricted without NIFT_FS_ROOT", proc.stderr)


def resource_cases(h):
    root = h.project("resources", '''
d := open("data/big.txt")
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << d; close(out)
''', files={"data/big.txt": "x" * 4096})
    proc, rows = h.vm_build(root, {"NIFT_READ_LIMIT": "1024"})
    check(proc.returncode != 0 and "read limit" in proc.stderr.lower() and vm_executed(rows),
          "resources: build-script read limit is enforced", proc.stderr)
    check((root / "public" / "a.html").exists() is False or
          "ok" not in (root / "public" / "a.html").read_text(errors="replace"),
          "resources: a limited read does not publish partial output")

    unwind = h.project("resources-unwind", '''
f := file("data/r.txt"); f.open("r")
s := ifstream("data/r.txt")
native::cp("data/r.txt", "public/other.html")
out := ofstream(getenv("NIFT_HOOK_OUTPUT")); out << "never"; close(out)
''', files={"data/r.txt": "x\n"})
    (unwind / "public" / "other.html").write_text("O:other\n")
    good = (unwind / "public" / "other.html").read_bytes()
    proc, rows = h.vm_build(unwind)
    check(proc.returncode != 0 and (unwind / "public" / "other.html").read_bytes() == good and vm_executed(rows),
          "resources: a guarded failure leaves handles/output intact", proc.stderr)

    # The website build remains legacy and emits no VM records (D-053).
    site = h.project("website-isolation", '', files={"content/a.html": "R:legacy:$[1 + 1]\n",
                                                     "content/other.html": "O:other\n"})
    (site / "main.f").unlink()
    tracked = json.loads((site / ".nift" / "tracked.json").read_text())
    tracked["tracked"] = [{"name": "a", "title": "a", "template": ""},
                          {"name": "other", "title": "other", "template": ""}]
    (site / ".nift" / "tracked.json").write_text(json.dumps(tracked))
    stats = site / "stats.jsonl"
    proc = h.run(site, ["build", "--all"], {"NIFT_VM_STATS": str(stats), "NIFT_VM": "banana"})
    check(proc.returncode == 0 and not stats.exists() and (site / "public" / "a.html").exists(),
          "resources: website build stays legacy and ignores NIFT_VM", proc.stderr)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", required=True)
    args = parser.parse_args()
    h = Harness(args.nift)
    try:
        observer_cases(h)
        ownership_cases(h)
        path_cases(h)
        resource_cases(h)
    finally:
        h.close()
    if FAILURES:
        print("R5/R10 closeout: %d PASS, %d FAIL" % (PASSES, len(FAILURES)))
        return 1
    print("R5/R10 closeout: %d PASS, 0 FAIL" % PASSES)
    return 0


if __name__ == "__main__":
    sys.exit(main())
