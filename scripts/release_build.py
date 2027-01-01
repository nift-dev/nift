#!/usr/bin/env python3
"""Sanitize and pin build flags for release/packaging builds (v4.26)."""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, platform, re, subprocess, sys, time

def run(cmd, env=None):
    try:
        p = subprocess.run(cmd, text=True, capture_output=True, timeout=30, env=env)
        return (p.stdout + p.stderr).strip()
    except Exception as exc:
        return f"unavailable: {exc}"

def git_value(args):
    try:
        return subprocess.check_output(["git", *args], text=True, stderr=subprocess.DEVNULL).strip()
    except Exception:
        return ""

def contract_flags(entry):
    flags = {"CFLAGS": " ".join(entry.get("cflags", [])),
             "CXXFLAGS": " ".join(entry.get("cxxflags", [])),
             "LDFLAGS": " ".join(entry.get("ldflags", [])),
             "LDLIBS": ""}
    if "libffi_cflags" in entry:
        flags["LIBFFI_CFLAGS"] = " ".join(entry["libffi_cflags"])
    return flags

def sanitized_environment(target, entry):
    env = os.environ.copy()
    for key in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "LDLIBS",
                "MAKEFLAGS", "MFLAGS", "ARCHFLAGS", "SDKROOT", "CPATH", "C_INCLUDE_PATH",
                "CPLUS_INCLUDE_PATH", "LIBRARY_PATH", "LD_PRELOAD", "LD_LIBRARY_PATH",
                "CFLAGS_EXTRA", "CXXFLAGS_EXTRA", "SOURCE_DATE_EPOCH"):
        env.pop(key, None)
    flags = contract_flags(entry)
    env.update({"CC": entry["cc"], "CXX": entry["cxx"], "LC_ALL": "C", "TZ": "UTC", **flags})
    epoch = git_value(["show", "-s", "--format=%ct", "HEAD"])
    if epoch.isdigit(): env["SOURCE_DATE_EPOCH"] = epoch
    return env, flags

def write_github_env(path, env, flags, entry):
    with open(path, "a", encoding="utf-8") as f:
        f.write(f"CC={env['CC']}\nCXX={env['CXX']}\n")
        for key in ("CFLAGS", "CXXFLAGS", "LDFLAGS", "LDLIBS", "LIBFFI_CFLAGS", "SOURCE_DATE_EPOCH"):
            if key in env: f.write(f"{key}={env[key]}\n")
        f.write("MAKEFLAGS=\n")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", required=True)
    ap.add_argument("--contract", default=str(pathlib.Path(__file__).resolve().parents[1] / "release/build-contract.json"))
    ap.add_argument("--out", default="")
    ap.add_argument("--write-github-env", default="")
    ap.add_argument("--write-shell-env", default="")
    ap.add_argument("--prepare-only", action="store_true")
    ap.add_argument("--command", nargs=argparse.REMAINDER)
    ap.add_argument("extra", nargs=argparse.REMAINDER)
    args = ap.parse_args()
    contract_path = pathlib.Path(args.contract)
    contract = json.loads(contract_path.read_text())
    if args.target not in contract.get("targets", {}):
        print(f"FAIL: target {args.target} is not in release build contract", file=sys.stderr); return 1
    entry = contract["targets"][args.target]
    host_system = platform.system().lower()
    host_ok = host_system == entry["os"].replace("macos", "darwin")
    if entry["os"] == "windows" and (
        host_system.startswith(("msys", "cygwin", "mingw", "ucrt"))
    ):
        host_ok = True
    if not host_ok:
        print(f"FAIL: target {args.target} requires host OS {entry['os']}, got {platform.system()}", file=sys.stderr); return 1
    host_machine = platform.machine().lower()
    expected_arch = entry.get("arch", "").lower()
    if expected_arch in ("x86_64", "amd64") and host_machine not in ("x86_64", "amd64"):
        print(f"FAIL: target {args.target} arch {expected_arch} does not match host {host_machine}", file=sys.stderr); return 1
    if expected_arch in ("arm64", "aarch64") and host_machine not in ("arm64", "aarch64"):
        print(f"FAIL: target {args.target} arch {expected_arch} does not match host {host_machine}", file=sys.stderr); return 1
    env, flags = sanitized_environment(args.target, entry)
    compiler = run([entry["cxx"], "--version"], env=env)
    version_line = compiler.splitlines()[0] if compiler else ""
    regex = entry.get("compiler_version_regex")
    if regex and not re.search(regex, version_line):
        print(f"FAIL: compiler pin mismatch for {args.target}: {version_line!r} does not match {regex!r}", file=sys.stderr)
        return 1
    tracked_status = git_value(["status", "--porcelain", "--untracked-files=no"])
    if tracked_status:
        print("FAIL: tracked source tree has uncommitted changes before release build", file=sys.stderr)
        return 1
    env_record = {
        "schema": "nift-release-build-environment-v1",
        "target": args.target,
        "contract_sha256": hashlib.sha256(contract_path.read_bytes()).hexdigest(),
        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "git_commit": git_value(["rev-parse", "HEAD"]),
        "git_tree": git_value(["rev-parse", "HEAD^{tree}"]),
        "tracked_status": tracked_status,
        "host": {"platform": platform.platform(), "machine": platform.machine(), "python": sys.version.split()[0]},
        "pin": entry,
        "effective_flags": flags,
        "compilers": {
            "cc": run([entry["cc"], "--version"], env=env),
            "cxx": compiler,
            "ld": run(["ld", "--version"], env=env),
            "make": run(["make", "--version"], env=env),
        },
        "sanitized_env": {k: env.get(k, "") for k in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "LDLIBS", "LIBFFI_CFLAGS", "SOURCE_DATE_EPOCH")},
    }
    if args.write_github_env:
        write_github_env(args.write_github_env, env, flags, entry)
    if args.write_shell_env:
        import shlex
        lines = [f"export CC={shlex.quote(env['CC'])}", f"export CXX={shlex.quote(env['CXX'])}"]
        for key in ("CFLAGS", "CXXFLAGS", "LDFLAGS", "LDLIBS", "LIBFFI_CFLAGS", "SOURCE_DATE_EPOCH"):
            if key in env: lines.append(f"export {key}={shlex.quote(env[key])}")
        lines.append("unset MAKEFLAGS MFLAGS ARCHFLAGS CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH LD_PRELOAD LD_LIBRARY_PATH")
        pathlib.Path(args.write_shell_env).write_text("\n".join(lines) + "\n")
    if args.out:
        pathlib.Path(args.out).write_text(json.dumps(env_record, indent=2, sort_keys=True) + "\n")
    if args.prepare_only:
        print(json.dumps({"ok": True, "target": args.target, "compiler": version_line})); return 0
    command = args.command or args.extra or ["make", "-j2"]
    if command and command[0] == "--": command = command[1:]
    if not command:
        print("FAIL: empty build command", file=sys.stderr); return 1
    print("release_build:", " ".join(command), "target=", args.target, "compiler=", version_line, flush=True)
    proc = subprocess.run(command, env=env)
    return proc.returncode
if __name__ == "__main__":
    raise SystemExit(main())
