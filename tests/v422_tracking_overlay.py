#!/usr/bin/env python3
"""v4.22 transactional tracking overlay and indexed mutation contracts."""
import argparse, json, os, pathlib, shutil, subprocess, sys, tempfile, threading, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
A = AP.parse_args()
if sys.platform == "win32":
    print("SKIP v422 tracking overlay on Windows (POSIX metadata contracts)")
    sys.exit(77)
NIFT = str(pathlib.Path(A.nift).resolve())
ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD="8")
CHECKS = 0
def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond: raise AssertionError(f"{label}: {detail}")
def run(root, *args, env=None, ok=True):
    e = dict(ENV)
    if env: e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, text=True, capture_output=True)
    if ok and p.returncode != 0: raise AssertionError(f"{args} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0: raise AssertionError(f"{args} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p
def setup(root, n=24):
    (root/".nift/public").mkdir(parents=True); (root/"content/p").mkdir(parents=True)
    (root/"templates").mkdir(); (root/"public").mkdir()
    (root/".nift/config.json").write_text(json.dumps({"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":"templates/t.html","build-threads":2,"incremental-mode":"modified"}}))
    (root/"templates/t.html").write_text("T:$[page.title]|@content")
    tr=[]
    for i in range(n):
        name=f"p/{i}"; tr.append({"name":name,"title":f"T{i}","template":"templates/t.html"})
        (root/f"content/{name}.html").write_text(f"body{i}\n")
    (root/".nift/tracked.json").write_text(json.dumps({"tracked":tr}))
def names(root):
    return [e["name"] for e in json.loads((root/".nift/tracked.json").read_text())["tracked"]]
def cache(root): return root/".nift/public/tracked-cache.bin"
def overlay(root): return root/".nift/public/tracked-overlay.bin"
def index(root): return root/".nift/public/tracking-index.bin"

with tempfile.TemporaryDirectory(prefix="nift-v422-overlay-") as td:
    scratch = pathlib.Path(td)
    root = scratch/"main"; root.mkdir(); setup(root)
    run(root, "build", "--all")
    check("initial: index", index(root).is_file())
    cache_mtime = cache(root).stat().st_mtime_ns
    run(root, "track", "extra/one", "Extra", "templates/t.html")
    check("add: json and overlay", "extra/one" in names(root) and overlay(root).is_file())
    check("add: base cache untouched", cache(root).stat().st_mtime_ns == cache_mtime)
    # A new content parent is not in sidecar-cache.bin yet; status must still
    # accept the base tracked cache and preserve the overlay.
    run(root, "status")
    check("add: new content parent keeps cache and overlay",
          cache(root).stat().st_mtime_ns == cache_mtime and overlay(root).is_file())
    run(root, "build", "extra/one")
    check("add: targeted build/dependency create", (root/"public/extra/one.html").is_file())
    run(root, "status")
    check("add: overlay survives status", overlay(root).is_file())
    run(root, "cp", "p/1", "p/copied")
    check("cp: content copied", (root/"content/p/copied.html").read_text() == "body1\n")
    run(root, "build", "p/copied")
    check("cp: output", (root/"public/p/copied.html").read_text() == "T:T1|body1")
    run(root, "mv", "p/2", "p/moved")
    check("mv: json updated", "p/2" not in names(root) and "p/moved" in names(root))
    run(root, "build", "p/moved")
    check("mv: output", (root/"public/p/moved.html").read_text() == "T:T2|body2")
    # alias path collision (index vs root route)
    run(root, "track", "index", "Index", "templates/t.html")
    p = run(root, "track", "/", "Root", "templates/t.html", ok=False)
    check("conflict: alias rejected", p.returncode != 0 and "resolves to" in p.stderr, p.stderr)
    # A tracked template may not alias its own content/output path.
    (root/"content/p/tconf.html").write_text("x")
    p = run(root, "track", "p/tconf", "TC", "content/p/tconf.html", ok=False)
    check("conflict: template=content rejected", p.returncode != 0 and "template path" in p.stderr, p.stderr)
    (root/"public/p/oconf.html").parent.mkdir(parents=True, exist_ok=True)
    (root/"public/p/oconf.html").write_text("x")
    p = run(root, "track", "p/oconf", "OC", "public/p/oconf.html", ok=False)
    check("conflict: template=output rejected", p.returncode != 0 and "template path" in p.stderr, p.stderr)
    check("conflict: template cases left registry unchanged", "p/tconf" not in names(root) and "p/oconf" not in names(root), names(root))
    # adjacent + trailing removals
    run(root, "untrack", "p/0", "p/1", "p/2")
    check("remove: multi spans", not any(x in names(root) for x in ("p/0","p/1","p/2")))
    run(root, "untrack", "p/23")
    check("remove: last entry", "p/23" not in names(root))
    run(root, "build")
    check("remove: overlay survives build", overlay(root).is_file())
    # crash at each stage for add and remove
    for point, expect in (("after-wal", False), ("after-json", False), ("after-overlay", True)):
        r = scratch/f"crash-{point}"; r.mkdir(); setup(r); run(r, "build", "--all")
        p = subprocess.run([NIFT,"track","c/new","C","templates/t.html"], cwd=r,
                           env=dict(ENV, NIFT_TEST_TRACKING_CRASH_AT=point), text=True, capture_output=True)
        check(f"crash {point}: interrupted", p.returncode != 0)
        run(r, "status")
        check(f"crash {point}: recovered state", ("c/new" in names(r)) == expect, names(r))
        check(f"crash {point}: valid json", json.loads((r/".nift/tracked.json").read_text())["tracked"])
    # crash during deletion rolls back or commits exactly
    for point, expect_removed in (("after-wal", False), ("after-json", False), ("after-overlay", True)):
        r = scratch/f"crash-del-{point}"; r.mkdir(); setup(r); run(r, "build", "--all")
        p = subprocess.run([NIFT,"untrack","p/3"], cwd=r,
                           env=dict(ENV, NIFT_TEST_TRACKING_CRASH_AT=point), text=True, capture_output=True)
        check(f"del crash {point}: interrupted", p.returncode != 0)
        run(r, "status")
        check(f"del crash {point}: recovered state", ("p/3" not in names(r)) == expect_removed, names(r))
    # external timestamp-preserving edit invalidates overlay
    r = scratch/"external"; r.mkdir(); setup(r); run(r, "build", "--all")
    run(r, "track", "x/new", "X", "templates/t.html")
    src = r/".nift/tracked.json"; st = src.stat()
    text = src.read_text().replace('"title":"T1"', '"title":"U1"')
    # compact appended entry vs original json spacing; ensure replacement occurs
    if '"title": "T1"' in text: text = text.replace('"title": "T1"', '"title": "U1"')
    check("external: same size edit", len(text.encode()) == st.st_size)
    src.write_text(text); os.utime(src, ns=(st.st_atime_ns, st.st_mtime_ns))
    run(r, "status")
    run(r, "build")
    check("external: overlay retired", not overlay(r).exists())
    check("external: tracked preserved", "x/new" in names(r))
    # corrupted overlay/WAL recover safely
    r = scratch/"corrupt"; r.mkdir(); setup(r); run(r, "build", "--all")
    run(r, "track", "y/new", "Y", "templates/t.html")
    overlay(r).write_bytes(b"garbage")
    run(r, "status")
    check("corrupt overlay: repaired json", "y/new" in names(r))
    # torn WAL from a crash before JSON was touched is discarded safely
    r = scratch/"tornwal"; r.mkdir(); setup(r); run(r, "build", "--all")
    run(r, "track", "w/new", "W", "templates/t.html")
    wal = r/".nift/public/tracking-wal.bin"
    wal.write_bytes(b"torn")
    run(r, "status")
    check("torn wal: discarded", not wal.exists() and "w/new" in names(r))
    run(r, "build")
    # crash during a mutation over an existing overlay preserves the prior overlay
    r = scratch/"overlay-crash"; r.mkdir(); setup(r); run(r, "build", "--all")
    run(r, "track", "z/one", "One", "templates/t.html")
    check("overlay crash: first overlay", overlay(r).is_file() and "z/one" in names(r))
    p = subprocess.run([NIFT,"track","z/two","Two","templates/t.html"], cwd=r,
                       env=dict(ENV, NIFT_TEST_TRACKING_CRASH_AT="after-json"), text=True, capture_output=True)
    check("overlay crash: interrupted", p.returncode != 0)
    run(r, "status")
    check("overlay crash: prior entry preserved", "z/one" in names(r) and "z/two" not in names(r), names(r))
    check("overlay crash: prior overlay refreshed", overlay(r).is_file())
    run(r, "build", "z/one")
    check("overlay crash: prior entry builds", (r/"public/z/one.html").read_text() == "T:One|")
    # compaction via bounded limit
    r = scratch/"compact"; r.mkdir(); setup(r); run(r, "build", "--all")
    cenv = {"NIFT_TRACKING_OVERLAY_MAX_OPS": "8"}
    for i in range(12):
        run(r, "track", f"b/{i}", f"B{i}", "templates/t.html", env=cenv)
    check("compaction: all entries present", len(names(r)) == 36 and all(f"b/{i}" in names(r) for i in range(12)))
    check("compaction: valid json", len(json.loads((r/".nift/tracked.json").read_text())["tracked"]) == 36)
    run(r, "build")
    run(r, "status")
    check("compaction: base cache rebuilt for next mutations", cache(r).is_file() and index(r).is_file())
    run(r, "track", "b/post1", "P1", "templates/t.html", env=cenv)
    run(r, "track", "b/post2", "P2", "templates/t.html", env=cenv)
    check("compaction: overlay resumes after compaction", overlay(r).is_file() and "b/post2" in names(r))
    run(r, "build", "b/post2")
    check("compaction: post-compaction targeted build", (r/"public/b/post2.html").is_file())
    # add-remove-readd keeps one live entry and stable ordering
    r = scratch/"readd"; r.mkdir(); setup(r); run(r, "build", "--all")
    run(r, "track", "z/re", "First", "templates/t.html")
    run(r, "untrack", "z/re")
    run(r, "track", "z/re", "Second", "templates/t.html")
    run(r, "track", "z/tmp", "Tmp", "templates/t.html")
    run(r, "track", "z/live", "Live", "templates/t.html")
    run(r, "untrack", "z/tmp")
    check("readd: single json entry", [e["name"] for e in json.loads((r/".nift/tracked.json").read_text())["tracked"]].count("z/re") == 1)
    check("readd: latest title", next(e["title"] for e in json.loads((r/".nift/tracked.json").read_text())["tracked"] if e["name"] == "z/re") == "Second")
    run(r, "status")
    run(r, "build", "z/re")
    check("readd: targeted output", (r/"public/z/re.html").read_text() == "T:Second|")
    run(r, "build", "z/live")
    check("readd: later target output", (r/"public/z/live.html").read_text() == "T:Live|")
    p = run(r, "info", "--names")
    names_info = json.loads(p.stdout[p.stdout.index("{"):])
    check("readd: names single and ordered", names_info["tracked"].count("z/re") == 1 and names_info["tracked"].index("z/re") < names_info["tracked"].index("z/live"))
    # compaction preserves full base entry metadata and handles a first batch above the op cap
    r = scratch/"compact-meta"; r.mkdir()
    (r/".nift/public").mkdir(parents=True); (r/"content/p").mkdir(parents=True)
    (r/"templates").mkdir(); (r/"public").mkdir()
    (r/".nift/config.json").write_text(json.dumps({"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":"templates/t.html","build-threads":2,"incremental-mode":"modified"}}))
    (r/"templates/t.html").write_text("T:$[page.title]|@content")
    (r/"templates/fm.txt").write_text("key: value\n")
    tr=[]
    for i in range(12):
        name=f"p/{i}"; tr.append({"name":name,"title":f"T{i}","template":"templates/t.html","minify":False,"type":"page","frontmatter":"templates/fm.txt","output-ext":".htm"})
        (r/f"content/{name}.html").write_text(f"body{i}\n")
    (r/".nift/tracked.json").write_text(json.dumps({"tracked":tr}))
    run(r, "build", "--all")
    cenv = {"NIFT_TRACKING_OVERLAY_MAX_OPS": "8"}
    run(r, "untrack", *[f"p/{i}" for i in range(9)], env=cenv)
    data = json.loads((r/".nift/tracked.json").read_text())["tracked"]
    check("compact-meta: first batch compaction", len(data) == 3 and {e["name"] for e in data} == {"p/9","p/10","p/11"})
    check("compact-meta: fields preserved", all(e.get("minify") is False and e.get("type") == "page" and e.get("frontmatter") == "templates/fm.txt" and e.get("output-ext") == ".htm" for e in data))
    run(r, "status")
    run(r, "build")
    check("compact-meta: output uses preserved field", (r/"public/p/9.htm").is_file())
    # concurrent disjoint mutations + readers
    r = scratch/"concurrent"; r.mkdir(); setup(r); run(r, "build", "--all")
    errors = []
    def worker(i):
        p = subprocess.run([NIFT,"track",f"c/{i}",f"C{i}","templates/t.html"], cwd=r, env=ENV, text=True, capture_output=True)
        if p.returncode != 0: errors.append((i,p.stderr))
    readers = []
    def reader():
        p = subprocess.run([NIFT,"status"], cwd=r, env=ENV, text=True, capture_output=True)
        if p.returncode != 0: errors.append(("status",p.stderr))
    threads = [threading.Thread(target=worker,args=(i,)) for i in range(6)] + [threading.Thread(target=reader) for _ in range(3)]
    for t in threads: t.start()
    for t in threads: t.join()
    check("concurrent: no errors", not errors, errors)
    check("concurrent: all tracked", all(f"c/{i}" in names(r) for i in range(6)))
    run(r, "build")
    # Batch additions larger than the current registry count, and first add
    # after the registry is emptied, must stay on the lightweight path.
    r = scratch/"batch-grow"; r.mkdir(); setup(r, n=8); run(r, "build", "--all")
    manifest = r/"grow.jsonl"
    manifest.write_text("\n".join(json.dumps({"op":"track","name":f"grown/{i}","title":f"G{i}","template":"templates/t.html"}) for i in range(9)) + "\n")
    run(r, "track", "--batch", str(manifest))
    check("batch grow: all additions applied", all(f"grown/{i}" in names(r) for i in range(9)) and len(names(r)) == 17, names(r))
    check("batch grow: overlay active", overlay(r).is_file())
    r = scratch/"batch-empty"; r.mkdir(); setup(r, n=8); run(r, "build", "--all")
    run(r, "untrack", *[f"p/{i}" for i in range(8)])
    check("empty registry: all removed", names(r) == [], names(r))
    run(r, "track", "fresh/one", "One", "templates/t.html")
    check("empty registry: first add accepted", names(r) == ["fresh/one"], names(r))
    check("empty registry: content created", (r/"content/fresh/one.html").is_file())
    # Valid JSON with a top-level property after "tracked" must still mutate.
    r = scratch/"extra-key"; r.mkdir(); setup(r, n=8)
    data = json.loads((r/".nift/tracked.json").read_text())
    (r/".nift/tracked.json").write_text("{\"tracked\":" + json.dumps(data["tracked"]) + ",\"meta\":\"x\"}")
    run(r, "build", "--all")
    run(r, "track", "extra/key", "Key", "templates/t.html")
    check("extra key: mutation accepted", "extra/key" in names(r), names(r))
    run(r, "status")
    # cp/mv full and lightweight paths reject a destination whose output path
    # aliases the template path.
    r = scratch/"cp-template-conflict"; r.mkdir()
    for d in (".nift/public", "content", "templates"): (r/d).mkdir(parents=True)
    (r/".nift/config.json").write_text(json.dumps({"config":{"content-dir":"content/","content-ext":".html","output-dir":"templates/","output-ext":".html","default-template":"templates/t.html","build-threads":2,"incremental-mode":"modified"}}))
    (r/"templates/t.html").write_text("T:$[page.title]|@content")
    (r/"content/a.html").write_text("a\n")
    (r/".nift/tracked.json").write_text(json.dumps({"tracked":[{"name":"a","title":"A","template":"templates/t.html"}]}))
    run(r, "build", "--all")
    p = run(r, "cp", "a", "t", ok=False)
    check("cp: template=output conflict rejected", p.returncode != 0 and "template path" in p.stderr, p.stderr)
    check("cp: conflict left registry unchanged", names(r) == ["a"], names(r))
    check("cp: no orphan destination content", not (r/"content/t.html").exists())
    p = run(r, "mv", "a", "t", ok=False)
    check("mv: template=output conflict rejected", p.returncode != 0 and "template path" in p.stderr, p.stderr)
    check("mv: conflict left source tracked", names(r) == ["a"], names(r))
print(f"PASS v422 tracking overlay ({CHECKS} checks)")
