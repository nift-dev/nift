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
    # Batched checks preserve sequential remove/add alias semantics and
    # prerequisite protection while validating conflict state incrementally.
    data = json.loads((root / ".nift/tracked.json").read_text())
    data["tracked"] += [
        {"name": "base", "title": "", "template": "templates/template.html"},
        {"name": "user", "title": "", "template": "templates/template.html", "depends": ["base"]},
    ]
    (root / ".nift/tracked.json").write_text(json.dumps(data, separators=(",", ":")) + "\n")
    deps_bad = root / "deps-bad.jsonl"
    deps_bad.write_text(json.dumps({"op": "remove", "name": "base"}) + "\n")
    p = run(root, "track", "--batch", str(deps_bad), ok=False)
    check("batch: prerequisite removal refused", p.returncode != 0 and "depends on it" in p.stderr and "user" in p.stderr, p.stderr)
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: refused prerequisite unchanged", "base" in saved and "user" in saved, sorted(saved))
    deps_ok = root / "deps-ok.jsonl"
    deps_ok.write_text(json.dumps({"op": "remove", "name": "user"}) + "\n" + json.dumps({"op": "remove", "name": "base"}) + "\n")
    run(root, "track", "--batch", str(deps_ok))
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: dependent removed first allows prerequisite removal", sorted(saved) == ["d", "e", "f", "g"], saved)
    run(root, "track", "/", "Root", "templates/template.html")
    alias_swap = root / "alias-swap.jsonl"
    alias_swap.write_text(json.dumps({"op": "remove", "name": "/"}) + "\n" + json.dumps({"op": "add", "name": "index"}) + "\n")
    run(root, "track", "--batch", str(alias_swap))
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: remove-then-add alias path allowed", "index" in saved and "/" not in saved, sorted(saved))
    alias_conflict = root / "alias-conflict.jsonl"
    alias_conflict.write_text(json.dumps({"op": "add", "name": "/"}) + "\n")
    p = run(root, "track", "--batch", str(alias_conflict), ok=False)
    check("batch: alias path conflict refused", p.returncode != 0 and "already managed" in p.stderr, p.stderr)
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: alias conflict atomic", "index" in saved and "/" not in saved, sorted(saved))
    both = root / "both.jsonl"
    both.write_text("\n".join([
        json.dumps({"op": "add", "name": "tree/", "template": "templates/template.html"}),
        json.dumps({"op": "add", "name": "tree/index", "template": "templates/template.html"}),
    ]) + "\n")
    p = run(root, "track", "--batch", str(both), ok=False)
    check("batch: in-batch alias path conflict refused", p.returncode != 0 and "already managed" in p.stderr, p.stderr)
    saved = {e["name"]: e for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]}
    check("batch: in-batch conflict atomic", "tree/" not in saved and "tree/index" not in saved, sorted(saved))
    bulk = root / "bulk.jsonl"
    bulk.write_text("\n".join([
        json.dumps({"op": "remove", "name": "index"}),
        *[json.dumps({"op": "add", "name": f"bulk/{i}", "template": "templates/template.html"}) for i in range(300)],
        json.dumps({"op": "remove", "name": "e"}),
    ]) + "\n")
    run(root, "track", "--batch", str(bulk))
    saved = [e["name"] for e in json.loads((root / ".nift/tracked.json").read_text())["tracked"]]
    check("batch: bulk registry order preserved", saved == ["d", "f", "g"] + [f"bulk/{i}" for i in range(300)], saved[:8])
    check("batch: bulk content files created", all((root / f"content/bulk/{i}.html").exists() for i in range(300)), "")
print(f"PASS v422 tracking registry ({CHECKS} checks)")
