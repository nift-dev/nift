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
    manifest = root / "batch.jsonl"
    manifest.write_text("\n".join([
        json.dumps({"op": "remove", "name": "c"}),
        json.dumps({"op": "add", "name": "d", "title": "", "template": "templates/template.html"}),
        json.dumps({"op": "add", "name": "e"}),
    ]) + "\n")
    run(root, "track", "--batch", str(manifest))
    data = json.loads((root / ".nift/tracked.json").read_text())
    saved = {e["name"]: e for e in data["tracked"]}
    check("batch: mixed add/remove", sorted(saved) == ["d", "e", "renamed"], saved)
    check("batch: explicit empty title preserved", saved["d"]["title"] == "", saved["d"])
    check("batch: default title/template", saved["e"]["title"] == "e" and saved["e"]["template"] == "templates/template.html", saved["e"])
    check("batch: content files created", (root / "content/d.html").exists() and (root / "content/e.html").exists())
    stdin_batch = json.dumps({"op": "remove", "name": "renamed"}) + "\n" + json.dumps({"op": "add", "name": "f", "template": "templates/template.html"}) + "\n"
    p = subprocess.run([NIFT, "track", "--batch", "-"], cwd=root, input=stdin_batch, capture_output=True, text=True)
    check("batch: stdin rc", p.returncode == 0, p.stderr)
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: stdin applied", sorted(saved) == ["d", "e", "f"], saved)
    bad = root / "bad.jsonl"
    bad.write_text(json.dumps({"op": "add", "name": "g"}) + "\nnot json\n")
    p = run(root, "track", "--batch", str(bad), ok=False)
    check("batch: invalid line refused", p.returncode != 0, p.stderr)
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: parse failure atomic", sorted(saved) == ["d", "e", "f"], saved)
    ensure = root / "ensure.jsonl"
    ensure.write_text("\n".join([
        json.dumps({"op": "ensure", "name": "d", "title": "ignored", "template": "templates/template.html"}),
        json.dumps({"op": "ensure", "name": "g", "title": "", "template": "templates/template.html"}),
    ]) + "\n")
    run(root, "track", "--batch", str(ensure))
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: ensure existing leaves metadata", saved["d"]["title"] == "", saved["d"])
    check("batch: ensure adds missing", sorted(saved) == ["d", "e", "f", "g"] and (root / "content/g.html").exists(), saved)
print(f"PASS v422 tracking registry ({CHECKS} checks)")
