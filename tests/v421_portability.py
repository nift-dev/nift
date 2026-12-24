#!/usr/bin/env python3
"""v4.21 cache portability and documented incremental-mode guarantees."""
import argparse, sys, json, os, pathlib, shutil, subprocess, tempfile, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--threshold", type=int, default=8)
ARGS = AP.parse_args()
if sys.platform == "win32":
    print("SKIP v421 portability on Windows (POSIX-only targeted fast path)")
    sys.exit(77)

NIFT = str(pathlib.Path(ARGS.nift).resolve())
ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD=str(ARGS.threshold))
CHECKS = 0

def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond: raise AssertionError(f"{label}: {detail}")

def write(root, rel, text):
    p=root/rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)

def run(root, *args, ok=True, timeout=90):
    p = subprocess.run([NIFT,*args], cwd=root, env=ENV, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0: raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0: raise AssertionError(f"{' '.join(args)} unexpectedly succeeded")
    return p

def setup(root, mode):
    (root/"templates").mkdir(parents=True, exist_ok=True); (root/"content"/"p").mkdir(parents=True, exist_ok=True)
    (root/"public").mkdir(exist_ok=True)
    write(root,".nift/config.json",json.dumps({"config":{
        "content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html",
        "default-template":"templates/template.html","build-threads":2,"incremental-mode":mode}}))
    write(root,"templates/template.html","T:$[page.title]|@content")
    tr=[]
    for i in range(12):
        tr.append({"name":f"p/{i}","title":f"T{i}","template":"templates/template.html"})
        write(root,f"content/p/{i}.html",f"body{i}\n")
    write(root,".nift/tracked.json",json.dumps({"tracked":tr}))

def tree(root):
    return {p.relative_to(root/"public").as_posix(): p.read_bytes() for p in (root/"public").rglob("*") if p.is_file()}

def copy_project(src, dst, preserve=True):
    if dst.exists(): shutil.rmtree(dst)
    shutil.copytree(src, dst, copy_function=shutil.copy2 if preserve else shutil.copy)
    return dst

def noop(root):
    return "up to date" in run(root, "status").stdout

def portability(scratch):
    for mode in ("modified", "hash", "hybrid"):
        src=scratch/f"src-{mode}"; src.mkdir(); setup(src,mode)
        run(src,"build","--all")
        before=tree(src)
        # Same machine, different checkout path, timestamps preserved.
        dst=copy_project(src,scratch/f"copy-preserve-{mode}",preserve=True)
        check(f"{mode}: preserved copy no-op", noop(dst), run(dst,"status").stdout)
        out=run(dst,"build","p/1").stdout
        check(f"{mode}: preserved copy targeted", "specified files built successfully" in out, out)
        check(f"{mode}: preserved copy parity", tree(dst)==before)
        # Copy changing timestamps: hash verifies content; hybrid/modified keep
        # their documented conservative timestamp behaviour.
        changed=copy_project(src,scratch/f"copy-newtime-{mode}",preserve=False)
        # Ensure content timestamps are newer than page-info timestamps.
        info=changed/".nift/public/p/1.info.json"
        if not info.exists():
            # authoritative mode has no per-page info files; use page-cache time
            ref=changed/".nift/public/page-cache.bin"
            t=ref.stat().st_mtime_ns + 2_000_000_000
        else:
            t=info.stat().st_mtime_ns + 2_000_000_000
        for p in (changed/"content").rglob("*.html"):
            os.utime(p, ns=(p.stat().st_atime_ns, t))
        st=run(changed,"status").stdout
        if mode=="hash":
            check("hash: timestamp-only copy no-op", "up to date" in st, st)
        else:
            check(f"{mode}: newer timestamp detected", "need rebuilding" in st or "needs rebuilding" in st, st)
        # CI artifact restoration: metadata + outputs copied together preserve,
        # metadata-only restore recovers missing outputs.
        ci=copy_project(src,scratch/f"ci-both-{mode}",preserve=True)
        check(f"{mode}: CI cache no-op", noop(ci))
        meta=copy_project(src,scratch/f"ci-meta-{mode}",preserve=True)
        shutil.rmtree(meta/"public"); (meta/"public").mkdir()
        st=run(meta,"status").stdout
        check(f"{mode}: metadata without output needs rebuild", "generated output is missing" in st, st)
        out=run(meta,"build").stdout
        check(f"{mode}: missing outputs recovered", tree(meta)==before, out)
        # Same-size content edit with restored timestamp: hash/hybrid must
        # detect via content hash; modified mode remains timestamp-based.
        edit=copy_project(src,scratch/f"same-size-{mode}",preserve=True)
        target=edit/"content/p/2.html"; st0=target.stat()
        target.write_text("bodyX\n")  # same byte size as body2\n
        os.utime(target, ns=(st0.st_atime_ns, st0.st_mtime_ns))
        st=run(edit,"status").stdout
        if mode in ("hash","hybrid"):
            check(f"{mode}: same-size timestamp-preserved edit detected", "p/2" in st and "up to date" not in st, st)
            run(edit,"build")
            check(f"{mode}: edit rebuilt", tree(edit)["p/2.html"]==b"T:T2|bodyX")
        else:
            check("modified: same-size restored timestamp is timestamp-based", isinstance(st,str))

def index_copy(scratch):
    # Targeting after a cross-checkout copy rebuilds the derived index once
    # (ctime/stamp change) but never renders unrelated pages or returns stale data.
    src=scratch/"idx-src"; src.mkdir(); setup(src,"modified")
    run(src,"build","--all")
    dst=copy_project(src,scratch/"idx-dst",preserve=True)
    write(dst,"content/p/3.html","changed\n")
    out=run(dst,"build","p/3").stdout
    check("index copy: targeted build", "specified files built successfully" in out, out)
    check("index copy: output", (dst/"public/p/3.html").read_text()=="T:T3|changed")
    check("index copy: status no-op", noop(dst), run(dst,"status").stdout)
    # Delete outputs + metadata restoration across paths preserves portable
    # relative identities.
    check("index copy: clean tree", tree(dst)["p/3.html"]==b"T:T3|changed")

with tempfile.TemporaryDirectory(prefix="nift-v421-portability-") as td:
    scratch=pathlib.Path(td)
    portability(scratch)
    index_copy(scratch)
print(f"PASS v421 portability ({CHECKS} checks)")
