#!/usr/bin/env python3
"""Large-scale website generation performance campaign harness.

Builds deterministic synthetic projects with realistic dependency patterns and
measures clean/forced full builds, no-op/status, single/batch/shared updates,
dirty-proportion scaling, page tracking changes and worker-count scaling.
Peak RSS and CPU time are captured with GNU time (Linux); timed-out operations
are reported as timeouts, never estimated.

Usage:
  python3 benchmarks/website_scaling_campaign.py --nift ./nift --pages 100,1000,4000,10000
  python3 benchmarks/website_scaling_campaign.py --nift ./nift --pages 100000,500000 --out results.json
"""
from __future__ import annotations
import argparse, hashlib, json, math, os, pathlib, re, shutil, signal, statistics, subprocess, sys, tempfile, time

TIME_BIN = shutil.which("/usr/bin/time") or "/usr/bin/time"
def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

def run_measured(cmd, cwd, timeout=1800, env=None):
    tf = pathlib.Path(tempfile.mktemp(prefix="nift-time-", suffix=".txt"))
    start = time.perf_counter()
    p = subprocess.Popen([TIME_BIN, "-v", "-o", str(tf), *cmd], cwd=cwd,
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
                         env=env, start_new_session=True)
    timed_out = False
    try:
        _, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        try:
            os.killpg(os.getpgid(p.pid), signal.SIGKILL)
        except ProcessLookupError:
            pass
        _, err = p.communicate()
    wall = time.perf_counter() - start
    text = tf.read_text(errors="replace") if tf.exists() else ""
    try:
        tf.unlink()
    except OSError:
        pass
    def field(pattern, cast=float):
        m = re.search(pattern, text)
        return cast(m.group(1)) if m else None
    result = {
        "seconds": round(wall, 6),
        "user_seconds": field(r"User time \(seconds\):\s*([\d.]+)"),
        "system_seconds": field(r"System time \(seconds\):\s*([\d.]+)"),
        "peak_rss_kib": field(r"Maximum resident set size \(kbytes\):\s*(\d+)", int),
        "exit_code": None if timed_out else p.returncode,
        "timeout": timed_out,
        "timeout_s": timeout if timed_out else None,
        "stderr_tail": (err or "")[-1200:],
    }
    return result

def force_newer(path, stamp=None):
    # Make modified-mode detection deterministic without leaving a future mtime:
    # the subsequent build writes page-info after this timestamp.
    if stamp is None:
        time.sleep(0.01)
        stamp = time.time()
    os.utime(path, ns=(int(stamp * 1e9), int(stamp * 1e9)))

class Fixture:
    def __init__(self, root: pathlib.Path, n: int, pattern="realistic", with_hook=False):
        self.root = root
        self.n = n
        self.pattern = pattern
        self.with_hook = with_hook
        self.pages = []
        self._build_fixture()

    def _build_fixture(self):
        r = self.root
        for d in (r/".nift", r/"content", r/"templates", r/"templates/partials", r/"data", r/"public/assets"):
            d.mkdir(parents=True, exist_ok=True)
        (r/".nift/config.json").write_text(json.dumps({"config":{
            "content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html",
            "default-template":"templates/family-0.html","build-threads":-1,"incremental-mode":"modified","minify-exts":[]}},
            separators=(",",":")))
        if self.pattern == "simple":
            (r/"templates/family-0.html").write_text("<!doctype html><html><head><title>$[title]</title></head><body>@content</body></html>")
        else:
            (r/"data/shared.json").write_text('{"v":"shared-v1"}')
            (r/"public/assets/shared.css").write_text("body{color:#111}\n")
            (r/"templates/partials/nested.html").write_text("<span>nested</span>")
            (r/"templates/partials/meta.html").write_text('<meta name="generator" content="nift">@input("templates/partials/nested.html")')
            (r/"templates/partials/head.html").write_text('<link rel="stylesheet" href="@path(\'public/assets/shared.css\')">@input("templates/partials/meta.html")')
            for fam in range(4):
                (r/f"templates/family-{fam}.html").write_text(
                    '@json(shared, "data/shared.json")<!doctype html><html><head>@input("templates/partials/head.html")</head>'
                    f'<body><p class="fam">{fam}</p><p>$[page.name] $[shared.v]</p>@content</body></html>')
        tracked = []
        for i in range(self.n):
            if i == 0:
                name = "/"; content_rel = "content/index.html"; out_rel = "public/index.html"
            elif self.pattern == "simple":
                name = f"page-{i}"; content_rel = f"content/page-{i}.html"; out_rel = f"public/page-{i}.html"
            else:
                name = f"s{i % 32}/g{i % 16}/p{i}"
                content_rel = f"content/{name}.html"; out_rel = f"public/{name}.html"
            template = f"templates/family-{i % 4}.html" if self.pattern == "realistic" else "templates/family-0.html"
            entry = {"name": name, "title": f"Page {i}", "template": template}
            tracked.append(entry)
            self.pages.append({"index": i, "name": name, "template": template, "content": content_rel, "output": out_rel})
            cp = r / content_rel; cp.parent.mkdir(parents=True, exist_ok=True)
            cp.write_text(f"<h1>Page {i}</h1><p>content {i}</p>\n")
        if self.pattern == "realistic" and self.with_hook:
            hook = self.root / "content/s0/g0/p1.pre-build.f"
            hook.parent.mkdir(parents=True, exist_ok=True)
            hook.write_text('f := file("generated/hook.txt")\nf.open("w")\nf.write("hook")\nf.save()\nf.close()\n')
        (r/".nift/tracked.json").write_text(json.dumps({"tracked": tracked}, separators=(",", ":")))

    def write_tracking(self):
        tracked = []
        for p in self.pages:
            e = {"name": p["name"], "title": f"Page {p['index']}", "template": p["template"]}
            tracked.append(e)
        (self.root/".nift/tracked.json").write_text(json.dumps({"tracked": tracked}, separators=(",", ":")))

    def cleanup_derived(self, include_metadata=True):
        public = self.root / "public"
        public.mkdir(exist_ok=True)
        for child in list(public.iterdir()):
            if child.name == "assets":
                continue
            if child.is_dir():
                shutil.rmtree(child, ignore_errors=True)
            else:
                child.unlink(missing_ok=True)
        if include_metadata:
            shutil.rmtree(self.root/".nift/public", ignore_errors=True)
            for name in ("hierarchy.fingerprint", "project.fingerprint", "failed.json", ".unfinished"):
                try: (self.root/".nift"/name).unlink()
                except OSError: pass
            shutil.rmtree(self.root/".nift/.watch", ignore_errors=True)

    def output_manifest(self):
        h = hashlib.sha256(); count = 0; total = 0
        for p in sorted((self.root/"public").rglob("*")):
            if p.is_file():
                count += 1; total += p.stat().st_size
                h.update(str(p.relative_to(self.root)).encode()); h.update(b"\0")
                h.update(p.read_bytes()); h.update(b"\0")
        return {"files": count, "bytes": total, "sha256": h.hexdigest()}

    def metadata_manifest(self):
        h = hashlib.sha256(); count = 0; total = 0
        base = self.root / ".nift/public"
        if base.exists():
            for p in sorted(base.rglob("*")):
                if p.is_file():
                    count += 1; total += p.stat().st_size
                    h.update(str(p.relative_to(self.root)).encode()); h.update(b"\0")
                    h.update(p.read_bytes()); h.update(b"\0")
        return {"files": count, "bytes": total, "sha256": h.hexdigest()}

    def page(self, i):
        return self.pages[i % len(self.pages)]

    def mutate_content(self, indices, tag):
        time.sleep(0.01); stamp = time.time()
        for idx in indices:
            p = self.root / self.pages[idx]["content"]
            p.write_text(p.read_text() + f"<!-- {tag}-{idx} -->\n")
            force_newer(p, stamp)

    def restore_content(self, indices):
        old = time.time() - 10.0
        for idx in indices:
            p = self.root / self.pages[idx]["content"]
            text = p.read_text()
            marker = text.find("<!-- ")
            if marker != -1:
                p.write_text(text[:marker])
                os.utime(p, ns=(int(old * 1e9), int(old * 1e9)))

def run_op(name, cmd, cwd, timeout, sample=1, equivalence=False, fixture=None, out_dir=None, before=None):
    samples = []
    for i in range(sample):
        if before is not None:
            before(i)
        r = run_measured(cmd, cwd, timeout=timeout)
        r["sample"] = i + 1
        samples.append(r)
    ok = [s for s in samples if not s["timeout"] and s["exit_code"] == 0]
    summary = {
        "operation": name, "command": cmd, "samples": samples,
        "median_seconds": statistics.median([s["seconds"] for s in ok]) if ok else None,
        "min_seconds": min([s["seconds"] for s in ok]) if ok else None,
        "max_seconds": max([s["seconds"] for s in ok]) if ok else None,
        "median_peak_rss_kib": statistics.median([s["peak_rss_kib"] for s in ok if s["peak_rss_kib"] is not None]) if ok and any(s["peak_rss_kib"] is not None for s in ok) else None,
        "timeout": any(s["timeout"] for s in samples),
        "timeout_count": sum(1 for s in samples if s["timeout"]),
        "success": bool(ok),
    }
    if equivalence and fixture is not None:
        inc_manifest = fixture.output_manifest()
        inc_metadata = fixture.metadata_manifest()
        # Compare against a forced full rebuild (same tracked/config state).
        full = run_measured([args.nift, "build", "--all"], fixture.root, timeout=timeout)
        full_manifest = fixture.output_manifest()
        full_metadata = fixture.metadata_manifest()
        full_ok = not full["timeout"] and full["exit_code"] == 0
        summary["equivalence"] = {
            "incremental": inc_manifest, "forced_full": full_manifest,
            "incremental_metadata": inc_metadata, "forced_full_metadata": full_metadata,
            "equal": bool(full_ok and inc_manifest == full_manifest and inc_metadata == full_metadata),
            "full_success": full_ok, "full_seconds": full["seconds"],
            "full_timeout": full["timeout"], "full_exit_code": full["exit_code"],
        }
    return summary

def main():
    global args
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--pages", default="100,1000,4000,10000")
    ap.add_argument("--pattern", choices=["simple", "realistic"], default="realistic")
    ap.add_argument("--samples", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=1800.0)
    ap.add_argument("--dirty-proportions", default="0,1,10,100")
    ap.add_argument("--threads", default="")
    ap.add_argument("--with-hook", action="store_true")
    ap.add_argument("--equivalence", action="store_true")
    ap.add_argument("--equivalence-max-pages", type=int, default=100000)
    ap.add_argument("--out", default=None)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--work-dir", default=None)
    ap.add_argument("--operations", default="clean_full,forced_full,noop,status,single_update,ten_update,hundred_update,shared_template,shared_nested,asset_update,add_page,remove_page,track_batch,dirty_proportions,worker_scaling")
    args = ap.parse_args()
    nift = str(pathlib.Path(args.nift).resolve())
    sizes = [int(x) for x in args.pages.split(",") if x.strip()]
    ops = [x.strip() for x in args.operations.split(",") if x.strip()]
    proportions = [float(x) for x in args.dirty_proportions.split(",") if x.strip()]
    threads = [int(x) for x in args.threads.split(",") if x.strip()]
    work_root = pathlib.Path(args.work_dir) if args.work_dir else pathlib.Path(tempfile.mkdtemp(prefix="nift-large-"))
    work_root.mkdir(parents=True, exist_ok=True)
    version = subprocess.run([nift, "version"], capture_output=True, text=True).stdout.splitlines()[0] if True else ""
    results = {"nift": nift, "nift_sha256": sha256(nift), "version": version,
               "host": {"platform": os.uname().sysname, "kernel": os.uname().release, "cpu": os.uname().machine,
                        "logical_cpus": os.cpu_count(), "loadavg": os.getloadavg()},
               "pattern": args.pattern, "samples": args.samples, "results": {}}
    try:
        for n in sizes:
            print(f"=== fixture {n} pages ({args.pattern}) ===", flush=True)
            root = work_root / f"site-{n}"
            if root.exists(): shutil.rmtree(root)
            fx = Fixture(root, n, args.pattern, args.with_hook)
            site = {}
            timeout = args.timeout
            eq = args.equivalence and n <= args.equivalence_max_pages
            if "clean_full" in ops:
                fx.cleanup_derived(include_metadata=True)
                site["clean_full"] = run_op("clean_full", [nift, "build", "--all"], root, timeout, sample=args.samples)
            # Ensure a built baseline for subsequent operations.
            run_measured([nift, "build", "--all"], root, timeout=timeout)
            if "forced_full" in ops:
                site["forced_full"] = run_op("forced_full", [nift, "build", "--all"], root, timeout, sample=args.samples)
            if "noop" in ops:
                site["noop"] = run_op("noop", [nift, "build"], root, timeout, sample=args.samples)
            if "status" in ops:
                site["status"] = run_op("status", [nift, "status"], root, timeout, sample=args.samples)
            for label, count in (("single_update", 1), ("ten_update", min(10, n)), ("hundred_update", min(100, n))):
                if label not in ops: continue
                idxs = [((i + 1) * n // (count + 2)) % n for i in range(count)]
                idxs = sorted(set(idxs))
                def prepare_content(sample_index, label=label, idxs=idxs):
                    fx.restore_content(idxs)
                    fx.mutate_content(idxs, f"{label}-{sample_index}")
                site[label] = run_op(label, [nift, "build"], root, timeout, sample=args.samples,
                                     equivalence=eq, fixture=fx, before=prepare_content)
                if eq and not site[label]["equivalence"]["equal"]:
                    site[label]["equivalence"]["failure"] = "incremental output differs from forced full"
                fx.restore_content(idxs)
                run_measured([nift, "build", "--all"], root, timeout=timeout)
            if "shared_template" in ops:
                tpl = root / "templates/family-0.html"
                orig = tpl.read_text()
                def prepare_template(sample_index, tpl=tpl, orig=orig):
                    tpl.write_text(orig + f"<!-- shared-template-update-{sample_index} -->\n")
                    force_newer(tpl)
                site["shared_template"] = run_op("shared_template", [nift, "build"], root, timeout,
                                                 sample=args.samples, equivalence=eq, fixture=fx, before=prepare_template)
                tpl.write_text(orig); force_newer(tpl)
                run_measured([nift, "build", "--all"], root, timeout=timeout)
            if "shared_nested" in ops and args.pattern == "realistic":
                tpl = root / "templates/partials/nested.html"
                orig = tpl.read_text()
                def prepare_nested(sample_index, tpl=tpl, orig=orig):
                    tpl.write_text(orig + f"<!-- nested-update-{sample_index} -->\n"); force_newer(tpl)
                site["shared_nested"] = run_op("shared_nested", [nift, "build"], root, timeout,
                                               sample=args.samples, equivalence=eq, fixture=fx, before=prepare_nested)
                tpl.write_text(orig); force_newer(tpl)
                run_measured([nift, "build", "--all"], root, timeout=timeout)
            if "asset_update" in ops and args.pattern == "realistic":
                asset = root / "public/assets/shared.css"
                orig = asset.read_text()
                def prepare_asset(sample_index, asset=asset, orig=orig):
                    asset.write_text(orig + f"/* asset update {sample_index} */\n"); force_newer(asset)
                site["asset_update"] = run_op("asset_update", [nift, "build"], root, timeout, sample=args.samples,
                                               equivalence=eq, fixture=fx, before=prepare_asset)
                asset.write_text(orig); force_newer(asset)
                run_measured([nift, "build", "--all"], root, timeout=timeout)
            if "add_page" in ops:
                idx = n + 1
                name = f"s{idx % 32}/g{idx % 16}/added-{idx}" if args.pattern == "realistic" else f"added-{idx}"
                content_rel = f"content/{name}.html"; out_rel = f"public/{name}.html"
                cp = root/content_rel; cp.parent.mkdir(parents=True, exist_ok=True)
                cp.write_text(f"<h1>Added {idx}</h1>\n"); force_newer(cp)
                fx.pages.append({"index": idx, "name": name, "template": "templates/family-0.html" if args.pattern=="realistic" else "templates/family-0.html",
                                 "content": content_rel, "output": out_rel})
                fx.write_tracking()
                site["add_page"] = run_op("add_page", [nift, "build"], root, timeout, sample=1,
                                          equivalence=eq, fixture=fx)
                if not (root/out_rel).is_file():
                    site["add_page"]["failure"] = "added page output missing"
                # cleanup added page
                fx.pages.pop(); fx.write_tracking(); cp.unlink(missing_ok=True)
                for p in (root/".nift/public").rglob("added-*"):
                    try: p.unlink()
                    except OSError: pass
                (root/out_rel).unlink(missing_ok=True)
                run_measured([nift, "build", "--all"], root, timeout=timeout)
            if "remove_page" in ops and n > 1:
                victim = fx.pages[-1]
                r = run_measured([nift, "rm", victim["name"]], root, timeout=timeout)
                site["remove_page"] = {"operation": "remove_page", "rm": r,
                    "post_build": run_op("remove_page_build", [nift, "build"], root, timeout, sample=1,
                                         equivalence=eq, fixture=fx),
                    "output_removed": not (root/victim["output"]).exists()}
                # restore page for later operations
                fx.write_tracking()
                cp = root/victim["content"]; cp.parent.mkdir(parents=True, exist_ok=True); cp.write_text(f"<h1>Page {victim['index']}</h1><p>content {victim['index']}</p>\n")
                run_measured([nift, "build", "--all"], root, timeout=timeout)
            if "track_batch" in ops and n >= 100:
                batch = 1000 if n >= 10000 else 100
                base = len(fx.pages); added = []
                for j in range(batch):
                    idx = base + j
                    name = f"s{idx % 32}/g{idx % 16}/batch-{idx}" if args.pattern == "realistic" else f"batch-{idx}"
                    content_rel = f"content/{name}.html"
                    cp = root/content_rel; cp.parent.mkdir(parents=True, exist_ok=True); cp.write_text(f"<h1>Batch {idx}</h1>\n")
                    added.append({"index": idx, "name": name, "template": "templates/family-0.html", "content": content_rel,
                                  "output": f"public/{name}.html"})
                fx.pages.extend(added); fx.write_tracking()
                site["track_batch"] = run_op("track_batch", [nift, "build"], root, timeout, sample=1)
                site["track_batch"]["added_pages"] = batch
                # cleanup
                for p in added: (root/p["content"]).unlink(missing_ok=True)
                for p in (root/".nift/public").rglob("batch-*"):
                    try: p.unlink()
                    except OSError: pass
                for p in (root/"public").rglob("batch-*"):
                    try: p.unlink()
                    except OSError: pass
                fx.pages = fx.pages[:base]; fx.write_tracking()
                run_measured([nift, "build", "--all"], root, timeout=timeout)
            if proportions and "dirty_proportions" in ops:
                dirty = []
                for pct in proportions:
                    fx.cleanup_derived(include_metadata=True)
                    run_measured([nift, "build", "--all"], root, timeout=timeout)
                    k = int(math.ceil(n * pct / 100.0))
                    idxs = list(range(0, n, max(1, n // max(1, k))))[:k] if k else []
                    if k and len(idxs) < k:
                        idxs = list(range(k))
                    fx.mutate_content(idxs, f"dirty-{pct}")
                    res = run_op(f"dirty_{pct}pct", [nift, "build"], root, timeout, sample=1,
                                 equivalence=(eq and pct in (0, 1, 100)), fixture=fx)
                    res["dirty_pages"] = len(idxs)
                    dirty.append(res)
                    # Reset to a clean full build before the next proportion.
                    run_measured([nift, "build", "--all"], root, timeout=timeout)
                site["dirty_proportions"] = dirty
            if threads and "worker_scaling" in ops:
                cfg_path = root/".nift/config.json"
                base_cfg = json.loads(cfg_path.read_text())
                scales = []
                for t in threads:
                    cfg = json.loads(json.dumps(base_cfg)); cfg["config"]["build-threads"] = t
                    cfg_path.write_text(json.dumps(cfg, separators=(",", ":")))
                    r = {"threads": t,
                         "noop": run_op(f"threads_{t}_noop", [nift, "build"], root, timeout, sample=args.samples),
                         "full": run_op(f"threads_{t}_full", [nift, "build", "--all"], root, timeout, sample=args.samples)}
                    scales.append(r)
                cfg_path.write_text(json.dumps(base_cfg, separators=(",", ":")))
                site["worker_scaling"] = scales
            results["results"][str(n)] = site
            print(json.dumps({k: (v.get("median_seconds") if isinstance(v, dict) else None) for k, v in site.items() if isinstance(v, dict)}, indent=1), flush=True)
            if not args.keep:
                shutil.rmtree(root, ignore_errors=True)
        if args.out:
            pathlib.Path(args.out).write_text(json.dumps(results, indent=2) + "\n")
        print(json.dumps({"out": args.out, "sizes": sizes, "nift": nift, "version": version}))
    finally:
        if not args.keep and not args.work_dir:
            shutil.rmtree(work_root, ignore_errors=True)

if __name__ == "__main__":
    main()
