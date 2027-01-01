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

def run(cmd, cwd, timeout=120, env=None):
    e = os.environ.copy()
    if env: e.update(env)
    p = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True, timeout=timeout, env=e)
    return p.returncode, p.stdout, p.stderr

def make_site(site, mode):
    (site / ".nift").mkdir(parents=True, exist_ok=True)
    (site / "content").mkdir(parents=True, exist_ok=True)
    (site / "templates").mkdir(parents=True, exist_ok=True)
    (site / ".nift/config.json").write_text(json.dumps({"config": {
        "content-dir": "content/", "output-dir": "public/",
        "default-template": "templates/t.html", "incremental-mode": mode}}))
    (site / "templates/t.html").write_text("<html><body>$[title] @content</body></html>")
    (site / "content/index.html").write_text("<h1>Home</h1>\n")
    (site / "content/page.html").write_text("<h1>Page</h1>\n")
    (site / "content/shared.html").write_text("<h1>Shared</h1>\n")
    (site / ".nift/tracked.json").write_text(json.dumps({"tracked": [
        {"name": "index", "title": "Home", "template": "templates/t.html"},
        {"name": "page", "title": "Page", "template": "templates/t.html"},
        {"name": "shared", "title": "Shared", "template": "templates/t.html"}]}))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", required=True); ap.add_argument("--archive", required=True)
    ap.add_argument("--provenance", required=True); ap.add_argument("--out", required=True)
    ap.add_argument("--version", default="4.26.0")
    args = ap.parse_args()
    archive = pathlib.Path(args.archive); provenance = json.loads(pathlib.Path(args.provenance).read_text())
    out = {"schema": "nift-exact-artifact-certification-v1", "gate": f"exact_artifact_certification_{args.target}",
           "target": args.target, "platform": args.target,
           "status": "failed", "commit": provenance.get("git", {}).get("commit"),
           "archive": archive.name, "archive_sha256": sha256(archive),
           "provenance_sha256": sha256(pathlib.Path(args.provenance)), "tests": {},
           "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}
    errors = []
    record = lambda name, ok, detail=None: (out["tests"].__setitem__(name, {"ok": bool(ok), "detail": detail}), None if ok else errors.append(f"{name} failed: {detail}"))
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
            rc, so, se = run([str(binary), "--version"], td)
            record("version", rc == 0 and so.strip() == f"Nift v{args.version}", (rc, so, se))
            rc, so, se = run([str(binary), "--help"], td)
            record("help", rc == 0 and ("Usage" in so + se or "Nift" in so + se), (rc, so, se))
            rc, so, se = run([str(binary), "eval", "40+2"], td)
            record("runtime_eval", rc == 0 and so.strip() == "42", (rc, so, se))
            rc, so, se = run([str(binary), "eval", "(2 + 3) * 4"], td)
            record("runtime_expression", rc == 0 and so.strip() == "20", (rc, so, se))
            for mode in ("modified", "hash", "hybrid"):
                site = td / f"site-{mode}"; make_site(site, mode)
                rc, so, se = run([str(binary), "build", "--all"], site)
                ok = rc == 0 and all((site / "public" / f"{n}.html").is_file() for n in ("index", "page", "shared"))
                record(f"website_full_{mode}", ok, (rc, so, se))
                rc, so, se = run([str(binary), "build"], site)
                record(f"website_noop_{mode}", rc == 0 and "up to date" in so, (rc, so, se))
                (site / "content/page.html").write_text("<h1>Changed</h1>\n")
                rc, so, se = run([str(binary), "build", "page"], site)
                record(f"website_targeted_{mode}", rc == 0 and "Changed" in (site / "public/page.html").read_text(), (rc, so, se))
                (site / "content/page.html").write_text("<h1>Edited</h1>\n")
                rc, so, se = run([str(binary), "build"], site)
                record(f"website_edit_{mode}", rc == 0 and "Edited" in (site / "public/page.html").read_text(), (rc, so, se))
            task = td / "task"; (task / ".nift").mkdir(parents=True); (task / "src").mkdir(); (task / "src/in.txt").write_text("exact\n")
            py = sys.executable
            code = "import pathlib; d=pathlib.Path('out'); d.mkdir(exist_ok=True); d.joinpath('result.txt').write_text(pathlib.Path('src/in.txt').read_text())"
            cmd = f'"{py}" -c "{code}"' if args.target.startswith("windows") else f"{py} -c {json.dumps(code)}"
            (task / ".nift/config.json").write_text(json.dumps({"config": {"tasks": {"build": {
                "command": cmd, "inputs": ["src/**"], "outputs": ["out/result.txt"], "cache": True}}}}))
            rc, so, se = run([str(binary), "run", "build", "--json"], task)
            try: d = json.loads(so)
            except Exception: d = {}
            record("task_execute", rc == 0 and d.get("status") == "executed" and (task / "out/result.txt").read_text() == "exact\n", (rc, so, se))
            shutil.rmtree(task / "out", ignore_errors=True)
            rc, so, se = run([str(binary), "run", "build", "--json"], task)
            try: d = json.loads(so)
            except Exception: d = {}
            record("task_cache_restore", rc == 0 and d.get("status") == "cache-hit" and (task / "out/result.txt").read_text() == "exact\n", (rc, so, se))
            repo = pathlib.Path(__file__).resolve().parents[1]
            portable = repo / "tests" / "v425_task_runner_crossplatform.py"
            if portable.is_file():
                rc, so, se = run([sys.executable, str(portable)], td, timeout=600, env={"NIFT_BIN": str(binary)})
                record("task_runner_crossplatform_suite", rc == 0, (rc, so[-1000:], se[-1000:]))
            extended = repo / "tests" / "v426_task_runner.py"
            if extended.is_file() and not args.target.startswith("windows"):
                rc, so, se = run([sys.executable, str(extended)], td, timeout=900, env={"NIFT_BIN": str(binary)})
                record("task_runner_v426_suite", rc == 0, (rc, so[-1000:], se[-1000:]))
    out["status"] = "success" if not errors else "failed"; out["errors"] = errors
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"ok": not errors, "gate": out["gate"], "status": out["status"],
                      "executable_sha256": out.get("executable_sha256"), "tests": {k: v["ok"] for k, v in out["tests"].items()}}))
    return 0 if not errors else 1
if __name__ == "__main__":
    raise SystemExit(main())
