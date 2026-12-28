#!/usr/bin/env python3
"""v4.24 full-build memory regression guards.

Protects the two diagnosed per-page full-build RSS regressions:
  * retaining one DependencyStatus per unique source (v4.23 status map);
  * retaining every unique page body in shared_source_cache_ for the whole
    build instead of only shared templates/data.
Also covers the no-info-file finalisation scan guard indirectly through
authoritative full builds with no complex pages. Cache accounting is
deterministic (NIFT_CACHE_STATS) and independent of host allocator noise.
"""
import json, os, re, signal, subprocess, sys, tempfile
from pathlib import Path

NIFT = str(Path(os.environ.get("NIFT_BIN", "./nift")).resolve())
checks = 0
fails = []


def check(label, cond, detail=""):
    global checks
    checks += 1
    if not cond:
        fails.append(label)
        print(f"  FAIL {label}: {detail}", flush=True)


def make(root, pages, mode, vm=True):
    (root / ".nift").mkdir(parents=True)
    (root / "public").mkdir()
    (root / "content").mkdir()
    (root / "templates").mkdir()
    cfg = {"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
        "output-ext": ".html", "default-template": "templates/t.html",
        "build-threads": 2, "incremental-mode": mode, "optional-content": True,
    }}
    (root / ".nift/config.json").write_text(json.dumps(cfg))
    (root / ".nift/tracked.json").write_text(json.dumps({"tracked": [
        {"name": f"p{i}", "title": f"P{i}", "template": "templates/t.html"} for i in range(1, pages + 1)]}))
    (root / "templates/t.html").write_text("<!doctype html><title>$[title]</title><main>@content</main>\n")
    for i in range(1, pages + 1):
        (root / f"content/p{i}.html").write_text(f"<p>page body {i} " + ("x" * 60) + "</p>\n")
    return cfg


def main():
    pages = 240
    with tempfile.TemporaryDirectory(prefix="nift-mem-regression-") as td:
        for mode in ("modified", "hash", "hybrid"):
            root = Path(td) / mode
            make(root, pages, mode)
            env = dict(os.environ, NIFT_CACHE_STATS="1", NIFT_VM_TEMPLATES="fallback",
                       NIFT_INFO_PACK_THRESHOLD="8", NIFT_MEM_STATS="1")
            p = subprocess.run([NIFT, "build", "--all"], cwd=root, env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=120)
            check(f"{mode}: full build succeeds", p.returncode == 0, p.stderr[-500:])
            out = p.stdout + p.stderr
            m = re.search(r"NIFT_CACHE_STATS phase=workers-joined source_entries=(\d+) source_bytes=(\d+) status_entries=(\d+) hash_entries=(\d+) json_entries=(\d+)", out)
            check(f"{mode}: cache stats emitted", m is not None, out[-500:])
            if m:
                source_entries, source_bytes, statuses, hashes, jsons = map(int, m.groups())
                # Only shared templates/data should remain; unique page bodies
                # must not be retained in the build-wide cache.
                check(f"{mode}: shared source cache bounded",
                      source_entries <= 8 and source_bytes < pages * 80,
                      f"entries={source_entries} bytes={source_bytes}")
                check(f"{mode}: per-source status map bounded",
                      statuses <= 8, f"status_entries={statuses}")
                check(f"{mode}: observed hash map bounded",
                      hashes <= 8, f"hash_entries={hashes}")
                check(f"{mode}: json cache bounded", jsons <= 8, f"json_entries={jsons}")
            check(f"{mode}: output exists", (root / "public/p1.html").is_file())
            # Authoritative full build with no .info.json must succeed and leave
            # a clean no-op (also exercises the finalisation metadata path).
            p2 = subprocess.run([NIFT, "build"], cwd=root, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=120)
            check(f"{mode}: no-op after full build", p2.returncode == 0 and "up to date" in (p2.stdout + p2.stderr), p2.stdout + p2.stderr)
            if mode == "modified":
                check(f"{mode}: no per-page info files under authoritative metadata",
                      not list((root / ".nift/public").rglob("*.info.json")))
    if fails:
        print(f"v4.24 memory regression: {len(fails)} of {checks} checks FAILED")
        return 1
    print(f"PASS v4.24 memory regression: {checks} checks")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
