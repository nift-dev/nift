#!/usr/bin/env python3
"""Create deterministic release archives from staged release files."""
from __future__ import annotations
import argparse, gzip, io, os, pathlib, tarfile, zipfile

def files_for(binary: pathlib.Path, extras):
    items = [(binary.name, binary, 0o755)]
    for e in extras:
        p = pathlib.Path(e)
        items.append((p.name, p, 0o644))
    return sorted(items, key=lambda x: x[0])

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--platform", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--binary", required=True)
    ap.add_argument("--output", required=True)
    ap.add_argument("--mtime", type=int, default=None)
    ap.add_argument("extra", nargs="*")
    args = ap.parse_args()
    binary = pathlib.Path(args.binary)
    if not binary.is_file():
        raise SystemExit(f"FAIL: binary not found: {binary}")
    epoch = args.mtime
    if epoch is None:
        env = os.environ.get("SOURCE_DATE_EPOCH", "")
        epoch = int(env) if env.isdigit() else 1704067200
    root = f"nift-{args.version}-{args.platform}"
    items = files_for(binary, args.extra)
    out = pathlib.Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    if out.name.endswith(".zip"):
        with zipfile.ZipFile(out, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
            for name, path, mode in items:
                data = path.read_bytes()
                zi = zipfile.ZipInfo(f"{root}/{name}", date_time=(2024, 1, 1, 0, 0, 0))
                zi.compress_type = zipfile.ZIP_DEFLATED
                zi.create_system = 3
                zi.external_attr = (mode & 0o777) << 16
                zi.flag_bits |= 0x800
                zf.writestr(zi, data)
    else:
        raw = io.BytesIO()
        with tarfile.open(fileobj=raw, mode="w") as tf:
            for name, path, mode in items:
                data = path.read_bytes()
                info = tarfile.TarInfo(f"{root}/{name}")
                info.size = len(data)
                info.mode = mode
                info.uid = 0; info.gid = 0
                info.uname = ""; info.gname = ""
                info.mtime = epoch
                tf.addfile(info, io.BytesIO(data))
        with open(out, "wb") as fh:
            with gzip.GzipFile(filename="", mode="wb", fileobj=fh, mtime=0, compresslevel=9) as gz:
                gz.write(raw.getvalue())
    print(f"packed {out} ({out.stat().st_size} bytes)")
    return 0
if __name__ == "__main__":
    raise SystemExit(main())
