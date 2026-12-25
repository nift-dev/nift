#!/usr/bin/env python3
"""v4.22 compact streaming tracked-registry serialization contract."""
import json, os, pathlib, subprocess, tempfile
NIFT = os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift"))
CHECKS = 0
def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError(f"{label}: {detail}")
def write(root, rel, text):
    p = root / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)
def run(root, *args, ok=True):
    p = subprocess.run([NIFT, *args], cwd=root, capture_output=True, text=True)
    if ok and p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    return p
with tempfile.TemporaryDirectory(prefix="nift-v422-registry-") as td:
    root = pathlib.Path(td)
    for d in (".nift", "templates", "content", "public"):
        (root / d).mkdir(parents=True, exist_ok=True)
    write(root, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 1, "incremental-mode": "modified"}}))
    write(root, "templates/template.html", "@content")
    entries = [
        {"name": "a", "title": "A", "template": "templates/template.html",
         "content-ext": ".txt", "output-ext": ".htm", "minify": True,
         "paginate": {"items-per-page": 5, "template": "templates/pag.html", "separator": "templates/sep.html"},
         "type": "article", "frontmatter": "none", "pre-build": "a.pre.f", "post-build": "a.post.f",
         "depends": ["b"]},
        {"name": "b", "title": "B", "template": "templates/template.html"},
    ]
    write(root, ".nift/tracked.json", json.dumps({"tracked": entries}))
    write(root, "content/a.txt", "a")
    write(root, "content/b.html", "b")
    # Any tracking mutation must preserve every optional field.
    run(root, "track", "c", "C", "templates/template.html")
    raw = (root / ".nift/tracked.json").read_text()
    check("compact: single line output", raw.count("\n") == 1 and raw.endswith("\n"), raw[:120])
    data = json.loads(raw)
    saved = {e["name"]: e for e in data["tracked"]}
    check("fields: entries preserved", set(saved) == {"a", "b", "c"}, saved)
    a = saved["a"]
    check("fields: extensions", a["content-ext"] == ".txt" and a["output-ext"] == ".htm", a)
    check("fields: minify/type/frontmatter", a["minify"] is True and a["type"] == "article" and a["frontmatter"] == "none", a)
    check("fields: pagination", a["paginate"] == {"items-per-page": 5, "template": "templates/pag.html", "separator": "templates/sep.html"}, a)
    check("fields: hooks/depends", a["pre-build"] == "a.pre.f" and a["post-build"] == "a.post.f" and a["depends"] == ["b"], a)
    # Rename rewrites prerequisite references through the same serializer.
    run(root, "mv", "b", "renamed")
    data = json.loads((root / ".nift/tracked.json").read_text())
    saved = {e["name"]: e for e in data["tracked"]}
    check("rename: prerequisite updated", saved["a"]["depends"] == ["renamed"], saved)
    check("rename: replacement present", "renamed" in saved and "b" not in saved, sorted(saved))
    # Untrack removes the entry and keeps the registry compact.
    run(root, "untrack", "a")
    data = json.loads((root / ".nift/tracked.json").read_text())
    check("untrack: entry removed", sorted(e["name"] for e in data["tracked"]) == ["c", "renamed"], data)
print(f"PASS v422 tracking registry ({CHECKS} checks)")
