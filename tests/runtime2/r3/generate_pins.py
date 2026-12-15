#!/usr/bin/env python3
"""Generate the exact R3 approval pins from reviewed differential runs.

  tests/runtime2/r3/generate_pins.py --nift ./nift [--output FILE]

The default certification run (`vm_adversarial --seed 1 --count 600`), the
seed-2 normally/sanitized run (`--seed 2 --count 60 --per-family 250`), the
mutation gate's seed-3 run (`--seed 3 --count 40 --per-family 120`), the
cp11 forward corpus and the R3 suite's forward cases are executed. Every
difference whose source is not a pre-existing `names-*` case is recorded with:
source sha256, actual filename, complete legacy result and complete VM result
(stdout, path-normalised stderr with the basename preserved, exit). R3 pins
are approved only by an exact match on all of these.

The tool deliberately empties the in-memory pin set while collecting, so it
cannot mistake an existing pin for evidence that a difference disappeared.
"""
import argparse
import collections
import hashlib
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
REPO = os.path.dirname(os.path.dirname(TESTS))
sys.path.insert(0, TESTS)

import vm_adversarial as va  # noqa: E402
import vm_adversarial_gen as gen  # noqa: E402
import vm_policies as vp  # noqa: E402
import vm_r3_declarations as r3  # noqa: E402

CP11 = os.path.join(TESTS, "vm-corpus", "cp11")
CP11_FILES = [
    "review_n1_loop_decl_type.f", "review2_m1_prepare_type.f", "review2_m1_param_caller_scope.f",
    "review2_m2_dup_arg_eval.f", "review2_m3_string_arg_name.f", "review2_m3_string_arg_number.f",
]


def items(seed, count, per_family=None):
    out = []
    for family in gen.FAMILIES:
        programs = list(gen.FAMILIES[family](seed, count))
        if per_family and len(programs) > per_family:
            stride = len(programs) / per_family
            programs = [programs[int(k * stride)] for k in range(per_family)]
        out += programs
    return out


def run_file(nift, src, filename, mode):
    d = tempfile.mkdtemp(prefix="r3-pin-run-")
    path = os.path.join(d, filename)
    with open(path, "wb") as handle:
        handle.write(src)
    env = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
    env.update(NIFT_VM=mode, HOME=d, TMPDIR=d, LANG="C")
    p = subprocess.run([nift, filename], cwd=d, env=env, capture_output=True, timeout=120)
    return p.stdout, vp._pin_stream(p.stderr), p.returncode


def row(name, family, filename, src, legacy, vm):
    digest = hashlib.sha256(src).hexdigest()
    return (digest, filename), {
        "source_sha256": digest, "file": filename, "name": name, "family": family,
        "source": src.hex(),
        "legacy": [legacy[0].hex(), vp._pin_stream(legacy[1]).hex(), legacy[2]],
        "vm": [vm[0].hex(), vp._pin_stream(vm[1]).hex(), vm[2]],
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--output", default=os.path.join(HERE, "approved.json"))
    args = ap.parse_args()
    nift = os.path.abspath(args.nift)
    pins = {}
    counts = collections.Counter()
    saved = vp.R3_PINS
    vp.R3_PINS = {}  # collect raw differences, never trust existing pins
    work = tempfile.mkdtemp(prefix="r3-pins-")
    try:
        for seed, count, per_family, label in (
                (1, 600, None, "certification"),
                (2, 60, 250, "seed2"),
                (3, 40, 120, "mutation")):
            for item in items(seed, count, per_family):
                family, name, key, verdict, source, legacy, vm, retry = va.check(
                    nift, item, work, 20)
                if family == "names" or verdict not in ("diff", "fail") or legacy is None:
                    continue
                key2, data = row(name, family, "p.f", source.encode(), legacy, vm)
                pins[key2] = data
                counts[label] += 1
        for filename in CP11_FILES:
            with open(os.path.join(CP11, filename), "rb") as handle:
                src = handle.read()
            legacy = run_file(nift, src, filename, "0")
            vm = run_file(nift, src, filename, "1")
            if legacy != vm:
                key, data = row("cp11/" + filename, "cp11", filename, src, legacy, vm)
                pins[key] = data
                counts["cp11"] += 1
        extras = [(name, source.encode()) for name, source, kind, *_ in r3.CASES
                  if kind == "forward" and source]
        extras.append(("review-parameter-forward",
                       b"fn(f(x, c)) {\n  x = 2.0\n  c = x\n  print(c)\n}\n"
                       b"i := 0\nwhile (i < 1) { f(1, 2); i += 1 }\n"))
        for name, src in extras:
            legacy = run_file(nift, src, "p.f", "0")
            vm = run_file(nift, src, "p.f", "1")
            if legacy != vm:
                key, data = row("r3/" + name, "r3", "p.f", src, legacy, vm)
                pins[key] = data
                counts["r3"] += 1
    finally:
        import shutil
        shutil.rmtree(work, ignore_errors=True)
        vp.R3_PINS = saved
    ordered = [pins[k] for k in sorted(pins)]
    with open(args.output, "w") as handle:
        json.dump(ordered, handle, indent=1, sort_keys=True)
        handle.write("\n")
    print("R3 pins: %d total %s" % (len(ordered), dict(sorted(counts.items()))))


if __name__ == "__main__":
    main()
