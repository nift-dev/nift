#!/usr/bin/env python3
"""Negative controls for release candidate eligibility verification."""
from __future__ import annotations
import argparse, copy, hashlib, io, json, pathlib, shutil, subprocess, sys, tarfile, tempfile, zipfile
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import release_candidate as rc

def recompress(archive, out, mutate_binary=False):
    archive = pathlib.Path(archive); out = pathlib.Path(out)
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as zin, zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zout:
            for item in zin.infolist():
                data = zin.read(item.filename)
                if mutate_binary and pathlib.PurePosixPath(item.filename).name == "nift.exe":
                    data = data[:-1] + bytes([(data[-1] ^ 1) & 0xff])
                zout.writestr(item, data)
    else:
        with tarfile.open(archive, "r:*") as tin, tarfile.open(out, "w:gz") as tout:
            for member in tin.getmembers():
                if member.isfile():
                    f = tin.extractfile(member); data = f.read() if f else b""
                    if mutate_binary and pathlib.PurePosixPath(member.name).name == "nift":
                        data = data[:-1] + bytes([(data[-1] ^ 1) & 0xff])
                    info = copy.copy(member); info.size = len(data)
                    tout.addfile(info, io.BytesIO(data))
                else:
                    tout.addfile(member)

def write_manifest(path, manifest):
    pathlib.Path(path).write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")

def find_evidence(m, gate):
    for ev in m.get("certification_evidence", []):
        if isinstance(ev, dict) and ev.get("gate") == gate:
            return ev
    return None

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--manifest", required=True); ap.add_argument("--artifacts-dir", required=True)
    ap.add_argument("--version", required=True); ap.add_argument("--commit", required=True)
    ap.add_argument("--tree", required=True); ap.add_argument("--tag", required=True)
    ap.add_argument("--required-targets", default="linux-x86_64")
    ap.add_argument("--required-evidence", default="exact_artifact_certification,cpu_compatibility")
    ap.add_argument("--require-reviews", action="store_true")
    ap.add_argument("--evidence-dir", default="")
    ap.add_argument("--require-evidence-files", action="store_true")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    artifacts = pathlib.Path(args.artifacts_dir).resolve()
    evidence_src = pathlib.Path(args.evidence_dir).resolve() if args.evidence_dir else None
    base_manifest_path = pathlib.Path(args.manifest)
    base_manifest = json.loads(base_manifest_path.read_text())
    results = []
    repo_with_wrong_tag = None
    tag_repo_tmp = None
    if args.tag:
        tag_repo_tmp = tempfile.TemporaryDirectory(prefix="nift-neg-tag-")
        repo = pathlib.Path(tag_repo_tmp.name)
        subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
        subprocess.run(["git", "config", "user.email", "neg@example.invalid"], cwd=repo, check=True)
        subprocess.run(["git", "config", "user.name", "neg"], cwd=repo, check=True)
        (repo / "x").write_text("x")
        subprocess.run(["git", "add", "x"], cwd=repo, check=True)
        subprocess.run(["git", "commit", "-q", "-m", "wrong"], cwd=repo, check=True)
        subprocess.run(["git", "tag", args.tag], cwd=repo, check=True)
        repo_with_wrong_tag = repo
    def check(name, mutate=None, expect_failure=True, verify_args=None):
        with tempfile.TemporaryDirectory(prefix="nift-release-neg-") as td:
            td = pathlib.Path(td); m = copy.deepcopy(base_manifest)
            art = td / "artifacts"; shutil.copytree(artifacts, art)
            evdir = None
            if evidence_src and evidence_src.is_dir():
                evdir = td / "evidence"; shutil.copytree(evidence_src, evdir)
            va = dict(version=args.version, commit=args.commit, tree=args.tree, tag=args.tag,
                      required_targets=args.required_targets, required_evidence=args.required_evidence,
                      require_reviews=args.require_reviews)
            if verify_args: va.update(verify_args)
            if mutate: mutate(m, art, va, evdir)
            mp = td / "manifest.json"; write_manifest(mp, m)
            errors, _ = rc.verify_manifest(
                mp, art, va["version"], va["commit"], va["tree"], va["tag"],
                va["required_targets"], va["required_evidence"], va["require_reviews"],
                va.get("require_git_tag", False), va.get("repo_dir"),
                str(evdir) if evdir else None,
                va.get("require_evidence_files", args.require_evidence_files))
            rejected = bool(errors)
            ok = rejected == expect_failure
            results.append({"control": name, "expected_rejected": expect_failure,
                            "rejected": rejected, "ok": ok, "errors": errors[:6]})
    check("positive_control", expect_failure=False)
    def mod_binary(m, art, va, ev):
        a = m["release_artifacts"][0]; p = art / a["archive"]
        tmp = art / ("mut-" + a["archive"]); recompress(p, tmp, mutate_binary=True); tmp.replace(p)
    check("modified_executable_inside_archive", mod_binary)
    def mod_archive(m, art, va, ev):
        p = art / m["release_artifacts"][0]["archive"]
        data = p.read_bytes(); p.write_bytes(data[:-1] + bytes([(data[-1] ^ 0xff)]))
    check("modified_archive", mod_archive)
    def bad_checksum(m, art, va, ev):
        m["release_artifacts"][0]["archive_sha256"] = "0" * 64
    check("incorrect_archive_checksum", bad_checksum)
    def bad_commit(m, art, va, ev):
        m["final_certified_source_revision"] = "f" * 40
        m["testing_basis_revision"] = "f" * 40
        m["release_tag_target_revision"] = "f" * 40
    check("incorrect_source_sha", bad_commit)
    def bad_tree(m, art, va, ev):
        m["final_certified_source_tree"] = "e" * 40
    check("incorrect_git_tree_sha", bad_tree)
    def other_candidate(m, art, va, ev):
        m["release_artifacts"][0]["candidate_id"] = "rc-other-candidate"
    check("artifact_from_another_candidate", other_candidate)
    def missing_artifact(m, art, va, ev):
        (art / m["release_artifacts"][0]["archive"]).unlink()
    check("missing_artifact", missing_artifact)
    def expired(m, art, va, ev):
        m["release_artifacts"][0]["expired"] = True
    check("expired_artifact", expired)
    def failed_gate(m, art, va, ev):
        for evrec in m["certification_evidence"]:
            if evrec.get("gate") == args.required_evidence.split(",")[0]:
                evrec["status"] = "failed"
    check("failed_certification_workflow", failed_gate)
    def older_commit(m, art, va, ev):
        for evrec in m["certification_evidence"]:
            evrec["commit"] = "0" * 40
    check("certification_for_earlier_commit", older_commit)
    check("missing_mandatory_platform_result", verify_args={"required_targets": args.required_targets + ",linux-arm64"})
    def incompatible_isa(m, art, va, ev):
        a = m["release_artifacts"][0]; a["x86_isa_needed"] = ["x86-64-baseline", "x86-64-v2", "x86-64-v3"]
    check("incompatible_linux_instruction_set", incompatible_isa)
    def bad_tag_target(m, art, va, ev):
        m["release_tag_target_revision"] = "d" * 40
    check("unexpected_release_tag_target", bad_tag_target)
    def stale_manifest(m, art, va, ev):
        m["release_candidate"] = "stale-candidate"
    check("stale_or_substituted_manifest", stale_manifest)
    def remove_gate(m, art, va, ev, gate):
        m["certification_evidence"] = [x for x in m.get("certification_evidence", []) if x.get("gate") != gate]
    check("missing_performance_certification", lambda m, art, va, ev: remove_gate(m, art, va, ev, "website_generator_performance"))
    def fail_perf(m, art, va, ev):
        r = find_evidence(m, "website_generator_performance")
        if r: r["status"] = "failed"
    check("failed_website_generator_performance_gate", fail_perf)
    def fail_mem(m, art, va, ev):
        r = find_evidence(m, "website_generator_memory")
        if r: r.setdefault("verification", {})["peak_rss_within_budget"] = False
    check("failed_memory_regression_gate", fail_mem)
    def missing_review(m, art, va, ev):
        if isinstance(m.get("independent_reviews"), list) and m["independent_reviews"]:
            m["independent_reviews"] = m["independent_reviews"][:-1]
        else:
            m["independent_reviews"] = []
    check("missing_independent_review", missing_review)
    def review_old_candidate(m, art, va, ev):
        if isinstance(m.get("independent_reviews"), list) and m["independent_reviews"]:
            m["independent_reviews"][0]["candidate_id"] = "rc-old-candidate"
            m["independent_reviews"][0]["commit"] = "1" * 40
        else:
            m["independent_reviews"] = [{"candidate_id": "rc-old", "commit": "1" * 40}]
    check("independent_review_of_earlier_candidate", review_old_candidate)
    def perf_bad_hash(m, art, va, ev):
        r = find_evidence(m, "website_generator_performance")
        if r: r["binary_sha256"] = "0" * 64
    check("incorrect_executable_hash_in_performance_evidence", perf_bad_hash)
    check("incorrect_actual_git_tag_target", verify_args={"require_git_tag": True, "repo_dir": str(repo_with_wrong_tag)})
    def fabricated_provenance(m, art, va, ev):
        for rec in m.get("certification_evidence", []):
            ef = rec.get("evidence_files") or []
            if ef and ev:
                target = ev / ef[0]["path"]
                if target.is_file():
                    target.write_bytes(target.read_bytes() + b"\n")
                    return
            if ef:
                ef[0]["sha256"] = "0" * 64
                return
        m.setdefault("certification_evidence", []).append({"gate": "unrelated_provenance"})
    check("fabricated_or_incomplete_provenance", fabricated_provenance)
    def installer_wrong_exe(m, art, va, ev):
        r = find_evidence(m, "distribution_certification")
        if r:
            r["fresh_install_binary_sha256"] = "4" * 64
            r["installer_rehearsal_executable_sha256"] = "4f366997" + "0" * 56
        else:
            m.setdefault("certification_evidence", []).append({"gate": "distribution_certification", "fresh_install_binary_sha256": "4" * 64})
    check("installer_evidence_for_different_executable", installer_wrong_exe)
    if tag_repo_tmp: tag_repo_tmp.cleanup()
    out = {"schema": "nift-release-integrity-controls-v1",
           "manifest": str(base_manifest_path), "positive_control_passed": results[0]["ok"],
           "all_negative_controls_rejected": all(r["ok"] for r in results[1:]),
           "controls": results}
    pathlib.Path(args.out).write_text(json.dumps(out, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"positive": results[0]["ok"], "all_negative_rejected": all(r["ok"] for r in results[1:]),
                      "controls": [(r["control"], r["ok"]) for r in results]}))
    return 0 if results[0]["ok"] and all(r["ok"] for r in results[1:]) else 1
if __name__ == "__main__":
    raise SystemExit(main())
