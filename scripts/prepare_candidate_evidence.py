#!/usr/bin/env python3
"""Assemble exact-artifact evidence and external certification evidence for a candidate manifest."""
from __future__ import annotations
import argparse, json, pathlib, shutil, sys

def sha256_file(p):
    import hashlib
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""): h.update(c)
    return h.hexdigest()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--artifacts-dir", required=True)
    ap.add_argument("--evidence-dir", required=True)
    ap.add_argument("--source-evidence", required=True)
    ap.add_argument("--commit", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    art = pathlib.Path(args.artifacts_dir)
    evdir = pathlib.Path(args.evidence_dir)
    files = evdir / "files"
    files.mkdir(parents=True, exist_ok=True)
    records = []

    src_path = pathlib.Path(args.source_evidence)
    src = json.loads(src_path.read_text())
    if src.get("commit") != args.commit or src.get("status") != "passed":
        print("FAIL: source-level certification evidence is not passed for the exact commit", file=sys.stderr)
        return 1
    shutil.copy2(src_path, files / "source_level_certification.json")
    rec = dict(src)
    rec["raw_evidence"] = ["files/source_level_certification.json"]
    records.append(rec)

    for p in sorted(art.glob("certify-*.json")):
        data = json.loads(p.read_text())
        shutil.copy2(p, files / p.name)
        rec = dict(data)
        rec.setdefault("commit", args.commit)
        rec["raw_evidence"] = [f"files/{p.name}"]
        records.append(rec)

    prov_path = art / "release-provenance-linux-x86_64.json"
    cpu_path = art / "cpu-compatibility.json"
    if prov_path.is_file() and cpu_path.is_file():
        prov = json.loads(prov_path.read_text())
        cpu = json.loads(cpu_path.read_text())
        linux_archive = next((a for a in prov.get("archives", []) if "embed" not in a.get("name", "")), None)
        binary = (prov.get("binaries") or [{}])[0]
        archive_sha = linux_archive.get("sha256") if linux_archive else ""
        exe_sha = binary.get("sha256", "")
        wrapper = {
            "gate": "cpu_compatibility",
            "commit": args.commit,
            "platform": "linux-x86_64",
            "archive_sha256": archive_sha,
            "executable_sha256": exe_sha,
            "binary_sha256": exe_sha,
            "raw_cpu_compatibility": cpu,
        }
        (files / "cpu-compatibility-wrapper.json").write_text(json.dumps(wrapper, indent=2, sort_keys=True) + "\n")
        record = {
            "gate": "cpu_compatibility",
            "status": "passed" if cpu.get("ok") is True else "failed",
            "commit": args.commit,
            "platform": "linux-x86_64",
            "archive_sha256": archive_sha,
            "executable_sha256": exe_sha,
            "binary_sha256": exe_sha,
            "cpus": {k: bool(v.get("ok")) for k, v in (cpu.get("cpus") or {}).items()},
            "negative_controls_detected": bool(cpu.get("negative_controls")) and all(bool(x.get("detected")) for x in cpu.get("negative_controls", [])),
            "raw_evidence": ["files/cpu-compatibility-wrapper.json"],
        }
        records.append(record)

    external = evdir / "evidence.json"
    if external.is_file():
        data = json.loads(external.read_text())
        if isinstance(data, list):
            for rec in data:
                if isinstance(rec, dict):
                    rec = dict(rec)
                    rec.setdefault("commit", args.commit)
                    records.append(rec)
        elif isinstance(data, dict):
            rec = dict(data); rec.setdefault("commit", args.commit); records.append(rec)
    else:
        print(f"FAIL: external evidence index missing: {external}", file=sys.stderr)
        return 1
    pathlib.Path(args.out).write_text(json.dumps(records, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"ok": True, "evidence_records": len(records), "out": args.out}))
    return 0
if __name__ == "__main__":
    raise SystemExit(main())
