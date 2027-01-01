#!/usr/bin/env python3
"""Immutable release candidate manifest and fail-closed eligibility verification."""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, sys, time
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import release_provenance as prov

SCHEMA = "nift-release-candidate-manifest-v1"

def sha256_file(p):
    return prov.sha256_file(pathlib.Path(p))

def cmd_build(args):
    provenance_files = []
    for pattern in args.provenance:
        p = pathlib.Path(pattern)
        if p.is_file(): provenance_files.append(p)
        else: provenance_files.extend(sorted(pathlib.Path().glob(pattern)))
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
            # Linux packaging provenance may contain only embed bundle; release artifacts must include archive.
            primary = next((a for a in archives if not a.get("name", "").startswith("nift-embed-")), None)
        if primary is None:
            # For provenance supplied from packaging jobs, synthesize no release artifact; require explicit archive.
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
            "candidate_id": args.candidate_id,
            "provenance_manifest": pf.name,
            "provenance_sha256": sha256_file(pf),
        })
        seen.add(target)
    if args.require_targets:
        missing = [t for t in args.require_targets.split(",") if t and t not in seen]
        if missing:
            print(f"FAIL: missing provenance for targets: {missing}", file=sys.stderr); return 1
    evidence = []
    if args.evidence:
        for item in args.evidence:
            val = json.loads(pathlib.Path(item).read_text())
            if isinstance(val, list): evidence.extend(val)
            elif isinstance(val, dict) and "certification_evidence" in val: evidence.extend(val["certification_evidence"])
            else: evidence.append(val)
    reviews = []
    if args.reviews:
        reviews = json.loads(pathlib.Path(args.reviews).read_text())
    version = args.version or "4.26.0"
    commit = common_commit or ""
    manifest = {
        "schema": SCHEMA,
        "version": version,
        "release_candidate": args.candidate_id or f"rc-{args.run_id or 'local'}-{commit[:12]}",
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
    print(json.dumps({"ok": True, "out": args.out, "targets": sorted(seen), "artifacts": len(artifacts)}))
    return 0

def verify_manifest(manifest_path, artifacts_dir, expected_version, expected_commit, expected_tree,
                    expected_tag, required_targets, required_evidence, require_reviews=False,
                    require_git_tag=False, repo_dir=None):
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
    if not m.get("release_candidate"): errors.append("release_candidate identifier missing")
    arts = m.get("release_artifacts")
    if not isinstance(arts, list) or not arts:
        errors.append("release_artifacts missing"); arts = []
    seen = set()
    for a in arts:
        target = a.get("platform", "")
        if not target: errors.append("artifact missing platform"); continue
        if target in seen: errors.append(f"duplicate platform artifact: {target}")
        seen.add(target)
        if a.get("candidate_id") != m.get("release_candidate"):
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
        if ev.get("commit") != commit:
            errors.append(f"certification evidence from another source revision: {gate} commit={ev.get('commit')}")
            continue
        if ev.get("status") not in ("success", "passed", "ok"):
            errors.append(f"certification evidence not successful: {gate} status={ev.get('status')}")
            continue
        if gate.startswith("exact_artifact_certification"):
            if not ev.get("archive_sha256") or ev.get("archive_sha256") not in by_archive:
                errors.append(f"exact artifact evidence not bound to a certified archive: {gate}")
                continue
            art = by_archive[ev["archive_sha256"]]
            if ev.get("executable_sha256") and ev.get("executable_sha256") != art.get("executable_sha256"):
                errors.append(f"exact artifact evidence executable hash mismatch: {gate}")
                continue
        elif gate == "cpu_compatibility":
            linux = [a for a in arts if a.get("platform") == "linux-x86_64"]
            if not linux or ev.get("binary_sha256") != linux[0].get("executable_sha256"):
                errors.append("cpu_compatibility evidence is not bound to the certified Linux executable")
                continue
        elif ev.get("archive_sha256") and ev.get("archive_sha256") not in by_archive:
            errors.append(f"certification evidence references another artifact: {gate}")
            continue
        evidence_names[gate] = ev
    for gate in [x.strip() for x in (required_evidence or "").split(",") if x.strip()]:
        if gate not in evidence_names:
            errors.append(f"missing mandatory certification evidence: {gate}")
    reviews = m.get("independent_reviews", [])
    if require_reviews:
        if not isinstance(reviews, list) or len(reviews) < 2:
            errors.append("at least two independent reviews are required")
        else:
            for idx, r in enumerate(reviews):
                if not isinstance(r, dict) or r.get("status") not in ("pass", "passed", "approved"):
                    errors.append(f"independent review {idx} is not passed/approved")
                elif r.get("commit") and r.get("commit") != commit:
                    errors.append(f"independent review {idx} is for a different revision")
                elif not r.get("findings_resolved", True):
                    errors.append(f"independent review {idx} has unresolved findings")
    return errors, m

def cmd_verify(args):
    errors, m = verify_manifest(args.manifest, args.artifacts_dir, args.version, args.commit,
                                args.tree, args.tag, args.required_targets, args.required_evidence,
                                args.require_reviews, args.require_git_tag, args.repo_dir)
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
    v = sub.add_parser("verify")
    v.add_argument("--manifest", required=True); v.add_argument("--artifacts-dir", required=True)
    v.add_argument("--version", required=True); v.add_argument("--commit", required=True); v.add_argument("--tree", required=True)
    v.add_argument("--tag", required=True); v.add_argument("--required-targets", default="")
    v.add_argument("--required-evidence", default=""); v.add_argument("--require-reviews", action="store_true")
    v.add_argument("--require-git-tag", action="store_true"); v.add_argument("--repo-dir", default="")
    v.add_argument("--out", default="")
    args = ap.parse_args()
    if args.command == "build-manifest": return cmd_build(args)
    return cmd_verify(args)
if __name__ == "__main__":
    raise SystemExit(main())
