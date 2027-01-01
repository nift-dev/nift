#!/usr/bin/env python3
"""Black-box certification of the exact executable extracted from a release archive."""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, shutil, subprocess, sys, tarfile, tempfile, time, zipfile

def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""): h.update(c)
    return h.hexdigest()

def extract(archive, out):
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as z:
            for name in z.namelist():
                target = (out / name).resolve()
                if not str(target).startswith(str(out.resolve()) + os.sep) and target != out.resolve():
                    raise RuntimeError("unsafe zip member: " + name)
                z.extract(name, out)
    else:
        with tarfile.open(archive, "r:*") as t: t.extractall(out, filter="data")

def run(cmd, cwd, timeout=120):
    p = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", required=True); ap.add_argument("--archive", required=True)
    ap.add_argument("--provenance", required=True); ap.add_argument("--out", required=True)
    ap.add_argument("--version", default="4.26.0")
    args = ap.parse_args()
    archive = pathlib.Path(args.archive); provenance = json.loads(pathlib.Path(args.provenance).read_text())
    out = {"schema": "nift-exact-artifact-certification-v1", "target": args.target,
           "gate": f"exact_artifact_certification_{args.target}",
           "status": "failed", "commit": provenance.get("git", {}).get("commit"),
           "archive": archive.name, "archive_sha256": sha256(archive),
           "provenance_sha256": sha256(pathlib.Path(args.provenance)), "tests": {},
           "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}
    errors = []
    if provenance.get("target") != args.target: errors.append("provenance target mismatch")
    if not provenance.get("archives") or provenance["archives"][0].get("sha256") != out["archive_sha256"]:
        errors.append("archive checksum differs from provenance manifest")
    if not provenance.get("binaries"): errors.append("provenance missing executable identity")
    exe_sha = provenance.get("binaries", [{}])[0].get("sha256")
    with tempfile.TemporaryDirectory(prefix="nift-cert-artifact-") as td:
        td = pathlib.Path(td); extract(archive, td)
        exe_name = "nift.exe" if args.target.startswith("windows") else "nift"
        matches = [p for p in td.rglob("*") if p.is_file() and p.name == exe_name]
        if len(matches) != 1:
            errors.append(f"archive contains {len(matches)} {exe_name} files")
            binary = None
        else:
            binary = matches[0]
            out["executable"] = binary.name; out["executable_sha256"] = sha256(binary)
            if out["executable_sha256"] != exe_sha: errors.append("extracted executable differs from certified provenance executable")
        if binary is not None:
            def check(name, ok, detail=None):
                out["tests"][name] = {"ok": bool(ok), "detail": detail}
                if not ok: errors.append(f"{name} failed: {detail}")
            rc, so, se = run([str(binary), "--version"], td); check("version", rc == 0 and so.strip() == f"Nift v{args.version}", (rc, so, se))
            rc, so, se = run([str(binary), "eval", "40+2"], td); check("runtime_eval", rc == 0 and so.strip() == "42", (rc, so, se))
            site = td / "site"; (site / ".nift").mkdir(parents=True); (site / "content").mkdir(); (site / "templates").mkdir()
            (site / ".nift/config.json").write_text(json.dumps({"config": {"content-dir": "content/", "output-dir": "public/", "default-template": "templates/t.html", "incremental-mode": "modified"}}))
            (site / "templates/t.html").write_text("<html><body>$[title] @content</body></html>")
            (site / "content/index.html").write_text("<h1>Home</h1>\n"); (site / "content/page.html").write_text("<h1>Page</h1>\n")
            (site / ".nift/tracked.json").write_text(json.dumps({"tracked": [
                {"name": "index", "title": "Home", "template": "templates/t.html"},
                {"name": "page", "title": "Page", "template": "templates/t.html"}]}))
            rc, so, se = run([str(binary), "build", "--all"], site); check("website_full", rc == 0 and (site / "public/index.html").is_file(), (rc, so, se))
            rc, so, se = run([str(binary), "build"], site); check("website_noop", rc == 0 and "up to date" in so, (rc, so, se))
            (site / "content/page.html").write_text("<h1>Changed</h1>\n")
            rc, so, se = run([str(binary), "build", "page"], site); check("website_targeted", rc == 0 and "Changed" in (site / "public/page.html").read_text(), (rc, so, se))
            task = td / "task"; (task / ".nift").mkdir(parents=True); (task / "src").mkdir(); (task / "src/in.txt").write_text("exact\n")
            py = sys.executable
            code = "import pathlib; d=pathlib.Path('out'); d.mkdir(exist_ok=True); d.joinpath('result.txt').write_text(pathlib.Path('src/in.txt').read_text())"
            cmd = f'"{py}" -c "{code}"' if args.target.startswith("windows") else f"{py} -c {json.dumps(code)}"
            (task / ".nift/config.json").write_text(json.dumps({"config": {"tasks": {"build": {
                "command": cmd, "inputs": ["src/**"], "outputs": ["out/result.txt"], "cache": True}}}}))
            rc, so, se = run([str(binary), "run", "build", "--json"], task)
            try: d = json.loads(so)
            except Exception: d = {}
            check("task_execute", rc == 0 and d.get("status") == "executed" and (task / "out/result.txt").read_text() == "exact\n", (rc, so, se))
            shutil.rmtree(task / "out", ignore_errors=True)
            rc, so, se = run([str(binary), "run", "build", "--json"], task)
            try: d = json.loads(so)
            except Exception: d = {}
            check("task_cache_restore", rc == 0 and d.get("status") == "cache-hit" and (task / "out/result.txt").read_text() == "exact\n", (rc, so, se))
    out["status"] = "success" if not errors else "failed"; out["errors"] = errors
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"ok": not errors, "gate": out["gate"], "status": out["status"],
                      "executable_sha256": out.get("executable_sha256"), "tests": {k: v["ok"] for k, v in out["tests"].items()}}))
    return 0 if not errors else 1
if __name__ == "__main__":
    raise SystemExit(main())
