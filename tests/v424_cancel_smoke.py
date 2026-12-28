#!/usr/bin/env python3
"""Portable v4.24 cancellation smoke for Linux, macOS, FreeBSD and Windows.

Uses only Nift's interruptible sleep hook and the deterministic pause seam: no
POSIX shell/pgrep assumptions. Full matrix coverage lives in
tests/v424_cancel_resume.py.
"""
import argparse, json, os, shutil, signal, stat, subprocess, tempfile, time
from pathlib import Path


def writable_rmtree(path):
    def onerror(func, p, exc):
        try:
            os.chmod(p, stat.S_IWRITE | stat.S_IREAD)
            func(p)
        except Exception:
            pass
    shutil.rmtree(path, onerror=onerror)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", default="./nift")
    a = ap.parse_args()
    nift = str(Path(a.nift).resolve())
    windows = os.name == "nt"
    base = Path(tempfile.mkdtemp(prefix="nift-cancel-smoke-"))
    try:
        root = base / "p"
        (root / ".nift").mkdir(parents=True)
        (root / "public").mkdir()
        (root / "content").mkdir()
        (root / "templates").mkdir()
        (root / "scripts").mkdir()
        (root / ".nift/config.json").write_text(json.dumps({"config": {
            "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
            "output-ext": ".html", "default-template": "templates/t.html",
            "build-threads": 1, "incremental-mode": "modified"}}))
        names = ["p1", "p2", "p3"]
        (root / ".nift/tracked.json").write_text(json.dumps({"tracked": [
            {"name": n, "title": n.upper(), "template": "templates/t.html"} for n in names]}))
        (root / "templates/t.html").write_text("$[title]|@content")
        for n in names:
            (root / f"content/{n}.html").write_text(f"body-{n}")
        env = dict(os.environ)
        p = subprocess.run([nift, "build", "--all"], cwd=root, env=env, capture_output=True, text=True, timeout=60)
        if p.returncode != 0:
            print("baseline failed", p.stdout, p.stderr); return 1

        # Cancel a forced build at a deterministic page boundary.
        ready = base / "ready"
        env.update({"NIFT_TEST_PAUSE_AT": "page-start:p2", "NIFT_TEST_PAUSE_READY": str(ready),
                    "NIFT_TEST_PAUSE_MS": "15000"})
        kwargs = {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if windows else {}
        proc = subprocess.Popen([nift, "build", "--all"], cwd=root, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kwargs)
        for _ in range(1500):
            if ready.exists() or proc.poll() is not None:
                break
            time.sleep(0.01)
        if not ready.exists():
            proc.kill(); out, err = proc.communicate()
            print("pause not reached", out, err); return 1
        if windows:
            proc.send_signal(signal.CTRL_BREAK_EVENT)
        else:
            proc.send_signal(signal.SIGINT)
        out, err = proc.communicate(timeout=20)
        expected = 130
        pending = json.loads((root / ".nift/failed.json").read_text()).get("pending", [])
        if proc.returncode != expected or pending != ["p2", "p3"] or (root / ".nift/.unfinished").exists():
            print("cancel failed", proc.returncode, out, err, pending); return 1
        if (root / "public/p1.html").read_text() != "P1|body-p1":
            print("completed page changed"); return 1
        p = subprocess.run([nift, "build"], cwd=root, env=env, capture_output=True, text=True, timeout=60)
        p2 = subprocess.run([nift, "build"], cwd=root, env=env, capture_output=True, text=True, timeout=60)
        if p.returncode != 0 or p2.returncode != 0 or "up to date" not in (p2.stdout + p2.stderr):
            print("resume failed", p.stdout, p.stderr, p2.stdout, p2.stderr); return 1
        if (root / "public/p3.html").read_text() != "P3|body-p3":
            print("resumed output wrong"); return 1

        # Interruptible sleep inside a per-page hook; must cancel quickly.
        (root / ".nift/failed.json").unlink(missing_ok=True)
        (root / "scripts/hook.f").write_text("sleep(5000)\n")
        tr = json.loads((root / ".nift/tracked.json").read_text())
        tr["tracked"][0]["pre-build"] = "scripts/hook.f"
        (root / ".nift/tracked.json").write_text(json.dumps(tr))
        (root / "content/p1.html").write_text("body-p1-v2")
        kwargs = {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if windows else {}
        proc = subprocess.Popen([nift, "build", "--all"], cwd=root, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kwargs)
        time.sleep(0.5)
        t0 = time.monotonic()
        if windows:
            proc.send_signal(signal.CTRL_BREAK_EVENT)
        else:
            proc.send_signal(signal.SIGINT)
        out, err = proc.communicate(timeout=20)
        if proc.returncode != 130 or time.monotonic() - t0 > 3.0 or (root / ".nift/.unfinished").exists():
            print("hook cancel failed", proc.returncode, round(time.monotonic() - t0, 2), out, err); return 1
        print("PASS v4.24 cancellation smoke (cancel/resume, hook interrupt)")
        return 0
    finally:
        writable_rmtree(base)


if __name__ == "__main__":
    raise SystemExit(main())
