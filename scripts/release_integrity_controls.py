#!/usr/bin/env python3
"""Negative controls for release candidate eligibility verification."""
from __future__ import annotations
import argparse, copy, hashlib, io, json, pathlib, shutil, sys, tarfile, tempfile, zipfile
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

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--manifest", required=True); ap.add_argument("--artifacts-dir", required=True)
    ap.add_argument("--version", required=True); ap.add_argument("--commit", required=True)
    ap.add_argument("--tree", required=True); ap.add_argument("--tag", required=True)
    ap.add_argument("--required-targets", default="linux-x86_64")
    ap.add_argument("--required-evidence", default="exact_artifact_certification,cpu_compatibility")
    ap.add_argument("--require-reviews", action="store_true")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    artifacts = pathlib.Path(args.artifacts_dir).resolve()
    base_manifest_path = pathlib.Path(args.manifest)
    base_manifest = json.loads(base_manifest_path.read_text())
    results = []
    def check(name, mutate=None, expect_failure=True, verify_args=None):
        with tempfile.TemporaryDirectory(prefix="nift-release-neg-") as td:
            td = pathlib.Path(td); m = copy.deepcopy(base_manifest)
            art = td / "artifacts"; shutil.copytree(artifacts, art)
            va = dict(version=args.version, commit=args.commit, tree=args.tree, tag=args.tag,
                      required_targets=args.required_targets, required_evidence=args.required_evidence,
                      require_reviews=args.require_reviews)
            if verify_args: va.update(verify_args)
            if mutate: mutate(m, art, va)
            mp = td / "manifest.json"; write_manifest(mp, m)
            errors, _ = rc.verify_manifest(mp, art, va["version"], va["commit"], va["tree"], va["tag"],
                                           va["required_targets"], va["required_evidence"], va["require_reviews"])
            rejected = bool(errors)
            ok = rejected == expect_failure
            results.append({"control": name, "expected_rejected": expect_failure,
                            "rejected": rejected, "ok": ok, "errors": errors[:4]})
    check("positive_control", expect_failure=False)
    def mod_binary(m, art, va):
        a = m["release_artifacts"][0]; p = art / a["archive"]
        tmp = art / ("mut-" + a["archive"]); recompress(p, tmp, mutate_binary=True); tmp.replace(p)
    check("modified_executable_inside_archive", mod_binary)
    def mod_archive(m, art, va):
        p = art / m["release_artifacts"][0]["archive"]
        data = p.read_bytes(); p.write_bytes(data[:-1] + bytes([(data[-1] ^ 0xff)]))
    check("modified_archive", mod_archive)
    def bad_checksum(m, art, va):
        m["release_artifacts"][0]["archive_sha256"] = "0" * 64
    check("incorrect_archive_checksum", bad_checksum)
    def bad_commit(m, art, va):
        m["final_certified_source_revision"] = "f" * 40
        m["testing_basis_revision"] = "f" * 40
        m["release_tag_target_revision"] = "f" * 40
    check("incorrect_source_sha", bad_commit)
    def bad_tree(m, art, va):
        m["final_certified_source_tree"] = "e" * 40
    check("incorrect_git_tree_sha", bad_tree)
    def other_candidate(m, art, va):
        m["release_artifacts"][0]["candidate_id"] = "rc-other-candidate"
    check("artifact_from_another_candidate", other_candidate)
    def missing_artifact(m, art, va):
        (art / m["release_artifacts"][0]["archive"]).unlink()
    check("missing_artifact", missing_artifact)
    def expired(m, art, va):
        m["release_artifacts"][0]["expired"] = True
    check("expired_artifact", expired)
    def failed_gate(m, art, va):
        for ev in m["certification_evidence"]:
            if ev.get("gate") == args.required_evidence.split(",")[0]:
                ev["status"] = "failed"
    check("failed_certification_workflow", failed_gate)
    def older_commit(m, art, va):
        for ev in m["certification_evidence"]:
            ev["commit"] = "0" * 40
    check("certification_for_earlier_commit", older_commit)
    check("missing_mandatory_platform_result", verify_args={"required_targets": args.required_targets + ",macos-arm64"})
    def incompatible_isa(m, art, va):
        a = m["release_artifacts"][0]; a["x86_isa_needed"] = ["x86-64-baseline", "x86-64-v2", "x86-64-v3"]
    check("incompatible_linux_instruction_set", incompatible_isa)
    def bad_tag_target(m, art, va):
        m["release_tag_target_revision"] = "d" * 40
    check("unexpected_release_tag_target", bad_tag_target)
    def stale_manifest(m, art, va):
        m["release_candidate"] = "stale-candidate"
        # Leave artifacts pinned to the previous candidate id: substitution check fires.
    check("stale_or_substituted_manifest", stale_manifest)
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
