#!/usr/bin/env python3
"""Certify the documented Windows persistent-service support boundary."""
from __future__ import annotations
import argparse, json, pathlib, subprocess, tempfile

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--require-windows", action="store_true")
    args = ap.parse_args()
    import os, sys
    on_windows = (os.name == "nt" or sys.platform.startswith("win")
                  or sys.platform.startswith("cygwin") or sys.platform.startswith("msys"))
    if args.require_windows and not on_windows:
        print("FAIL: this diagnostic must run on native Windows", file=sys.stderr)
        return 1
    nift = os.path.abspath(args.nift)
    with tempfile.TemporaryDirectory(prefix="nift-win-service-") as d:
        root = pathlib.Path(d)
        (root / ".nift").mkdir(parents=True)
        (root / ".nift/config.json").write_text(json.dumps({"config": {"tasks": {
            "svc": {"command": "timeout /t 5", "persistent": True, "cache": False}
        }}}))
        p = subprocess.run([nift, "run", "svc", "--json"], cwd=root,
                           text=True, capture_output=True, timeout=30)
        try:
            report = json.loads(p.stdout)
        except Exception:
            report = {}
        combined = p.stdout + "\n" + p.stderr
        if on_windows:
            ok = (p.returncode != 0 and report.get("status") == "failed" and
                  "persistent services are not implemented on Windows" in combined)
            print(json.dumps({"platform": "windows" if sys.platform.startswith("win") else sys.platform,
                              "boundary": "persistent-services-unsupported",
                              "diagnostic_present": ok, "exit_code": p.returncode}))
            return 0 if ok else 1
        print(json.dumps({"platform": "non-windows", "checked": False}))
        return 0
if __name__ == "__main__":
    raise SystemExit(main())
