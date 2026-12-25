#!/usr/bin/env python3
"""v4.22 lightweight loop-emission plan cache correctness contract."""
import json, os, pathlib, shutil, subprocess, sys, tempfile
NIFT = os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift"))
with tempfile.TemporaryDirectory(prefix="nift-v422-plan-") as td:
    root = pathlib.Path(td)
    for d in ("templates", "content/p", ".nift", "public"):
        (root / d).mkdir(parents=True, exist_ok=True)
    (root / ".nift/config.json").write_text(json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 2, "incremental-mode": "modified"}}))
    (root / "templates/template.html").write_text(
        '<ul>@for(x : [1,2,3]){<li>$[x]</li>}</ul>\n@content')
    tracked = []
    for i in range(64):
        tracked.append({"name": f"p/{i}", "title": f"T{i}", "template": "templates/template.html"})
        (root / f"content/p/{i}.html").write_text(f"body{i}\n")
    (root / ".nift/tracked.json").write_text(json.dumps({"tracked": tracked}))
    p = subprocess.run([NIFT, "build", "--all"], cwd=root, capture_output=True, text=True)
    if p.returncode != 0:
        raise SystemExit(p.stdout + p.stderr)
    for i in range(64):
        got = (root / f"public/p/{i}.html").read_text()
        want = "<ul><li>1</li><li>2</li><li>3</li></ul>\nbody" + str(i)
        if got != want:
            raise SystemExit(f"p/{i}: {got!r} != {want!r}")
    # Changed content reuses the same immutable syntax-only plan.
    (root / "content/p/7.html").write_text("changed7\n")
    p = subprocess.run([NIFT, "build"], cwd=root, capture_output=True, text=True)
    if p.returncode != 0:
        raise SystemExit(p.stdout + p.stderr)
    got = (root / "public/p/7.html").read_text()
    if got not in ("<ul><li>1</li><li>2</li><li>3</li></ul>\nchanged7", "<ul><li>1</li><li>2</li><li>3</li></ul>\nchanged7\n"):
        raise SystemExit(f"incremental plan output mismatch: {got!r}")
print("PASS v422 template plan")
