import json, os, pathlib, shutil, statistics, subprocess, sys, time
BASE=pathlib.Path("/home/nick/Repositories/nift/v422-work/tmp/tplbench")
BASE.mkdir(parents=True, exist_ok=True)
BIN_BASE="/home/nick/Repositories/nift/v421-work/nift/nift"
BIN_CAND="/home/nick/Repositories/nift/v422-work/nift/nift"
def make(name, n, template):
    root=BASE/f"{name}-{pathlib.Path(BIN_CAND).parent.parent.name}" # placeholder
    return root
def build_fixture(root, n, template):
    shutil.rmtree(root, ignore_errors=True)
    for d in (".nift","templates","content/p","public"): (root/d).mkdir(parents=True,exist_ok=True)
    (root/".nift/config.json").write_text(json.dumps({"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":"templates/template.html","build-threads":4,"incremental-mode":"modified"}}))
    (root/"templates/template.html").write_text(template)
    tracked=[]
    for i in range(n):
        tracked.append({"name":f"p/{i}","title":f"T{i}","template":"templates/template.html"})
        (root/f"content/p/{i}.html").write_text(f"body{i}\n")
    (root/".nift/tracked.json").write_text(json.dumps({"tracked":tracked}))
def run(binary, root):
    t0=time.perf_counter(); p=subprocess.run([binary,"build","--all"],cwd=root,capture_output=True); dt=time.perf_counter()-t0
    if p.returncode: raise SystemExit(p.stderr[-1000:].decode(errors="replace"))
    return dt
def abba(name, n, template, runs=5):
    fixtures={}
    for label,binary in (("base",BIN_BASE),("cand",BIN_CAND)):
        root=BASE/f"{name}-{label}"
        build_fixture(root,n,template)
        # initial build warms metadata? all builds are --all anyway; prime FS cache
        run(binary,root)
        fixtures[label]=(binary,root)
    samples={"base":[],"cand":[]}
    order=["base","cand","cand","base"]*runs
    for label in order:
        b,r=fixtures[label]
        samples[label].append(run(b,r))
    for label in samples: samples[label].sort()
    mb=statistics.median(samples["base"]); mc=statistics.median(samples["cand"])
    print(f"{name}: base={mb*1000:.1f}ms cand={mc*1000:.1f}ms delta={(1-mc/mb)*100:.1f}% base_samples={[round(x*1000,1) for x in samples['base'][:5]]} cand_samples={[round(x*1000,1) for x in samples['cand'][:5]]}")
static = '<!doctype html><html><head><title>$[title]</title></head><body>@content' + ('<section class="x"><span>$[page.title]</span><p>literal text here</p></section>'*40) + '</body></html>'
paths = ''.join(f'<li>$[title]|$[page.name]</li>' for _ in range(60)) + '@content'
loop = '<ul>' + ''.join(f'<li>$[x]</li>' for _ in range(12)) + '</ul>@content'
abba("static-literal", 1500, static)
abba("paths-admitted", 1500, paths)
abba("loop-plan", 1500, loop)
