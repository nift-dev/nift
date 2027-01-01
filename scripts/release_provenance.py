#!/usr/bin/env python3
"""Record and verify release artifact provenance (v4.26)."""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, platform, re, subprocess, sys, tarfile, tempfile, time, zipfile

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()

def run(cmd):
    try:
        p = subprocess.run(cmd, text=True, capture_output=True, timeout=30)
        return (p.stdout + p.stderr).strip()
    except Exception as exc:
        return f"unavailable: {exc}"

def version_key(text):
    return [int(x) for x in re.findall(r"\d+", str(text))]

def binary_contract_info(path, target_entry):
    out = {"name": path.name, "sha256": sha256_file(path), "bytes": path.stat().st_size}
    out["arch_check"] = run(["file", str(path)]).splitlines()[0] if run(["file", str(path)]) else ""
    machine = run(["readelf", "-h", str(path)]) if os.name == "posix" else ""
    arch = target_entry.get("arch", "")
    m = re.search(r"Machine:\s+(.+)", machine or "")
    if m:
        out["elf_machine"] = m.group(1).strip()
        expected_fragment = "X86-64" if arch == "x86_64" else "AArch64" if arch in ("arm64", "aarch64") else arch
        out["arch_matches_contract"] = expected_fragment.lower() in out["elf_machine"].lower()
    elif out["arch_check"]:
        tokens = out["arch_check"].lower()
        out["arch_matches_contract"] = (("x86-64" in tokens or "x86_64" in tokens or "x86-64" in tokens)
                                        if arch == "x86_64" else
                                        ("aarch64" in tokens or "arm64" in tokens) if arch in ("arm64", "aarch64")
                                        else arch.lower() in tokens)
    else:
        out["arch_matches_contract"] = False
    if os.name == "posix":
        notes = run(["readelf", "-n", str(path)])
        isa = re.findall(r"x86 ISA needed:\s*(.+)", notes)
        if isa:
            values = []
            for item in isa:
                values.extend(part.strip() for part in item.split(",") if part.strip())
            out["x86_isa_needed_list"] = values
            out["x86_isa_needed"] = ", ".join(values)
        comment = run(["readelf", "-p", ".comment", str(path)])
        versions = re.findall(r"GCC: \([^)]*\) [^\r\n]+", comment)
        if versions:
            out["compiler_comment"] = versions[0].strip()
        dyn = run(["objdump", "-T", str(path)])
        glibc = sorted(set(re.findall(r"GLIBC_([0-9.]+)", dyn)), key=version_key)
        if glibc:
            out["max_glibc"] = "GLIBC_" + glibc[-1]
            out["min_glibc_required"] = glibc[-1]
        # shared library dependencies / dynamic notes
        out["dynamic"] = run(["ldd", str(path)]).splitlines()[:20] if "ldd" in (run(["which", "ldd"]) or "") else []
    return out

def validate_binary_contract(info, target_entry, errors):
    name = info.get("name", "?")
    arch = target_entry.get("arch", "")
    if not info.get("arch_matches_contract"):
        errors.append(f"{name}: architecture does not match contract ({arch}); file={info.get('arch_check','')}")
    if arch == "x86_64":
        isa_values = info.get("x86_isa_needed_list") or ([info["x86_isa_needed"]] if info.get("x86_isa_needed") else [])
        allowed = target_entry.get("allowed_x86_isa_needed")
        reject = target_entry.get("reject_x86_isa_needed") or []
        if isa_values:
            bad = [isa for isa in isa_values if isa in reject or (allowed and isa not in allowed)]
            if bad:
                errors.append(f"{name}: unexpected/forbidden x86 ISA needed {bad!r}, allowed {allowed}")
        elif target_entry.get("require_isa_note", False) and target_entry.get("cpu_isa_baseline", "").startswith("x86-64"):
            errors.append(f"{name}: missing x86 ISA-needed note; cannot prove x86-64 baseline")
    max_glibc = target_entry.get("max_glibc_required")
    actual = info.get("min_glibc_required")
    if max_glibc and actual:
        if version_key(actual) > version_key(max_glibc):
            errors.append(f"{name}: requires GLIBC_{actual}, exceeds contract max {max_glibc}")
        info["minimum_os"] = f"Linux glibc {actual} or newer"
    else:
        info["minimum_os"] = target_entry.get("min_os", "")

def extract_archive_members(archive_path):
    members = []
    if archive_path.suffix == ".zip" or zipfile.is_zipfile(archive_path):
        with zipfile.ZipFile(archive_path) as zf:
            for name in zf.namelist():
                if name.endswith("/"): continue
                data = zf.read(name)
                members.append({"path": name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()})
    else:
        with tarfile.open(archive_path, "r:*") as tf:
            for m in tf.getmembers():
                if not m.isfile(): continue
                f = tf.extractfile(m)
                data = f.read() if f else b""
                members.append({"path": m.name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()})
    return members

def archive_info(path):
    entry = {"name": path.name, "sha256": sha256_file(path), "bytes": path.stat().st_size}
    try:
        entry["members"] = extract_archive_members(path)
    except Exception as exc:
        entry["archive_error"] = str(exc)
    return entry

def verify_manifest_artifacts(manifest, artifacts_dir, expected_commit, expected_tree, expected_targets, errors):
    path = artifacts_dir
    target = manifest.get("target", "")
    if manifest.get("schema") != "nift-release-provenance-v1":
        errors.append(f"manifest schema unsupported: {manifest.get('schema')}")
    if len(manifest.get("git", {}).get("commit", "")) != 40:
        errors.append("manifest git commit missing/invalid")
    if expected_commit and manifest.get("git", {}).get("commit") != expected_commit:
        errors.append(f"manifest commit {manifest.get('git',{}).get('commit')} != expected {expected_commit}")
    if expected_tree and manifest.get("git", {}).get("tree") != expected_tree:
        errors.append(f"manifest tree {manifest.get('git',{}).get('tree')} != expected {expected_tree}")
    archives = manifest.get("archives", [])
    if len(archives) != 1:
        errors.append(f"{target}: expected exactly one archive in provenance manifest")
    for a in archives:
        ap = path / a["name"]
        if not ap.is_file():
            errors.append(f"{target}: expected artifact missing: {a['name']}")
            continue
        if sha256_file(ap) != a["sha256"]:
            errors.append(f"{target}: artifact SHA-256 mismatch: {a['name']}")
        try:
            members = extract_archive_members(ap)
        except Exception as exc:
            errors.append(f"{target}: cannot read artifact {a['name']}: {exc}")
            continue
        bin_name = "nift.exe" if target.startswith("windows") else "nift"
        matching = [m for m in members if pathlib.PurePosixPath(m["path"]).name == bin_name]
        if "embed" in a["name"]:
            pass  # embedding bundle contains libraries/headers, not the CLI binary
        elif len(matching) != 1:
            errors.append(f"{target}: archive has {len(matching)} {bin_name} members")
        elif manifest.get("binaries"):
            if matching[0]["sha256"] != manifest["binaries"][0].get("sha256"):
                errors.append(f"{target}: archive binary hash does not match certified manifest binary")
    return target

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="")
    ap.add_argument("--binary", action="append", default=[])
    ap.add_argument("--archive", action="append", default=[])
    ap.add_argument("--verify-sums", default="", help="verify existing SHA256SUMS format file")
    ap.add_argument("--version", default="")
    ap.add_argument("--target", default="")
    ap.add_argument("--contract", default="")
    ap.add_argument("--build-environment", default="")
    ap.add_argument("--require-clean-source", action="store_true")
    ap.add_argument("--verify-manifests", nargs="*", default=[])
    ap.add_argument("--artifacts-dir", default="")
    ap.add_argument("--expected-commit", default="")
    ap.add_argument("--expected-tree", default="")
    ap.add_argument("--require-targets", default="")
    args = ap.parse_args()
    errors = []
    if args.verify_manifests:
        if not args.artifacts_dir:
            print("FAIL: --artifacts-dir is required with --verify-manifests", file=sys.stderr); return 1
        targets = []
        for mf in args.verify_manifests:
            try:
                manifest = json.loads(pathlib.Path(mf).read_text())
            except Exception as exc:
                errors.append(f"cannot read manifest {mf}: {exc}"); continue
            targets.append(verify_manifest_artifacts(manifest, pathlib.Path(args.artifacts_dir),
                                                     args.expected_commit, args.expected_tree,
                                                     args.require_targets, errors))
        if args.require_targets:
            required = {x.strip() for x in args.require_targets.split(",") if x.strip()}
            missing = sorted(required - set(targets))
            if missing: errors.append(f"missing provenance manifests for targets: {missing}")
        if len(targets) != len(set(targets)):
            errors.append(f"duplicate provenance manifests for targets: {targets}")
        if errors:
            for e in errors: print("FAIL:", e, file=sys.stderr)
            return 1
        print(json.dumps({"ok": True, "verified_manifests": len(args.verify_manifests),
                          "targets": sorted(set(targets))}))
        return 0
    info = {"schema": "nift-release-provenance-v1",
            "recorded_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "target": args.target}
    info["git"] = {
        "commit": run(["git", "rev-parse", "HEAD"]),
        "tree": run(["git", "rev-parse", "HEAD^{tree}"]),
        "describe": run(["git", "describe", "--always", "--dirty"]),
        "status_porcelain": run(["git", "status", "--porcelain"]),
        "tracked_status": run(["git", "status", "--porcelain", "--untracked-files=no"]),
    }
    if args.require_clean_source and info["git"].get("tracked_status"):
        errors.append("tracked source tree has uncommitted changes")
    if args.require_clean_source and info["git"]["describe"].endswith("-dirty"):
        errors.append("git describe reports a dirty tree")
    info["build_environment"] = {
        "platform": platform.platform(), "machine": platform.machine(),
        "python": sys.version.split()[0],
        "cc": run(["cc", "--version"]).splitlines()[0] if run(["cc", "--version"]) else "",
        "cxx": run(["c++", "--version"]).splitlines()[0] if run(["c++", "--version"]) else "",
        "ld": run(["ld", "--version"]).splitlines()[0] if run(["ld", "--version"]) else "",
        "make": run(["make", "--version"]).splitlines()[0] if run(["make", "--version"]) else "",
        "env": {k: os.environ.get(k) for k in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "LDLIBS", "SOURCE_DATE_EPOCH")},
    }
    contract_entry = None
    if args.contract or args.target:
        if not args.contract or not args.target:
            errors.append("--contract and --target must be supplied together")
        else:
            cp = pathlib.Path(args.contract)
            try:
                contract = json.loads(cp.read_text())
                contract_entry = contract.get("targets", {}).get(args.target)
                if contract_entry is None:
                    errors.append(f"target {args.target} not present in release contract")
                info["build_contract"] = {"path": str(cp), "sha256": sha256_file(cp), "target": args.target}
            except Exception as exc:
                errors.append(f"cannot read build contract: {exc}")
    info["binaries"] = [binary_contract_info(pathlib.Path(p), contract_entry or {}) for p in args.binary]
    if contract_entry:
        for b in info["binaries"]:
            validate_binary_contract(b, contract_entry, errors)
    info["archives"] = [archive_info(pathlib.Path(a)) for a in args.archive]
    if contract_entry and info["archives"]:
        bin_hashes = {b["sha256"] for b in info["binaries"]}
        for archive in info["archives"]:
            matches = [m for m in archive.get("members", [])
                       if pathlib.PurePosixPath(m["path"]).name in ("nift", "nift.exe")]
            if "embed" in archive["name"]:
                archive["binary_member"] = None
                continue
            if len(matches) != 1:
                errors.append(f"archive {archive['name']} must contain exactly one nift binary member")
            else:
                archive["binary_member"] = matches[0]
                if bin_hashes and matches[0]["sha256"] not in bin_hashes:
                    errors.append(f"archive binary {matches[0]['path']} does not match supplied --binary hash")
    if args.build_environment:
        try:
            benv = json.loads(pathlib.Path(args.build_environment).read_text())
            info["release_build_environment"] = benv
            if benv.get("git_commit") and benv["git_commit"] != info["git"]["commit"]:
                errors.append("build environment commit does not match source commit")
            if benv.get("git_tree") and benv["git_tree"] != info["git"]["tree"]:
                errors.append("build environment tree does not match source tree")
            if args.target and benv.get("target") != args.target:
                errors.append("build environment target does not match manifest target")
            if contract_entry and benv.get("contract_sha256") != info.get("build_contract", {}).get("sha256"):
                errors.append("build environment contract hash does not match current contract")
            if contract_entry:
                expected_flags = {"CFLAGS": " ".join(contract_entry.get("cflags", [])),
                                  "CXXFLAGS": " ".join(contract_entry.get("cxxflags", [])),
                                  "LDFLAGS": " ".join(contract_entry.get("ldflags", [])),
                                  "LDLIBS": ""}
                if "libffi_cflags" in contract_entry:
                    expected_flags["LIBFFI_CFLAGS"] = " ".join(contract_entry["libffi_cflags"])
                if benv.get("effective_flags") != expected_flags:
                    errors.append("build environment flags differ from pinned contract")
                cxx_first = (benv.get("compilers", {}).get("cxx") or "").splitlines()
                if cxx_first and contract_entry.get("compiler_version_regex") and \
                   not re.search(contract_entry["compiler_version_regex"], cxx_first[0]):
                    errors.append("build compiler does not satisfy pinned contract")
            if args.require_clean_source and benv.get("git_commit") != info["git"]["commit"]:
                errors.append("build environment missing source commit")
        except Exception as exc:
            errors.append(f"cannot read build environment record: {exc}")
    if args.version: info["version"] = args.version
    if args.verify_sums:
        verified = {}
        base = pathlib.Path(args.verify_sums).parent
        for line in pathlib.Path(args.verify_sums).read_text().splitlines():
            if not line.strip(): continue
            digest, name = line.split(None, 1); name = name.strip().lstrip("*")
            target = base / name
            ok = target.is_file() and sha256_file(target) == digest
            verified[name] = {"expected": digest, "present": target.is_file(), "match": ok}
        info["checksum_verification"] = verified
        if not all(v["match"] for v in verified.values()):
            errors.append("checksum verification failed")
    if args.out:
        pathlib.Path(args.out).write_text(json.dumps(info, indent=2, sort_keys=True) + "\n")
    if errors:
        for e in errors: print("FAIL:", e, file=sys.stderr)
        return 1
    print(json.dumps({"ok": True, "out": args.out, "binaries": len(info["binaries"]),
                      "archives": len(info["archives"])}))
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
