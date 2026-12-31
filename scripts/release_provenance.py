#!/usr/bin/env python3
"""Record and verify release artifact provenance (v4.26)."""
from __future__ import annotations
import argparse, hashlib, json, os, pathlib, platform, re, subprocess, sys, tarfile, time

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

def elf_info(path):
    out = {"name": path.name, "sha256": sha256_file(path), "bytes": path.stat().st_size}
    if os.name == "posix":
        notes = run(["readelf", "-n", str(path)])
        isa = re.findall(r"x86 ISA needed:\s*(.+)", notes)
        if isa: out["x86_isa_needed"] = isa[-1].strip()
        comment = run(["readelf", "-p", ".comment", str(path)])
        versions = re.findall(r"GCC: \([^)]*\) [^\r\n]+", comment)
        if versions: out["compiler_comment"] = versions[0].strip()
        dyn = run(["objdump", "-T", str(path)])
        glibc = sorted(set(re.findall(r"GLIBC_([0-9.]+)", dyn)), key=lambda s: [int(x) for x in s.split(".")])
        if glibc: out["max_glibc"] = "GLIBC_" + glibc[-1]
    return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--binary", action="append", default=[])
    ap.add_argument("--archive", action="append", default=[])
    ap.add_argument("--verify-sums", default="", help="verify existing SHA256SUMS format file")
    ap.add_argument("--version", default="")
    args = ap.parse_args()
    info = {"schema": "nift-release-provenance-v1", "recorded_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}
    info["git"] = {
        "commit": run(["git", "rev-parse", "HEAD"]),
        "tree": run(["git", "rev-parse", "HEAD^{tree}"]),
        "describe": run(["git", "describe", "--always", "--dirty"]),
        "status_porcelain": run(["git", "status", "--porcelain"]),
    }
    info["build_environment"] = {
        "platform": platform.platform(), "machine": platform.machine(),
        "python": sys.version.split()[0],
        "cc": run(["cc", "--version"]).splitlines()[0] if run(["cc", "--version"]) else "",
        "cxx": run(["c++", "--version"]).splitlines()[0] if run(["c++", "--version"]) else "",
        "env": {k: os.environ.get(k) for k in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "LDLIBS")},
    }
    if args.version: info["version"] = args.version
    info["binaries"] = [elf_info(pathlib.Path(p)) for p in args.binary]
    info["archives"] = []
    for a in args.archive:
        p = pathlib.Path(a)
        entry = {"name": p.name, "sha256": sha256_file(p), "bytes": p.stat().st_size}
        try:
            with tarfile.open(p, "r:*") as tf:
                members = []
                for m in tf.getmembers():
                    if m.isfile():
                        f = tf.extractfile(m)
                        h = hashlib.sha256(f.read()).hexdigest() if f else ""
                        members.append({"path": m.name, "bytes": m.size, "sha256": h})
                entry["members"] = members
        except Exception as exc:
            entry["archive_error"] = str(exc)
        info["archives"].append(entry)
    verified = None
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
            pathlib.Path(args.out).write_text(json.dumps(info, indent=2, sort_keys=True) + "\n")
            print("checksum verification failed", file=sys.stderr)
            return 1
    pathlib.Path(args.out).write_text(json.dumps(info, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"ok": True, "out": args.out, "binaries": len(info["binaries"]), "archives": len(info["archives"])}))
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
