#!/usr/bin/env python3
"""Immutable release candidate manifest and fail-closed eligibility verification."""
from __future__ import annotations
import argparse, glob as globmod, hashlib, json, os, pathlib, sys, time
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import release_provenance as prov

SCHEMA = "nift-release-candidate-manifest-v1"
PASS_STATUSES = ("success", "passed", "ok")
REVIEW_ROLES = {
    "release_engineering": "release_engineering",
    "release-engineering": "release_engineering",
    "release engineering": "release_engineering",
    "correctness_performance": "correctness_performance",
    "correctness-and-performance": "correctness_performance",
    "correctness and performance": "correctness_performance",
}

def sha256_file(p):
    return prov.sha256_file(pathlib.Path(p))

def canonical_candidate_id(commit, artifacts):
    h = hashlib.sha256()
    h.update(commit.encode())
    for a in sorted(artifacts, key=lambda x: (x.get("platform", ""), x.get("archive", ""))):
        h.update(a.get("platform", "").encode()); h.update(b"\0")
        h.update(a.get("archive", "").encode()); h.update(b"\0")
        h.update(a.get("archive_sha256", "").encode()); h.update(b"\0")
        h.update(a.get("executable_sha256", "").encode()); h.update(b"\0")
    return f"rc-{commit[:12]}-{h.hexdigest()[:12]}"

def attach_evidence_files(ev, evidence_dir, label):
    if evidence_dir is None:
        return [], []
    files = ev.get("raw_evidence") or ev.get("evidence_files") or []
    if isinstance(files, str):
        files = [files]
    errors = []
    out = []
    base = pathlib.Path(evidence_dir).resolve()
    for item in files:
        name = item.get("path") if isinstance(item, dict) else item
        if not name or pathlib.PurePosixPath(str(name)).is_absolute() or ".." in pathlib.PurePosixPath(str(name)).parts:
            errors.append(f"{label}: invalid raw evidence path {name!r}")
            continue
        fp = (base / name).resolve()
        if base != fp and base not in fp.parents:
            errors.append(f"{label}: raw evidence path escapes evidence directory: {name}")
            continue
        if not fp.is_file():
            errors.append(f"{label}: raw evidence missing: {name}")
            continue
        digest = sha256_file(fp)
        if isinstance(item, dict) and item.get("sha256") and item["sha256"] != digest:
            errors.append(f"{label}: raw evidence hash mismatch: {name}")
            continue
        out.append({"path": str(name), "sha256": digest})
    return errors, out

def load_evidence_items(source, evidence_dir):
    if evidence_dir:
        index = pathlib.Path(evidence_dir) / "evidence.json"
        if index.is_file():
            source = str(index)
    val = json.loads(pathlib.Path(source).read_text())
    if isinstance(val, list):
        return val
    if isinstance(val, dict) and "certification_evidence" in val:
        return val["certification_evidence"]
    return [val]

def cmd_build(args):
    provenance_files = []
    for pattern in args.provenance:
        p = pathlib.Path(pattern)
        if p.is_file(): provenance_files.append(p)
        else: provenance_files.extend(pathlib.Path(x) for x in sorted(globmod.glob(pattern)))
    if not provenance_files:
        print("FAIL: no provenance manifests supplied", file=sys.stderr); return 1
    artifacts = []
    seen = set()
    common_commit = common_tree = None
    for pf in provenance_files:
        data = json.loads(pf.read_text())
        target = data.get("target")
        if not target:
            print(f"FAIL: provenance missing target: {pf}", file=sys.stderr); return 1
        commit = data.get("git", {}).get("commit", "")
        tree = data.get("git", {}).get("tree", "")
        if common_commit is None: common_commit, common_tree = commit, tree
        elif (commit, tree) != (common_commit, common_tree):
            print(f"FAIL: provenance source mismatch for {target}", file=sys.stderr); return 1
        binaries = data.get("binaries", [])
        if len(binaries) != 1:
            print(f"FAIL: {target} provenance must contain one executable", file=sys.stderr); return 1
        b = binaries[0]
        archives = data.get("archives", [])
        primary = None
        for a in archives:
            if "embed" in a.get("name", ""): continue
            primary = a; break
        if primary is None and target != "linux-x86_64":
            primary = next((a for a in archives if not a.get("name", "").startswith("nift-embed-")), None)
        if primary is None:
            print(f"FAIL: {target} provenance has no release archive; supply release provenance", file=sys.stderr); return 1
        archive_path = pathlib.Path(args.artifacts_dir) / primary["name"]
        if not archive_path.is_file():
            print(f"FAIL: artifact archive missing on disk: {archive_path}", file=sys.stderr); return 1
        artifacts.append({
            "platform": target,
            "archive": primary["name"],
            "archive_sha256": primary["sha256"],
            "archive_bytes": primary["bytes"],
            "executable": "nift.exe" if target.startswith("windows") else "nift",
            "executable_sha256": b.get("sha256"),
            "executable_bytes": b.get("bytes"),
            "x86_isa_needed": b.get("x86_isa_needed_list") or ([b["x86_isa_needed"]] if b.get("x86_isa_needed") else []),
            "minimum_os": b.get("minimum_os", ""),
            "candidate_id": "",
            "provenance_manifest": pf.name,
            "provenance_sha256": sha256_file(pf),
        })
        seen.add(target)
    if args.require_targets:
        missing = [t for t in args.require_targets.split(",") if t and t not in seen]
        if missing:
            print(f"FAIL: missing provenance for targets: {missing}", file=sys.stderr); return 1
    commit = common_commit or ""
    candidate_id = args.candidate_id or canonical_candidate_id(commit, artifacts)
    for a in artifacts:
        a["candidate_id"] = candidate_id
    evidence = []
    if args.evidence:
        for item in args.evidence:
            evidence.extend(load_evidence_items(item, None))
    elif args.evidence_dir or args.evidence_index:
        source = args.evidence_index or str(pathlib.Path(args.evidence_dir) / "evidence.json")
        if args.evidence_dir and not pathlib.Path(source).is_file():
            print(f"FAIL: evidence index missing: {source}", file=sys.stderr); return 1
        if pathlib.Path(source).is_file():
            evidence.extend(load_evidence_items(source, args.evidence_dir))
    fixed = []
    for ev in evidence:
        if not isinstance(ev, dict):
            print("FAIL: evidence record is not an object", file=sys.stderr); return 1
        ev = dict(ev)
        ev.setdefault("commit", commit)
        ev["candidate_id"] = candidate_id
        if args.evidence_dir:
            errs, files = attach_evidence_files(ev, args.evidence_dir, "evidence")
            if errs:
                for e in errs: print("FAIL:", e, file=sys.stderr)
                return 1
            if files: ev["evidence_files"] = files
        fixed.append(ev)
    evidence = fixed
    reviews = []
    reviews_source = args.reviews
    if not reviews_source and args.reviews_dir:
        reviews_source = str(pathlib.Path(args.reviews_dir) / "reviews.json")
        if not pathlib.Path(reviews_source).is_file():
            print(f"FAIL: reviews file missing: {reviews_source}", file=sys.stderr); return 1
    if reviews_source:
        reviews = json.loads(pathlib.Path(reviews_source).read_text())
    fixed_reviews = []
    for r in reviews:
        if not isinstance(r, dict):
            print("FAIL: review record is not an object", file=sys.stderr); return 1
        r = dict(r)
        r["candidate_id"] = candidate_id
        if args.reviews_dir:
            errs, files = attach_evidence_files(r, args.reviews_dir, "review")
            if errs:
                for e in errs: print("FAIL:", e, file=sys.stderr)
                return 1
            if files: r["evidence_files"] = files
        fixed_reviews.append(r)
    reviews = fixed_reviews
    version = args.version or "4.26.0"
    manifest = {
        "schema": SCHEMA,
        "version": version,
        "release_candidate": candidate_id,
        "testing_basis_revision": commit,
        "final_certified_source_revision": commit,
        "final_certified_source_tree": common_tree or "",
        "release_tag": args.tag or f"v{version}",
        "release_tag_target_revision": commit,
        "release_artifacts": artifacts,
        "certification_evidence": evidence,
        "independent_reviews": reviews,
        "release_workflow": {
            "run_id": args.run_id or "",
            "workflow": args.workflow or "",
            "event": args.event or "",
            "ref": args.ref or "",
            "generated_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        },
    }
    pathlib.Path(args.out).write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"ok": True, "out": args.out, "targets": sorted(seen), "artifacts": len(artifacts), "release_candidate": candidate_id}))
    return 0

def _artifact_by_platform(arts, platform):
    matches = [a for a in arts if a.get("platform") == platform]
    return matches[0] if len(matches) == 1 else None

def _bind_platform_artifact(ev, arts, platform, errors, label, require_archive=True, require_binary=True):
    art = _artifact_by_platform(arts, platform)
    if art is None:
        errors.append(f"{label}: platform {platform!r} is not a certified artifact")
        return None
    arch = ev.get("archive_sha256")
    exe = ev.get("executable_sha256") or ev.get("binary_sha256")
    if require_archive:
        if arch != art.get("archive_sha256"):
            errors.append(f"{label}: archive hash is not bound to the certified {platform} artifact")
    if require_binary:
        if exe != art.get("executable_sha256"):
            errors.append(f"{label}: executable hash is not bound to the certified {platform} artifact")
    return art

def _verify_raw_binding(ev, label, evidence_dir, require_files, errors):
    files = ev.get("evidence_files")
    if not files:
        if require_files:
            errors.append(f"{label}: missing verified raw evidence files")
        return
    if not evidence_dir:
        if require_files:
            errors.append(f"{label}: evidence directory not supplied for raw evidence verification")
        return
    base = pathlib.Path(evidence_dir).resolve()
    texts = []
    for item in files:
        name = item.get("path") if isinstance(item, dict) else None
        expected = item.get("sha256") if isinstance(item, dict) else None
        if not name:
            errors.append(f"{label}: malformed evidence_files entry"); continue
        if pathlib.PurePosixPath(name).is_absolute() or ".." in pathlib.PurePosixPath(name).parts:
            errors.append(f"{label}: invalid raw evidence path {name!r}"); continue
        fp = (base / name).resolve()
        if base != fp and base not in fp.parents:
            errors.append(f"{label}: raw evidence path escapes evidence directory: {name}"); continue
        if not fp.is_file():
            errors.append(f"{label}: raw evidence missing: {name}"); continue
        digest = sha256_file(fp)
        if not expected or digest != expected:
            errors.append(f"{label}: raw evidence hash mismatch: {name}"); continue
        try:
            texts.append(fp.read_text(errors="replace"))
        except Exception as exc:
            errors.append(f"{label}: cannot read raw evidence {name}: {exc}")
    if not texts:
        errors.append(f"{label}: no readable raw evidence files")
        return
    combined = "\n".join(texts)
    for field in ("commit", "archive_sha256", "executable_sha256", "binary_sha256"):
        value = ev.get(field)
        if value and value not in combined:
            errors.append(f"{label}: raw evidence does not contain {field}={value}")

def verify_manifest(manifest_path, artifacts_dir, expected_version, expected_commit, expected_tree,
                    expected_tag, required_targets, required_evidence, require_reviews=False,
                    require_git_tag=False, repo_dir=None, evidence_dir=None,
                    require_evidence_files=False):
    errors = []
    try:
        m = json.loads(pathlib.Path(manifest_path).read_text())
    except Exception as exc:
        return [f"cannot read candidate manifest: {exc}"], {}
    if m.get("schema") != SCHEMA: errors.append("unsupported candidate manifest schema")
    if m.get("version") != expected_version: errors.append(f"manifest version {m.get('version')} != {expected_version}")
    if m.get("release_tag") != expected_tag: errors.append(f"manifest release_tag {m.get('release_tag')} != {expected_tag}")
    commit = m.get("final_certified_source_revision")
    tree = m.get("final_certified_source_tree")
    if commit != expected_commit: errors.append(f"final certified source revision {commit} != expected {expected_commit}")
    if tree != expected_tree: errors.append(f"final certified source tree {tree} != expected {expected_tree}")
    if m.get("testing_basis_revision") != commit: errors.append("testing basis revision differs from final certified revision")
    if m.get("release_tag_target_revision") != commit: errors.append("release tag target revision differs from certified revision")
    if require_git_tag:
        import subprocess
        try:
            out = subprocess.check_output(["git", "-C", repo_dir or ".", "rev-list", "-n", "1", expected_tag], text=True, stderr=subprocess.DEVNULL).strip()
            if out != commit: errors.append(f"Git tag {expected_tag} resolves to {out}, not certified revision {commit}")
        except Exception as exc:
            errors.append(f"cannot resolve expected release tag {expected_tag}: {exc}")
    candidate_id = m.get("release_candidate")
    if not candidate_id: errors.append("release_candidate identifier missing")
    arts = m.get("release_artifacts")
    if not isinstance(arts, list) or not arts:
        errors.append("release_artifacts missing"); arts = []
    seen = set()
    for a in arts:
        target = a.get("platform", "")
        if not target: errors.append("artifact missing platform"); continue
        if target in seen: errors.append(f"duplicate platform artifact: {target}")
        seen.add(target)
        if a.get("candidate_id") != candidate_id:
            errors.append(f"{target}: artifact candidate id mismatch (substitution)")
        if a.get("expired") is True:
            errors.append(f"{target}: artifact is expired")
        ap = pathlib.Path(artifacts_dir) / a.get("archive", "")
        if not a.get("archive") or not ap.is_file():
            errors.append(f"{target}: archive missing: {a.get('archive')}"); continue
        if sha256_file(ap) != a.get("archive_sha256"):
            errors.append(f"{target}: archive SHA-256 mismatch")
        if ap.stat().st_size != a.get("archive_bytes"):
            errors.append(f"{target}: archive size mismatch")
        try:
            members = prov.extract_archive_members(ap)
        except Exception as exc:
            errors.append(f"{target}: cannot inspect archive: {exc}"); continue
        exe_name = a.get("executable", "nift")
        matches = [x for x in members if pathlib.PurePosixPath(x["path"]).name == exe_name]
        if len(matches) != 1:
            errors.append(f"{target}: archive must contain exactly one {exe_name}")
        elif matches[0]["sha256"] != a.get("executable_sha256"):
            errors.append(f"{target}: executable inside archive differs from certified executable SHA-256")
        isa = a.get("x86_isa_needed") or []
        if target.endswith("x86_64") and target.startswith("linux"):
            if not isa or any(v not in ("x86-64-baseline", "x86-64") for v in isa):
                errors.append(f"{target}: incompatible or missing CPU ISA baseline: {isa}")
            if any(v in ("x86-64-v2", "x86-64-v3", "x86-64-v4") for v in isa):
                errors.append(f"{target}: forbidden newer x86 ISA in release artifact: {isa}")
    required = [x.strip() for x in (required_targets or "").split(",") if x.strip()]
    missing = sorted(set(required) - seen)
    if missing: errors.append(f"missing mandatory platform artifacts: {missing}")
    evidence = m.get("certification_evidence", [])
    if not isinstance(evidence, list): evidence = []
    evidence_names = {}
    by_archive = {a.get("archive_sha256"): a for a in arts}
    for ev in evidence:
        if not isinstance(ev, dict): continue
        gate = ev.get("gate") or ev.get("workflow") or ""
        label = f"certification evidence {gate or '<unnamed>'}"
        if ev.get("commit") != commit:
            errors.append(f"{label}: source revision mismatch commit={ev.get('commit')}")
            continue
        if ev.get("candidate_id") != candidate_id:
            errors.append(f"{label}: candidate id mismatch {ev.get('candidate_id')!r} != {candidate_id!r}")
            continue
        if ev.get("status") not in PASS_STATUSES:
            errors.append(f"{label}: not successful status={ev.get('status')}")
            continue
        if gate in evidence_names:
            errors.append(f"{label}: duplicate evidence gate")
            continue
        ok = True
        if gate.startswith("exact_artifact_certification"):
            suffix = gate[len("exact_artifact_certification_"):] if gate.startswith("exact_artifact_certification_") else ""
            platform = ev.get("platform") or ev.get("target") or suffix
            if not suffix or platform != suffix:
                errors.append(f"{label}: platform/gate mismatch"); ok = False
            else:
                _bind_platform_artifact(ev, arts, platform, errors, label)
                tests = ev.get("tests")
                if not isinstance(tests, dict) or not tests:
                    errors.append(f"{label}: missing exact-artifact test results"); ok = False
                elif not all(isinstance(v, dict) and v.get("ok") is True for v in tests.values()):
                    errors.append(f"{label}: exact-artifact test failure recorded"); ok = False
        elif gate == "cpu_compatibility":
            platform = ev.get("platform") or "linux-x86_64"
            if platform != "linux-x86_64":
                errors.append(f"{label}: CPU compatibility evidence platform must be linux-x86_64"); ok = False
            else:
                _bind_platform_artifact(ev, arts, platform, errors, label)
                cpus = ev.get("cpus")
                if not isinstance(cpus, dict) or not cpus or not all(v is True for v in cpus.values()):
                    errors.append(f"{label}: not all CPU profiles passed"); ok = False
                if ev.get("negative_controls_detected") is not True:
                    errors.append(f"{label}: CPU negative control not detected"); ok = False
        elif gate in ("website_generator_performance", "website_generator_memory", "task_runner_performance"):
            platform = ev.get("platform") or "linux-x86_64"
            if platform != "linux-x86_64":
                errors.append(f"{label}: platform must be linux-x86_64"); ok = False
            else:
                _bind_platform_artifact(ev, arts, platform, errors, label)
            verification = ev.get("verification")
            if not isinstance(verification, dict) or not verification:
                errors.append(f"{label}: missing verification details"); ok = False
            elif not all(v is True for v in verification.values()):
                errors.append(f"{label}: verification detail not all true: {verification}"); ok = False
        elif gate == "task_runner_correctness":
            platform = ev.get("platform") or "linux-x86_64"
            if platform != "linux-x86_64":
                errors.append(f"{label}: platform must be linux-x86_64"); ok = False
            else:
                _bind_platform_artifact(ev, arts, platform, errors, label)
            checks = ev.get("checks_passed")
            failures = ev.get("checks_failed")
            if not isinstance(checks, int) or checks <= 0:
                errors.append(f"{label}: checks_passed must be positive"); ok = False
            if failures != 0:
                errors.append(f"{label}: checks_failed must be 0"); ok = False
        elif gate == "source_level_certification":
            wfs = ev.get("workflows")
            if not isinstance(wfs, list) or not wfs:
                errors.append(f"{label}: missing mandatory workflow results"); ok = False
            else:
                for w in wfs:
                    if not isinstance(w, dict) or w.get("ok") is not True or w.get("tested_commit") != commit or not w.get("run_url"):
                        errors.append(f"{label}: workflow result incomplete or unsuccessful: {w}"); ok = False
        elif gate == "distribution_certification":
            platform = ev.get("platform") or "linux-x86_64"
            art = _bind_platform_artifact(ev, arts, platform, errors, label)
            if art is not None:
                exe = art.get("executable_sha256")
                for field in ("fresh_install_binary_sha256", "upgrade_to_binary_sha256", "installer_rehearsal_executable_sha256"):
                    if ev.get(field) != exe:
                        errors.append(f"{label}: {field} does not match certified executable {exe}"); ok = False
            for field in ("fresh_install_passed", "upgrade_passed", "installer_checksum_negative_control_passed"):
                if ev.get(field) is not True:
                    errors.append(f"{label}: {field} not true"); ok = False
        else:
            if ev.get("archive_sha256") and ev.get("archive_sha256") not in by_archive:
                errors.append(f"{label}: references another artifact")
                ok = False
            if ev.get("binary_sha256") and not any(ev["binary_sha256"] == a.get("executable_sha256") for a in arts):
                errors.append(f"{label}: binary hash matches no certified artifact")
                ok = False
        if ok:
            _verify_raw_binding(ev, label, evidence_dir, require_evidence_files, errors)
            evidence_names[gate] = ev
    for gate in [x.strip() for x in (required_evidence or "").split(",") if x.strip()]:
        if gate not in evidence_names:
            errors.append(f"missing mandatory certification evidence: {gate}")
    reviews = m.get("independent_reviews", [])
    if require_reviews:
        if not isinstance(reviews, list) or len(reviews) < 2:
            errors.append("at least two independent reviews are required")
        else:
            roles = set()
            expected_arch = {a.get("archive_sha256") for a in arts}
            expected_exe = {a.get("executable_sha256") for a in arts}
            for idx, r in enumerate(reviews):
                label = f"independent review {idx}"
                if not isinstance(r, dict) or r.get("status") not in ("pass", "passed", "approved"):
                    errors.append(f"{label} is not passed/approved"); continue
                raw_role = str(r.get("review") or r.get("role") or r.get("kind") or "").strip().lower().replace(" ", "_")
                role = REVIEW_ROLES.get(raw_role) or REVIEW_ROLES.get(raw_role.replace("_", "-"))
                if not role:
                    errors.append(f"{label} has missing/unknown independent review role {raw_role!r}"); continue
                if role in roles:
                    errors.append(f"{label} duplicates review role {role}"); continue
                roles.add(role)
                if r.get("commit") != commit:
                    errors.append(f"{label} is for a different revision")
                if r.get("candidate_id") != candidate_id:
                    errors.append(f"{label} is for a different candidate")
                if not r.get("findings_resolved", True):
                    errors.append(f"{label} has unresolved findings")
                ra = set(r.get("archive_hashes") or [])
                rexe = set(r.get("executable_hashes") or [])
                if ra != expected_arch:
                    errors.append(f"{label} archive hash set does not match certified artifacts")
                if rexe != expected_exe:
                    errors.append(f"{label} executable hash set does not match certified artifacts")
                _verify_raw_binding(r, label, evidence_dir, require_evidence_files, errors)
            missing_roles = {"release_engineering", "correctness_performance"} - roles
            if missing_roles:
                errors.append(f"missing independent review roles: {sorted(missing_roles)}")
    return errors, m

def cmd_verify(args):
    errors, m = verify_manifest(args.manifest, args.artifacts_dir, args.version, args.commit,
                                args.tree, args.tag, args.required_targets, args.required_evidence,
                                args.require_reviews, args.require_git_tag, args.repo_dir,
                                args.evidence_dir, args.require_evidence_files)
    if errors:
        for e in errors: print("FAIL:", e, file=sys.stderr)
        return 1
    result = {"ok": True, "manifest": args.manifest, "release_candidate": m.get("release_candidate"),
              "source_revision": m.get("final_certified_source_revision"),
              "source_tree": m.get("final_certified_source_tree"),
              "targets": [a.get("platform") for a in m.get("release_artifacts", [])]}
    if args.out: pathlib.Path(args.out).write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
    print(json.dumps(result))
    return 0

def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="command", required=True)
    b = sub.add_parser("build-manifest")
    b.add_argument("--version", required=True); b.add_argument("--tag", default="")
    b.add_argument("--candidate-id", default=""); b.add_argument("--provenance", action="append", default=[])
    b.add_argument("--artifacts-dir", required=True); b.add_argument("--out", required=True)
    b.add_argument("--run-id", default=""); b.add_argument("--workflow", default=""); b.add_argument("--event", default=""); b.add_argument("--ref", default="")
    b.add_argument("--require-targets", default=""); b.add_argument("--evidence", action="append", default=[])
    b.add_argument("--reviews", default="")
    b.add_argument("--evidence-dir", default=""); b.add_argument("--evidence-index", default="")
    b.add_argument("--reviews-dir", default="")
    v = sub.add_parser("verify")
    v.add_argument("--manifest", required=True); v.add_argument("--artifacts-dir", required=True)
    v.add_argument("--version", required=True); v.add_argument("--commit", required=True); v.add_argument("--tree", required=True)
    v.add_argument("--tag", required=True); v.add_argument("--required-targets", default="")
    v.add_argument("--required-evidence", default=""); v.add_argument("--require-reviews", action="store_true")
    v.add_argument("--require-git-tag", action="store_true"); v.add_argument("--repo-dir", default="")
    v.add_argument("--evidence-dir", default=""); v.add_argument("--require-evidence-files", action="store_true")
    v.add_argument("--out", default="")
    args = ap.parse_args()
    if args.command == "build-manifest": return cmd_build(args)
    return cmd_verify(args)
if __name__ == "__main__":
    raise SystemExit(main())
