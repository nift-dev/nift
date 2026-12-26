#!/usr/bin/env python3
"""v4.21 page-cache delta overlay stress, compaction and corruption contracts."""
import argparse, sys, json, os, pathlib, random, shutil, subprocess, tempfile, time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--builds", type=int, default=1000)
AP.add_argument("--threshold", type=int, default=8)
ARGS = AP.parse_args()
if sys.platform == "win32":
    print("SKIP v421 delta stress on Windows (POSIX-only targeted fast path)")
    sys.exit(77)

NIFT = str(pathlib.Path(ARGS.nift).resolve())
ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD=str(ARGS.threshold))
CHECKS = 0

def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError(f"{label}: {detail}")

def write(root, rel, text):
    p = root / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)

def run(root, *args, ok=True, timeout=120):
    p = subprocess.run([NIFT, *args], cwd=root, env=ENV, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0: raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0: raise AssertionError(f"{' '.join(args)} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p

def setup(root, count=50, mode="modified"):
    (root / "templates").mkdir(parents=True, exist_ok=True)
    (root / "content" / "p").mkdir(parents=True, exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    write(root, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 2, "incremental-mode": mode}}))
    write(root, "templates/template.html", "T:$[page.title]|@content")
    tracked = []
    for i in range(count):
        tracked.append({"name": f"p/{i}", "title": f"T{i}", "template": "templates/template.html"})
        write(root, f"content/p/{i}.html", f"body{i}\n")
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))

def delta(root): return root / ".nift/public/page-cache-delta.bin"
def page(root, i): return (root / "public" / f"p/{i}.html").read_text()

def build_pair(root, target, content):
    write(root, f"content/p/{target}.html", content)
    run(root, "build", f"p/{target}")

def stress(scratch, builds):
    root = scratch / "stress"; root.mkdir(); setup(root, count=60)
    run(root, "build", "--all")
    rng = random.Random(421)
    started = time.perf_counter()
    first_chunk = None
    last_chunk = None
    samples = []
    for i in range(builds):
        # Mix repeated edits of one page with distributed pages.
        target = 3 if i % 3 == 0 else rng.randrange(60)
        content = f"v{i}\n"
        write(root, f"content/p/{target}.html", content)
        t0 = time.perf_counter()
        run(root, "build", f"p/{target}")
        samples.append(time.perf_counter() - t0)
        if page(root, target) != f"T:T{target}|{content.rstrip()}":
            raise AssertionError(f"output mismatch at build {i} for p/{target}")
        if (i + 1) == max(1, builds // 10): first_chunk = sum(samples) / len(samples)
        if (i + 1) == builds: last_chunk = sum(samples[-max(1, builds // 10):]) / max(1, builds // 10)
    elapsed = time.perf_counter() - started
    size = delta(root).stat().st_size if delta(root).exists() else 0
    check("stress: delta bounded", size <= (1 << 20) + 65536, size)
    check("stress: delta exists", size > 0)
    check("stress: latency bounded", (sum(samples[-max(1, builds // 10):]) / max(1, builds // 10)) < max(0.1, 4 * (first_chunk or 0.1)),
          f"first={first_chunk} last={last_chunk}")
    out = run(root, "status").stdout
    check("stress: status clean", "up to date" in out, out)
    print(f"stress {builds} builds: total={elapsed:.2f}s avg={elapsed/max(1,builds)*1000:.2f}ms first10%={first_chunk*1000:.2f}ms last10%={last_chunk*1000:.2f}ms delta={size}")

def faults(scratch):
    root = scratch / "faults"; root.mkdir(); setup(root, count=20)
    run(root, "build", "--all")
    # Torn tail after a valid delta: next targeted append truncates to the
    # header's committed size and commits its new record correctly.
    build_pair(root, 1, "one-a\n")
    with open(delta(root), "ab") as f: f.write(b"\x99\x88\x77\x66torn-tail")
    build_pair(root, 1, "one-b\n")
    out = run(root, "status").stdout
    check("torn tail: status clean after append", "up to date" in out, out)
    check("torn tail: output", page(root, 1) == "T:T1|one-b")
    # Truncated newest entry + changed content: status must not accept stale output.
    build_pair(root, 2, "two-a\n")
    data = delta(root).read_bytes()
    delta(root).write_bytes(data[:-5])
    write(root, "content/p/2.html", "two-b\n")
    out = run(root, "status").stdout
    check("truncated entry: stale output detected", "p/2" in out and "up to date" not in out, out)
    build_pair(root, 2, "two-b\n")
    check("truncated entry: targeted repaired output", page(root, 2) == "T:T2|two-b")
    out = run(root, "status").stdout
    check("truncated entry: status clean", "up to date" in out, out)
    # Corruption of the newest record's payload after content change: global
    # status must rebuild instead of trusting the stale generated output.
    build_pair(root, 3, "three-a\n")
    data = bytearray(delta(root).read_bytes())
    data[-1] ^= 0x55
    delta(root).write_bytes(bytes(data))
    write(root, "content/p/3.html", "three-b\n")
    out = run(root, "status").stdout
    check("corrupt newest: stale output detected", "p/3" in out and "up to date" not in out, out)
    out = run(root, "build").stdout
    check("corrupt newest: full build repaired", "p/3" in out and page(root, 3) == "T:T3|three-b", out)
    check("corrupt newest: delta rewritten clean", delta(root).is_file())
    check("corrupt newest: status clean", "up to date" in run(root, "status").stdout)
    # Garbage header/downgrade-style rewrite.
    build_pair(root, 4, "four-a\n")
    delta(root).write_bytes(b"garbage")
    build_pair(root, 4, "four-b\n")
    check("garbage header: output", page(root, 4) == "T:T4|four-b")
    # Corrupting the whole delta loses derived entries recorded since the last
    # full base build; status must report those pending changes rather than
    # claim the site is current, and a full build must converge.
    st = run(root, "status").stdout
    check("garbage header: pending delta loss detected", "up to date" not in st and "p/3" in st, st)
    run(root, "build")
    check("garbage header: full recovery outputs",
          page(root, 1) == "T:T1|one-b" and page(root, 2) == "T:T2|two-b" and
          page(root, 3) == "T:T3|three-b" and page(root, 4) == "T:T4|four-b")
    check("garbage header: status clean after recovery", "up to date" in run(root, "status").stdout)
    # Corrupted middle record followed by a new targeted update: the append
    # validates the committed prefix, preserves valid records and rewrites a
    # clean delta so the new update is immediately visible to status.
    mid = scratch / "mid"; mid.mkdir(); setup(mid, count=12)
    run(mid, "build", "--all")
    run(mid, "build", "p/1")  # unchanged content; creates first delta entry
    run(mid, "build", "p/2")
    data = bytearray(delta(mid).read_bytes())
    data[70] ^= 0x33  # inside first entry payload
    delta(mid).write_bytes(bytes(data))
    write(mid, "content/p/3.html", "mid-three\n")
    out = run(mid, "build", "p/3").stdout
    check("mid corrupt append: output", "specified files built successfully" in out and page(mid, 3) == "T:T3|mid-three", out)
    st = run(mid, "status").stdout
    check("mid corrupt append: new update visible", "up to date" in st, st)

    # Corrupted middle record followed by new targeted updates: full build
    # converges and never accepts stale output.
    build_pair(root, 5, "five-a\n")
    build_pair(root, 6, "six-a\n")
    data = bytearray(delta(root).read_bytes())
    # Flip a byte inside the first entry region (after 56-byte header).
    data[70] ^= 0x33
    delta(root).write_bytes(bytes(data))
    build_pair(root, 5, "five-b\n")
    write(root, "content/p/6.html", "six-b\n")
    out = run(root, "status").stdout
    check("corrupt middle: changed page detected", "p/6" in out, out)
    run(root, "build")
    check("corrupt middle: outputs converged", page(root, 5) == "T:T5|five-b" and page(root, 6) == "T:T6|six-b")
    check("corrupt middle: status clean", "up to date" in run(root, "status").stdout)
    # Hash/hybrid targeted builds do not create or depend on the delta overlay.
    for mode in ("hash", "hybrid"):
        r = scratch / f"nod-{mode}"; r.mkdir(); setup(r, count=12, mode=mode)
        run(r, "build", "--all")
        build_pair(r, 1, f"{mode}-1\n")
        build_pair(r, 1, f"{mode}-2\n")
        check(f"{mode}: no delta file", not delta(r).exists())
        check(f"{mode}: status clean", "up to date" in run(r, "status").stdout)

with tempfile.TemporaryDirectory(prefix="nift-v421-delta-") as td:
    scratch = pathlib.Path(td)
    stress(scratch, ARGS.builds)
    faults(scratch)
print(f"PASS v421 delta stress/faults ({CHECKS} checks, {ARGS.builds} builds)")
