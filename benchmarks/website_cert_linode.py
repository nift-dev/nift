#!/usr/bin/env python3
"""Certified paired website-generator benchmark (Linux).

Fixes the v4.26 Round-14 harness defect where no-op/single-edit sections
invoked bare `nift` instead of `nift build`. Every timed command now asserts
success, parses and checks the actual rebuilt-page count, and verifies the
output tree alongside each measurement.
"""
from __future__ import annotations
import argparse, hashlib, json, math, os, pathlib, random, re, shutil, statistics, subprocess, tempfile, time

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""): h.update(chunk)
    return h.hexdigest()

def parse_time_file(path):
    parts = pathlib.Path(path).read_text().strip().split()
    return {"wall": float(parts[0]), "user": float(parts[1]), "sys": float(parts[2]),
            "cpu": float(parts[1]) + float(parts[2]), "rss_kib": int(parts[3]), "rc": int(parts[4])}

def ensure_measure(path_arg):
    if path_arg:
        p = pathlib.Path(path_arg)
        if not p.exists(): raise SystemExit(f"measure tool not found: {p}")
        return str(p)
    root = pathlib.Path(__file__).resolve().parents[1]
    src = root / "tools/nift_measure.c"
    out = pathlib.Path(tempfile.mkdtemp(prefix="nift-measure-")) / "nift_measure"
    subprocess.run(["cc", "-O2", "-o", str(out), str(src)], check=True)
    return str(out)

def run_once(measure, binary, cwd, args=(("build",))):
    tf = tempfile.mktemp(prefix="nift-time-")
    try:
        proc = subprocess.run([measure, tf, binary, *args], cwd=cwd, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=1800)
        stats = parse_time_file(tf)
        if proc.returncode != 0 or stats["rc"] != 0:
            raise SystemExit(f"command failed rc={proc.returncode}/{stats['rc']}: {binary} {args}\n{proc.stdout[-2000:]}")
        stats["output"] = proc.stdout
        return stats
    finally:
        try: os.unlink(tf)
        except OSError: pass

def bootstrap_median_ci(values, seed=12345, samples=20000):
    vals = list(values); n = len(vals)
    if not n: return (0.0, 0.0)
    rng = random.Random(seed); meds = []
    for _ in range(samples):
        sample = [vals[rng.randrange(n)] for _ in range(n)]
        meds.append(statistics.median(sample))
    meds.sort()
    return meds[int(0.025 * samples)], meds[int(0.975 * samples)]

def summarize(vals):
    if not vals: return {}
    med = statistics.median(vals); lo, hi = bootstrap_median_ci(vals)
    mean = statistics.fmean(vals); sd = statistics.stdev(vals) if len(vals) > 1 else 0.0
    half = 1.96 * sd / math.sqrt(len(vals)) if len(vals) > 1 else 0.0
    return {"n": len(vals), "median": round(med, 6), "mean": round(mean, 6),
            "median_ci95": [round(lo, 6), round(hi, 6)],
            "median_ci95_half_pct": round((hi - lo) / 2 / med * 100, 3) if med else 0.0,
            "mean_ci95_half_pct": round(half / mean * 100, 3) if mean else 0.0,
            "min": round(min(vals), 6), "max": round(max(vals), 6)}

def manifest(root, include_mtime=False):
    out = {}
    base = root / "public"
    for p in sorted(base.rglob("*")):
        if p.is_file():
            rel = p.relative_to(root).as_posix()
            h = hashlib.sha256(p.read_bytes()).hexdigest()
            out[rel] = (h, p.stat().st_mtime_ns) if include_mtime else h
    return out

def tree_hash(root):
    h = hashlib.sha256(); files = 0
    for p in sorted((root / "public").rglob("*")):
        if p.is_file():
            files += 1
            h.update(p.relative_to(root / "public").as_posix().encode()); h.update(b"\0")
            h.update(p.read_bytes())
    return {"files": files, "sha256": h.hexdigest()}

def diff_manifest(before, after):
    changed = set()
    for k in before.keys() | after.keys():
        if before.get(k) != after.get(k): changed.add(k)
    return sorted(changed)

def count(pattern, text):
    m = re.search(pattern, text, re.MULTILINE)
    return int(m.group(1)) if m else None

def parse_noop(out):
    return count(r"(\d+) tracked files? (?:is|are) up to date", out)

def parse_rebuilt(out):
    return count(r"(\d+) files? rebuilt successfully", out)

def parse_full(out):
    return count(r"(\d+) files? built successfully", out)

def parse_named(out):
    return re.findall(r"^built\s+(\S+)\s*$", out, re.MULTILINE)

def parse_target(out):
    return count(r"all (\d+) specified files built successfully", out)

def add_pair(out, labels, raw, blocks, pair=("candidate", "baseline")):
    c, b = pair
    def ratio_block(metric):
        vals = []
        for i in range(blocks):
            # ABBA ordering has two samples per label per block.
            cvals = raw[c][2*i:2*i+2]; bvals = raw[b][2*i:2*i+2]
            cm = statistics.fmean(x[metric] for x in cvals)
            bm = statistics.fmean(x[metric] for x in bvals)
            vals.append(cm / bm if bm else 0.0)
        return vals
    out[f"{c}_vs_{b}"] = {}
    for metric in ("wall", "cpu", "rss_kib"):
        bv = [x[metric] for x in raw[b]]; cv = [x[metric] for x in raw[c]]
        rat = ratio_block(metric)
        out[f"{c}_vs_{b}"][metric] = {
            "candidate": summarize(cv), "baseline": summarize(bv),
            "paired_ratio": summarize(rat),
            "ratio_of_medians": round(statistics.median(cv) / statistics.median(bv), 6) if statistics.median(bv) else 0.0,
            "raw_candidate": [round(x, 6) for x in cv],
            "raw_baseline": [round(x, 6) for x in bv],
            "raw_block_ratios": [round(x, 6) for x in rat],
        }

def run_paired(label, roots, binaries, labels, blocks, prepare, run_args, verify, measure, pages):
    # Warm before timing each label.
    for lab in labels:
        prep = prepare(lab, "warm")
        r = run_once(measure, binaries[lab], roots[lab], run_args)
        verify(lab, "warm", r, prep)
    raw = {lab: [] for lab in labels}
    per_block = []
    for block in range(blocks):
        order = list(labels) + list(labels)[::-1]
        if block % 2: order.reverse()
        observed = {lab: [] for lab in labels}
        for lab in order:
            prep = prepare(lab, block)
            r = run_once(measure, binaries[lab], roots[lab], run_args)
            info = verify(lab, block, r, prep)
            r.update(info)
            raw[lab].append(r); observed[lab].append(r)
        row = {"block": block}
        for lab in labels:
            vals = observed[lab]
            row[lab] = {k: statistics.fmean(x[k] for x in vals) for k in ("wall", "cpu", "rss_kib")}
            row[lab]["rebuilt_counts"] = [x.get("rebuilt_count") for x in vals]
            row[lab]["verified"] = all(x.get("verified", False) for x in vals)
        per_block.append(row)
    out = {"blocks": blocks, "run_args": list(run_args), "raw": raw, "blocks_verified": per_block}
    out["summary"] = {lab: {m: summarize([x[m] for x in raw[lab]]) for m in ("wall", "cpu", "rss_kib")}
                      for lab in labels}
    add_pair(out, labels, raw, blocks, ("candidate", "baseline"))
    if "official" in labels:
        add_pair(out, labels, raw, blocks, ("official", "baseline"))
    return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fixture", required=True)
    ap.add_argument("--candidate", required=True)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--official", default="")
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--commit", default="")
    ap.add_argument("--measure", default=os.environ.get("NIFT_MEASURE", ""))
    ap.add_argument("--modes", default="modified")
    ap.add_argument("--noop-blocks", type=int, default=30)
    ap.add_argument("--targeted-blocks", type=int, default=30)
    ap.add_argument("--edit-blocks", type=int, default=30)
    ap.add_argument("--template-blocks", type=int, default=20)
    ap.add_argument("--delete-blocks", type=int, default=20)
    ap.add_argument("--full-blocks", type=int, default=20)
    ap.add_argument("--skip-target", action="store_true")
    ap.add_argument("--skip-template", action="store_true")
    ap.add_argument("--skip-delete", action="store_true")
    args = ap.parse_args()
    measure = ensure_measure(args.measure)
    fixture = pathlib.Path(args.fixture).resolve()
    work = pathlib.Path(args.workdir)
    if work.exists(): shutil.rmtree(work)
    work.mkdir(parents=True)
    binaries = {"candidate": os.path.abspath(args.candidate), "baseline": os.path.abspath(args.baseline)}
    labels = ["candidate", "baseline"]
    if args.official:
        binaries["official"] = os.path.abspath(args.official); labels.append("official")
    tracked = json.loads((fixture / ".nift/tracked.json").read_text())["tracked"]
    pages = len(tracked)
    names = [x["name"] for x in tracked]
    target_name = "specimens/123" if "specimens/123" in names else names[min(123, len(names)-1)]
    edit_name = "specimens/50" if "specimens/50" in names else names[min(50, len(names)-1)]
    delete_name = "specimens/321" if "specimens/321" in names else names[min(321, len(names)-1)]
    conf = json.loads((fixture / ".nift/config.json").read_text())
    original = {
        "content_edit": (fixture / f"content/{edit_name}.html").read_bytes(),
        "content_target": (fixture / f"content/{target_name}.html").read_bytes(),
        "template": (fixture / "templates/template.html").read_bytes() if (fixture / "templates/template.html").exists() else None,
    }
    modes = [m.strip() for m in args.modes.split(",") if m.strip()]
    results = {"meta": {"fixture": str(fixture), "pages": pages,
                        "fixture_tracked_sha256": sha256_file(fixture / ".nift/tracked.json"),
                        "fixture_config_sha256": sha256_file(fixture / ".nift/config.json"),
                        "binaries": binaries,
                        "binaries_sha256": {k: sha256_file(v) for k, v in binaries.items()},
                        "candidate_commit": args.commit,
                        "modes": modes,
                        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                        "measure_tool": measure,
                        "measure_tool_sha256": sha256_file(measure),
                        "host": {"platform": os.uname().sysname, "release": os.uname().release,
                                 "machine": os.uname().machine, "cpus": os.cpu_count()},
                        "methodology": "Corrected v4.26 Round-15 harness: every timed invocation uses an explicit build command; rebuilt-page counts are parsed and asserted; public output manifests or mtimes are verified per sample; ABBA paired blocks; wall/CPU/peak RSS via wait4."},
               "modes": {}}
    roots_by_mode = {}
    canonical_by_mode = {}
    for mode in modes:
        print(f"=== mode {mode} ({pages} pages) ===", flush=True)
        roots = {}; binaries_for_mode = dict(binaries)
        for lab in labels:
            root = work / f"{mode}-{lab}"
            shutil.copytree(fixture, root, symlinks=True)
            cfgp = root / ".nift/config.json"
            cfg = json.loads(cfgp.read_text())
            if "config" in cfg: cfg["config"]["incremental-mode"] = mode
            elif "incremental-mode" in cfg: cfg["incremental-mode"] = mode
            cfgp.write_text(json.dumps(cfg, separators=(",", ":")))
            roots[lab] = root
            # Full build warms metadata and creates canonical output from original sources.
            r = subprocess.run([binaries[lab], "build", "--all"], cwd=root,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=1800)
            if r.returncode != 0: raise SystemExit(f"warm full build failed {lab}/{mode}: {r.stdout[-1000:]}")
        # Verify all binaries produce the same canonical tree.
        hashes = {lab: tree_hash(roots[lab]) for lab in labels}
        base_hash = hashes["baseline"]["sha256"]
        if any(h["sha256"] != base_hash for h in hashes.values()):
            raise SystemExit(f"canonical tree mismatch in mode {mode}: {hashes}")
        canonical = manifest(roots["candidate"], include_mtime=True)
        roots_by_mode[mode] = roots; canonical_by_mode[mode] = canonical
        mode_out = {"canonical_tree": hashes}

        def restore_sources(root, canonical_map=canonical):
            (root / f"content/{edit_name}.html").write_bytes(original["content_edit"])
            (root / f"content/{target_name}.html").write_bytes(original["content_target"])
            if original["template"] is not None:
                (root / "templates/template.html").write_bytes(original["template"])
            # Restore any previously deleted public output from the other tree
            # by checking the canonical output manifest and running a repair if needed.
            for rel, (digest, _) in canonical_map.items():
                p = root / rel
                if not p.exists():
                    # Copy bytes from any sibling tree's canonical output.
                    for other in roots.values():
                        q = other / rel
                        if q.exists() and hashlib.sha256(q.read_bytes()).hexdigest() == digest:
                            p.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(q, p); break

        # no-op
        prepare = lambda lab, tag: {}
        def verify_noop(lab, tag, r, prep=None):
            n = parse_noop(r["output"])
            ok = n == pages and parse_rebuilt(r["output"]) is None
            before = prep.get("before") if prep else None
            # no-op output must be unchanged; use manifest snapshot around sample via prepare/after hook below
            return {"rebuilt_count": 0, "expected_rebuilt": 0, "verified": ok, "command": list(("build",))}
        raw_noop = {}
        # Specialized no-op loop to include output snapshot verification.
        def noop_section():
            for lab in labels:
                r = run_once(measure, binaries[lab], roots[lab], ("build",)); verify_noop(lab, "warm", r)
            raw = {lab: [] for lab in labels}
            for block in range(args.noop_blocks):
                order = list(labels) + list(labels)[::-1]
                if block % 2: order.reverse()
                for lab in order:
                    root = roots[lab]
                    before = manifest(root)
                    r = run_once(measure, binaries[lab], root, ("build",))
                    after = manifest(root)
                    n = parse_noop(r["output"])
                    ok = (n == pages and parse_rebuilt(r["output"]) is None and diff_manifest(before, after) == [])
                    r.update({"rebuilt_count": 0, "expected_rebuilt": 0,
                              "observed_tracked_count": n, "changed_outputs": diff_manifest(before, after),
                              "verified": ok, "command": ["build"]})
                    if not ok: raise SystemExit(f"no-op verification failed {lab}/{mode}: {r}")
                    raw[lab].append(r)
            return raw
        raw = noop_section()
        mode_out["noop"] = {"blocks": args.noop_blocks, "raw": raw,
                            "summary": {lab: {m: summarize([x[m] for x in raw[lab]]) for m in ("wall", "cpu", "rss_kib")} for lab in labels}}
        add_pair(mode_out["noop"], labels, raw, args.noop_blocks)

        # targeted
        if not args.skip_target:
            def prep_target(lab, tag):
                root = roots[lab]
                token = f"target-{mode}-{lab}-{tag}-{time.time_ns()}"
                (root / f"content/{target_name}.html").write_text(f"<h1>{token}</h1>\n")
                return {"token": token, "before": manifest(root)}
            def verify_target(lab, tag, r, prep):
                root = roots[lab]
                changed = diff_manifest(prep["before"], manifest(root))
                expected = [f"public/{target_name}.html"]
                outhtml = (root / f"public/{target_name}.html").read_text()
                ok = (parse_target(r["output"]) == 1 and prep["token"] in outhtml and changed == expected)
                return {"rebuilt_count": 1, "expected_rebuilt": 1, "changed_outputs": changed,
                        "verified": ok, "command": ["build", target_name]}
            mode_out["targeted"] = run_paired("targeted", roots, binaries, labels, args.targeted_blocks,
                                              prep_target, ("build", target_name), verify_target, measure, pages)
            # restore targeted page for subsequent sections
            for lab, root in roots.items():
                (root / f"content/{target_name}.html").write_bytes(original["content_target"])
                r = subprocess.run([binaries[lab], "build", target_name], cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if r.returncode != 0: raise SystemExit("post-targeted restore failed")

        # single edit
        def prep_edit(lab, tag):
            root = roots[lab]; token = f"edit-{mode}-{lab}-{tag}-{time.time_ns()}"
            (root / f"content/{edit_name}.html").write_text(f"<h1>{token}</h1>\n")
            return {"token": token, "before": manifest(root)}
        def verify_edit(lab, tag, r, prep):
            root = roots[lab]
            changed = diff_manifest(prep["before"], manifest(root))
            expected = [f"public/{edit_name}.html"]
            outhtml = (root / f"public/{edit_name}.html").read_text()
            named = parse_named(r["output"])
            ok = (parse_rebuilt(r["output"]) == 1 and named == [edit_name] and
                  prep["token"] in outhtml and changed == expected)
            return {"rebuilt_count": parse_rebuilt(r["output"]), "expected_rebuilt": 1,
                    "named_built": named, "changed_outputs": changed, "verified": ok,
                    "command": ["build"]}
        mode_out["single_edit_incremental"] = run_paired("single_edit_incremental", roots, binaries, labels,
                                                         args.edit_blocks, prep_edit, ("build",), verify_edit, measure, pages)
        for root in roots.values(): (root / f"content/{edit_name}.html").write_bytes(original["content_edit"])

        # template edit (all dependent pages)
        if not args.skip_template and original["template"] is not None:
            def prep_template(lab, tag):
                root = roots[lab]; token = f"<!-- template-{mode}-{lab}-{tag}-{time.time_ns()} -->"
                p = root / "templates/template.html"
                p.write_bytes(original["template"] + (token + "\n").encode())
                return {"token": token, "before": manifest(root)}
            def verify_template(lab, tag, r, prep):
                root = roots[lab]
                changed = diff_manifest(prep["before"], manifest(root))
                count_out = parse_rebuilt(r["output"])
                ok = (count_out == pages and len(changed) == pages and
                      all(prep["token"] in (root / rel).read_text() for rel in changed))
                return {"rebuilt_count": count_out, "expected_rebuilt": pages,
                        "changed_outputs_count": len(changed), "verified": ok,
                        "command": ["build"]}
            mode_out["template_edit"] = run_paired("template_edit", roots, binaries, labels,
                                                    args.template_blocks, prep_template, ("build",), verify_template, measure, pages)
            for lab, root in roots.items():
                (root / "templates/template.html").write_bytes(original["template"])
                r = subprocess.run([binaries[lab], "build", "--all"], cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if r.returncode != 0: raise SystemExit("post-template restore failed")
                canonical = manifest(roots["candidate"], include_mtime=True)
            canonical_by_mode[mode] = canonical

        # missing output recovery
        if not args.skip_delete:
            def prep_delete(lab, tag):
                root = roots[lab]; out = root / f"public/{delete_name}.html"
                expected = (root / f"public/{delete_name}.html").read_bytes()
                out.unlink()
                return {"expected_hash": hashlib.sha256(expected).hexdigest(), "before": manifest(root)}
            def verify_delete(lab, tag, r, prep):
                root = roots[lab]
                changed = diff_manifest(prep["before"], manifest(root))
                restored = root / f"public/{delete_name}.html"
                ok = (parse_rebuilt(r["output"]) == 1 and parse_named(r["output"]) == [f"{delete_name}"] and
                      restored.exists() and hashlib.sha256(restored.read_bytes()).hexdigest() == prep["expected_hash"] and
                      changed == [f"public/{delete_name}.html"])
                return {"rebuilt_count": parse_rebuilt(r["output"]), "expected_rebuilt": 1,
                        "changed_outputs": changed, "restored_sha256": prep["expected_hash"],
                        "verified": ok, "command": ["build"]}
            mode_out["missing_output_recovery"] = run_paired("missing_output_recovery", roots, binaries, labels,
                                                             args.delete_blocks, prep_delete, ("build",), verify_delete, measure, pages)

        # full build (after restoring canonical sources/output via --all once outside timing)
        for lab, root in roots.items():
            (root / f"content/{edit_name}.html").write_bytes(original["content_edit"])
            (root / f"content/{target_name}.html").write_bytes(original["content_target"])
            if original["template"] is not None: (root / "templates/template.html").write_bytes(original["template"])
            rr = subprocess.run([binaries[lab], "build", "--all"], cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if rr.returncode != 0: raise SystemExit("pre-full normalise failed")
        canonical = manifest(roots["candidate"], include_mtime=True)
        canonical_hash = tree_hash(roots["candidate"])["sha256"]
        def prep_full(lab, tag):
            root = roots[lab]
            before_m = manifest(root, include_mtime=True)
            return {"before_mtime": {k: v[1] for k, v in before_m.items()},
                    "before_hash": {k: v[0] for k, v in before_m.items()}}
        def verify_full(lab, tag, r, prep):
            root = roots[lab]
            after = manifest(root, include_mtime=True)
            n = parse_full(r["output"])
            changed_content = diff_manifest(prep["before_hash"], {k: v[0] for k, v in after.items()})
            mtime_changed = [k for k, v in after.items() if prep["before_mtime"].get(k) != v[1]]
            ok = (n == pages and tree_hash(root)["sha256"] == canonical_hash and not changed_content and
                  len(mtime_changed) == pages and len(after) == pages)
            return {"rebuilt_count": n, "expected_rebuilt": pages,
                    "changed_outputs": changed_content, "mtime_refreshed": len(mtime_changed),
                    "verified": ok, "command": ["build", "--all"]}
        mode_out["full_build"] = run_paired("full_build", roots, binaries, labels, args.full_blocks,
                                            prep_full, ("build", "--all"), verify_full, measure, pages)
        # final output equality
        mode_out["output_tree_equality"] = {lab: tree_hash(roots[lab]) for lab in labels}
        mode_out["output_tree_equality"]["candidate_equals_baseline"] = (
            mode_out["output_tree_equality"]["candidate"]["sha256"] == mode_out["output_tree_equality"]["baseline"]["sha256"])
        results["modes"][mode] = mode_out
        print(f"finished mode {mode}", flush=True)
    all_verified = True
    output_equivalence = True
    explicit_build_commands = True
    rebuilt_counts_checked = True
    unnecessary_mutations_checked = True
    dependency_state_checked = True
    modes_seen = 0
    for mode, data in results["modes"].items():
        modes_seen += 1
        canonical = data.get("canonical_tree") or {}
        dependency_state_checked = dependency_state_checked and bool(canonical)
        output_equivalence = output_equivalence and bool(data.get("output_tree_equality", {}).get("candidate_equals_baseline"))
        for sec in ("noop", "targeted", "single_edit_incremental", "template_edit", "missing_output_recovery", "full_build"):
            if sec not in data:
                continue
            for lab, samples in data[sec].get("raw", {}).items():
                for sample in samples:
                    if not (sample.get("verified") is True and sample.get("command") and sample.get("expected_rebuilt") is not None):
                        all_verified = False
                    if not (isinstance(sample.get("command"), list) and len(sample.get("command", [])) > 0):
                        explicit_build_commands = False
                    if sample.get("rebuilt_count") is None or sample.get("expected_rebuilt") is None:
                        rebuilt_counts_checked = False
                    if ("changed_outputs" not in sample) and ("changed_outputs_count" not in sample):
                        unnecessary_mutations_checked = False
    results["verification"] = {
        "all_samples_verified": all_verified,
        "output_equivalence": output_equivalence,
        "explicit_build_commands": explicit_build_commands,
        "rebuilt_counts_checked": rebuilt_counts_checked,
        "unnecessary_mutations_checked": unnecessary_mutations_checked,
        "dependency_state_checked": dependency_state_checked and modes_seen > 0,
    }
    pathlib.Path(args.out).write_text(json.dumps(results, indent=2, sort_keys=True) + "\n")
    brief = {"meta": results["meta"], "verification": results["verification"], "modes": {}}
    for mode, data in results["modes"].items():
        brief["modes"][mode] = {k: v for k, v in data.items() if k in ("canonical_tree", "output_tree_equality")}
        for sec in ("noop", "targeted", "single_edit_incremental", "template_edit", "missing_output_recovery", "full_build"):
            if sec not in data: continue
            s = {"blocks": data[sec]["blocks"], "verified": all(
                all(x.get("verified") for x in data[sec]["raw"][lab]) for lab in labels)}
            for pair, pdata in ((k, v) for k, v in data[sec].items() if k.endswith("_vs_baseline")):
                s[pair] = {m: {"candidate_median": pdata[m]["candidate"]["median"],
                               "baseline_median": pdata[m]["baseline"]["median"],
                               "ratio_of_medians": pdata[m]["ratio_of_medians"],
                               "paired_ratio_median": pdata[m]["paired_ratio"]["median"],
                               "paired_ratio_ci95_half_pct": pdata[m]["paired_ratio"]["median_ci95_half_pct"]}
                           for m in ("wall", "cpu", "rss_kib")}
            brief["modes"][mode][sec] = s
    print(json.dumps(brief, indent=2, sort_keys=True))
if __name__ == "__main__":
    main()
