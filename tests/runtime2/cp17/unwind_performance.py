#!/usr/bin/env python3
"""Unwind traversal performance guard.

The unwind analysis must inspect only handle-bearing container kinds. A frame
that built 300k unique strings and no handles must not walk those strings; the
old linear-search traversal took ~9 s here, while a container-only walk is
sub-second. The probe uses generous thresholds so it fails only on a real
quadratic/all-heap regression, not on ordinary machine variation.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

PROGRAM = '''fn(work(n)) {
  a := []
  i := 0
  while (i < n) { a.push("s" + i); i = i + 1 }
  throw error("stop")
}
try { work(%d) } catch(e) { print(e.message) }
'''
# (element count, maximum wall seconds)
CASES = ((100000, 2.5), (300000, 5.0))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    args = ap.parse_args()
    nift = os.path.abspath(args.nift)
    failures = 0
    with tempfile.TemporaryDirectory(prefix="cp17-unwind-perf-") as tmp:
        root = Path(tmp)
        for count, limit in CASES:
            (root / "case.f").write_text(PROGRAM % count)
            env = dict(os.environ, NIFT_VM="require", NO_COLOR="1")
            started = time.perf_counter()
            proc = subprocess.run([nift, "case.f"], cwd=root, env=env, stdin=subprocess.DEVNULL,
                                  capture_output=True, timeout=60)
            elapsed = time.perf_counter() - started
            problems = []
            if proc.returncode != 0 or proc.stdout != b"stop\n" or proc.stderr:
                problems.append("unexpected result rc=%d stdout=%r stderr=%r" %
                                (proc.returncode, proc.stdout, proc.stderr[-200:]))
            if elapsed > limit:
                problems.append("%d unique strings took %.3fs (limit %.1fs)" % (count, elapsed, limit))
            if problems:
                failures += 1
                print("FAIL unwind_performance %d: %s" % (count, "; ".join(problems)))
            else:
                print("ok   unwind_performance %d: %.3fs" % (count, elapsed))
    print(("PASS" if not failures else "FAIL") + " unwind performance: %d case(s), %d failure(s)" %
          (len(CASES), failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
