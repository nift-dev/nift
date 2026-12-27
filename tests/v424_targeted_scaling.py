#!/usr/bin/env python3
"""v4.24 targeted-build architecture and scaling guards.

Regression context: v4.23's post-targeted sidecar update called
ensure_info_pack_loaded() on the partial tracked model, which built the full
page-cache by-name table (O(total pages) time and memory) even though only one
page was requested. These checks pin the architectural invariants
deterministically through NIFT_TARGETED_STATS/NIFT_PACK_STATS, and supplement
them with a tolerant 10k-vs-100k wall/RSS scaling check and targeted-build
correctness across modes, engines, overlays and shared dependencies.
"""
import argparse
import json
import os
import pathlib
import resource
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

AP = argparse.ArgumentParser()
AP.add_argument("--nift", default=os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift")))
AP.add_argument("--small", type=int, default=10000)
AP.add_argument("--large", type=int, default=100000)
AP.add_argument("--samples", type=int, default=3)
ARGS = AP.parse_args()
if sys.platform == "win32":
    print("SKIP v424 targeted scaling on Windows (POSIX authoritative page-cache path)")
    sys.exit(77)

NIFT = str(pathlib.Path(ARGS.nift).resolve())
BASE_ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD="8", NIFT_VM="0")
CHECKS = 0


def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError(f"{label}: {detail}")


def write(root, rel, text):
    p = pathlib.Path(root) / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)


def run(root, *args, env=None, ok=True, timeout=180):
    e = dict(BASE_ENV)
    if env:
        e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, capture_output=True, text=True, timeout=timeout)
    if ok and p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0:
        raise AssertionError(f"{' '.join(args)} unexpectedly succeeded\n{p.stdout}\n{p.stderr}")
    return p


def timed_run(root, args, env):
    e = dict(BASE_ENV)
    e.update(env)
    with tempfile.TemporaryFile() as out_f, tempfile.TemporaryFile() as err_f:
        t0 = time.perf_counter()
        p = subprocess.Popen([NIFT, *args], cwd=root, env=e, stdout=out_f, stderr=err_f)
        pid, status, usage = os.wait4(p.pid, 0)
        elapsed = (time.perf_counter() - t0) * 1000.0
        p.returncode = os.waitstatus_to_exitcode(status)
        out_f.seek(0)
        err_f.seek(0)
        stdout = out_f.read().decode(errors="replace")
        stderr = err_f.read().decode(errors="replace")
        rss = usage.ru_maxrss
        if sys.platform == "darwin":
            rss //= 1024
        return p.returncode, elapsed, stdout, stderr, rss


def make_project(root, count, template="T:$[page.name]:$[page.title]|@content", shared=False):
    maybe_skip_partials = not shared
    write(root, ".nift/config.json", json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/template.html",
        "build-threads": 4, "incremental-mode": "modified", "optional-content": True,
        "minify-exts": []}}))
    write(root, "templates/template.html", template)
    if shared:
        write(root, "data/shared.json", '{"v":"1"}')
    tracked = []
    for i in range(count):
        name = f"p/{i}"
        tracked.append({"name": name, "title": f"T{i}", "template": "templates/template.html"})
        write(root, f"content/{name}.html", f"body-{i}\n")
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}, separators=(",", ":")))
    (pathlib.Path(root) / "public").mkdir(exist_ok=True)
    return maybe_skip_partials


def parse_targeted_stats(stderr):
    rows = []
    for line in stderr.splitlines():
        if line.startswith("NIFT_TARGETED_STATS "):
            fields = {}
            for token in line.split()[1:]:
                if "=" in token:
                    k, v = token.split("=", 1)
                    fields[k] = v
            rows.append(fields)
    return rows


def assert_targeted_clean(stderr, expected_total, expected_materialized):
    rows = parse_targeted_stats(stderr)
    check("targeted stats present", len(rows) >= 1, stderr[-500:])
    row = rows[-1]
    check("targeted success", row.get("targeted") == "1" and row.get("success") == "1", row)
    check("targeted partial tracked", row.get("partial") == "1", row)
    check("targeted bounded materialisation", int(row.get("materialized", "-1")) == expected_materialized, row)
    check("targeted total count", int(row.get("total", "-1")) == expected_total, row)
    check("targeted page-cache unmaterialised", row.get("pack_materialized") == "0", row)
    check("targeted no page-cache load", "NIFT_PACK_STATS" not in stderr, stderr[-500:])


def assert_global_fast_control(stderr, total):
    check("global fast pack stats present", "NIFT_PACK_STATS loaded=1" in stderr, stderr[-500:])
    check("global fast no full page index", "full_index=0" in stderr and "full_index=1" not in stderr, stderr[-500:])
    check("global fast sidecar path", f"path=fast pages={total}" in stderr, stderr[-500:])


def assert_no_full_index(stderr):
    check("page cache stats absent", "NIFT_PACK_STATS" not in stderr, stderr[-500:])


def build_full_fixture(root, count, settle=False):
    p = run(root, "build", "--all", timeout=600)
    if settle:
        time.sleep(2.1)
    check("full build rc", p.returncode == 0)
    check("full authoritative marker", (pathlib.Path(root) / ".nift/public/authoritative-metadata").is_file())
    check("full page cache", (pathlib.Path(root) / ".nift/public/page-cache.bin").is_file())
    p = run(root, "build", env={"NIFT_PACK_STATS": "1", "NIFT_AUTH_FAST_STATS": "1"})
    assert_global_fast_control(p.stderr, count)


def scaling_case(work):
    small_root = work / "small"
    large_root = work / "large"
    make_project(small_root, ARGS.small)
    make_project(large_root, ARGS.large)
    build_full_fixture(small_root, ARGS.small, settle=True)
    build_full_fixture(large_root, ARGS.large, settle=True)

    # Deterministic architectural checks on both sizes.
    for root, count in ((small_root, ARGS.small), (large_root, ARGS.large)):
        target = "p/1"
        p = run(root, "build", target, env={"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1", "NIFT_TRACKED_STATS": "1"})
        assert_targeted_clean(p.stderr, count, 1)
        check("targeted clean output", (root / "public/p/1.html").read_text() == "T:p/1:T1|body-1")
        check("targeted sidecar exists", (root / ".nift/public/authoritative-fast.bin").is_file())
        p = run(root, "status", env={"NIFT_AUTH_FAST_STATS": "1"})
        check("targeted edit sidecar fast status", f"path=fast pages={count}" in p.stderr and "up to date" in p.stdout, p.stderr + p.stdout)

        content = root / "content/p/1.html"
        original = content.read_text()
        content.write_text(original + "MARKER-TARGET-EDIT\n")
        p = run(root, "build", target, env={"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1"})
        assert_targeted_clean(p.stderr, count, 1)
        check("targeted edit output", "MARKER-TARGET-EDIT" in (root / "public/p/1.html").read_text())
        p = run(root, "status", env={"NIFT_AUTH_FAST_STATS": "1"})
        check("targeted edit fast status after edit", f"path=fast pages={count}" in p.stderr and "up to date" in p.stdout, p.stderr + p.stdout)
        content.write_text(original)

    # Tolerant scaling check: v4.23's full page-cache index grew RSS by ~8 MiB
    # and elapsed time with project size at 100k; a fixed build stays nearly
    # flat. Keep the thresholds loose enough for shared CI runners.
    def measure(root, count):
        times, rss = [], []
        for _ in range(ARGS.samples):
            rc, ms, out, err, peak = timed_run(root, ["build", "p/1"], {"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1"})
            check("scaling sample rc", rc == 0, err)
            assert_targeted_clean(err, count, 1)
            times.append(ms)
            rss.append(peak)
        return statistics.median(times), statistics.median(rss)

    small_ms, small_rss = measure(small_root, ARGS.small)
    large_ms, large_rss = measure(large_root, ARGS.large)
    check("targeted wall scaling", large_ms <= max(small_ms * 3.0, small_ms + 25.0),
          f"small={small_ms:.2f}ms large={large_ms:.2f}ms")
    rss_limit = small_rss + 4 * 1024
    check("targeted RSS scaling", large_rss <= rss_limit,
          f"small_rss={small_rss}KiB large_rss={large_rss}KiB limit={rss_limit}KiB")

    # Multi-target batches on the large project stay on the partial path.
    for count in (10, 100, 1000):
        names = [f"p/{i}" for i in range(count)]
        p = run(large_root, "build", *names, env={"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1"}, timeout=300)
        assert_targeted_clean(p.stderr, ARGS.large, count)
        check(f"targeted {count} output", (large_root / f"public/{names[count - 1]}.html").is_file())

    # Negative controls: the deterministic guard rejects the old regression's
    # page-cache materialisation signature.
    forged_old = ("NIFT_TARGETED_STATS targeted=1 success=1 partial=1 materialized=1 total=100000 pack_materialized=1\n"
                  "NIFT_PACK_STATS loaded=1 tracked_count=100000 full_index=1\n")
    rejected = False
    try:
        assert_targeted_clean(forged_old, 100000, 1)
    except AssertionError:
        rejected = True
    check("negative control rejects full page-cache table", rejected)
    rejected = False
    try:
        assert_no_full_index("NIFT_PACK_STATS loaded=1 tracked_count=100000 full_index=1\n")
    except AssertionError:
        rejected = True
    check("negative control rejects page-cache load", rejected)


def correctness_case(work):
    root = work / "tiny"
    n = 128
    make_project(root, n)
    build_full_fixture(root, n)

    # Targeted edit must not mark an unrelated dirty page clean.
    write(root, "content/p/5.html", "dirty-unrelated\n")
    p = run(root, "build", "p/1", env={"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1"})
    assert_targeted_clean(p.stderr, n, 1)
    st = run(root, "status")
    check("unrelated dirty page remains dirty", "p/5" in st.stdout and "p/1" not in st.stdout.split("p/5", 1)[0], st.stdout)

    # Shared template change: targeted page gets new template, others stay dirty
    # until a global build, then match a clean rebuild.
    write(root, "templates/template.html", "U:$[page.name]:$[page.title]|@content")
    run(root, "build", "p/1")
    check("shared template targeted output", (root / "public/p/1.html").read_text().startswith("U:p/1:T1|"), (root / "public/p/1.html").read_text())
    st = run(root, "status")
    check("shared template leaves others dirty", "need rebuilding" in st.stdout and "p/2" in st.stdout, st.stdout)
    run(root, "build", "--all")
    check("shared template full output", (root / "public/p/2.html").read_text().startswith("U:p/2:T2|"))
    st = run(root, "status")
    check("shared template settled", "up to date" in st.stdout, st.stdout)

    # Shared data dependency changes propagate through targeted and global builds.
    shared = work / "shared"
    make_project(shared, 32, template='S:@json(shared, "data/shared.json")$[shared.v]|@content', shared=True)
    build_full_fixture(shared, 32)
    write(shared, "data/shared.json", '{"v":"2"}')
    run(shared, "build", "p/1", env={"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1"})
    check("shared data targeted output", (shared / "public/p/1.html").read_text() == "S:2|body-1", (shared / "public/p/1.html").read_text())
    st = run(shared, "status")
    check("shared data leaves others dirty", "need rebuilding" in st.stdout and "p/2" in st.stdout, st.stdout)
    run(shared, "build", "--all")
    check("shared data full output", (shared / "public/p/2.html").read_text() == "S:2|body-2")

    # Tracking overlay: add -> targeted base + overlay page -> remove -> re-add.
    ov = work / "overlay"
    make_project(ov, 32)
    build_full_fixture(ov, 32)
    write(ov, "content/p/new.html", "new-page\n")
    manifest = ov / ".batch-add.jsonl"
    manifest.write_text(json.dumps({"op": "add", "name": "p/new", "title": "New", "template": "templates/template.html"}, separators=(",", ":")) + "\n")
    run(ov, "track", "--batch", str(manifest))
    p = run(ov, "build", "p/1", "p/new", env={"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1"})
    assert_targeted_clean(p.stderr, 33, 2)
    check("overlay base/target outputs", (ov / "public/p/1.html").is_file() and (ov / "public/p/new.html").read_text() == "T:p/new:New|new-page")
    run(ov, "rm", "p/new")
    check("removed overlay page output", not (ov / "public/p/new.html").exists() and not (ov / "content/p/new.html").exists())
    write(ov, "content/p/new.html", "new-again\n")
    manifest.write_text(json.dumps({"op": "add", "name": "p/new", "title": "Again", "template": "templates/template.html"}, separators=(",", ":")) + "\n")
    run(ov, "track", "--batch", str(manifest))
    p = run(ov, "build", "p/new", env={"NIFT_PACK_STATS": "1", "NIFT_TARGETED_STATS": "1"})
    assert_targeted_clean(p.stderr, 33, 1)
    check("re-added overlay page output", (ov / "public/p/new.html").read_text() == "T:p/new:Again|new-again")

    # Opaque corrupt/missing derived metadata still recovers to correct output.
    for kind in ("corrupt-page-cache", "missing-public-metadata"):
        cp = work / kind
        make_project(cp, 32)
        build_full_fixture(cp, 32)
        if kind == "corrupt-page-cache":
            pc = cp / ".nift/public/page-cache.bin"
            raw = bytearray(pc.read_bytes())
            raw[len(raw) // 2] ^= 0x5a
            pc.write_bytes(bytes(raw))
        else:
            shutil.rmtree(cp / ".nift/public")
            (cp / "public").mkdir(exist_ok=True)
        run(cp, "build", "p/1")
        check(f"{kind}: output", (cp / "public/p/1.html").read_text() == "T:p/1:T1|body-1")
        run(cp, "build", "--all")
        check(f"{kind}: recovered full build", (cp / "public/p/2.html").read_text() == "T:p/2:T2|body-2")

    # All incremental modes and template engines keep targeted output equal to
    # a full rebuild after an edit.
    for mode in ("modified", "hash", "hybrid", "hybrid-exp"):
        for engine in ("legacy", "vm", "vm-strict"):
            d = work / f"m-{mode}-{engine}"
            make_project(d, 32)
            cfg = json.loads((d / ".nift/config.json").read_text())
            cfg["config"]["incremental-mode"] = mode
            cfg["config"]["template-engine"] = engine
            write(d, ".nift/config.json", json.dumps(cfg))
            run(d, "build", "--all")
            write(d, "content/p/1.html", "edited-for-matrix\n")
            run(d, "build", "p/1")
            targeted_out = (d / "public/p/1.html").read_text()
            run(d, "build", "--all")
            full_out = (d / "public/p/1.html").read_text()
            check(f"matrix {mode}/{engine}", targeted_out == full_out and "edited-for-matrix" in targeted_out,
                  f"targeted={targeted_out!r} full={full_out!r}")
            st = run(d, "status")
            check(f"matrix {mode}/{engine} settled", "up to date" in st.stdout, st.stdout)


def main():
    for name, fn in (("scaling", scaling_case), ("correctness", correctness_case)):
        with tempfile.TemporaryDirectory(prefix=f"nift-v424-{name}-") as td:
            fn(pathlib.Path(td))
    print(f"PASS v424 targeted build architecture and scaling ({CHECKS} checks)")

if __name__ == "__main__":
    main()
