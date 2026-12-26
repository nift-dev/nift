#!/usr/bin/env python3
"""v4.22 V5 -> V6 tracked-cache compatibility contract.

A genuine v4.21 V5 cache fixture (legacy checksum + legacy source digest) must
still be readable, upgrade once to V6, reject corrupted header stamps/checksums,
and honor forced full-digest validation.
"""
import base64, json, os, pathlib, struct, subprocess, sys, tempfile, time

AP_ARGS = None
NIFT = os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift"))
if sys.platform == "win32":
    print("SKIP v422 tracked-cache V5 compatibility on Windows (POSIX targeted cache)")
    sys.exit(77)
CHECKS = 0

TRACKED = base64.b64decode(
    "eyJ0cmFja2VkIjpbeyJuYW1lIjoicC8wIiwidGl0bGUiOiJUMCIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzEiLCJ0aXRsZSI6IlQxIiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9LHsibmFtZSI6InAvMiIsInRpdGxlIjoiVDIiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC8zIiwidGl0bGUiOiJUMyIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzQiLCJ0aXRsZSI6IlQ0IiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9LHsibmFtZSI6InAvNSIsInRpdGxlIjoiVDUiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC82IiwidGl0bGUiOiJUNiIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzciLCJ0aXRsZSI6IlQ3IiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9LHsibmFtZSI6InAvOCIsInRpdGxlIjoiVDgiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC85IiwidGl0bGUiOiJUOSIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzEwIiwidGl0bGUiOiJUMTAiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC8xMSIsInRpdGxlIjoiVDExIiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9LHsibmFtZSI6InAvMTIiLCJ0aXRsZSI6IlQxMiIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzEzIiwidGl0bGUiOiJUMTMiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC8xNCIsInRpdGxlIjoiVDE0IiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9LHsibmFtZSI6InAvMTUiLCJ0aXRsZSI6IlQxNSIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzE2IiwidGl0bGUiOiJUMTYiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC8xNyIsInRpdGxlIjoiVDE3IiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9LHsibmFtZSI6InAvMTgiLCJ0aXRsZSI6IlQxOCIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzE5IiwidGl0bGUiOiJUMTkiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC8yMCIsInRpdGxlIjoiVDIwIiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9LHsibmFtZSI6InAvMjEiLCJ0aXRsZSI6IlQyMSIsInRlbXBsYXRlIjoidGVtcGxhdGVzL3RlbXBsYXRlLmh0bWwifSx7Im5hbWUiOiJwLzIyIiwidGl0bGUiOiJUMjIiLCJ0ZW1wbGF0ZSI6InRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sIn0seyJuYW1lIjoicC8yMyIsInRpdGxlIjoiVDIzIiwidGVtcGxhdGUiOiJ0ZW1wbGF0ZXMvdGVtcGxhdGUuaHRtbCJ9XX0=")
V5_CACHE = base64.b64decode(
    "TklGVFRSSzIAAAAAAAAAAAUAAAAAAAAAURBmE9RuQ/LDTvz0mh6h00EGAAAAAAAAGAAAAAEAAAAaOisk+jZbDneDL2sAAAAAsUDwLwAAAAB3gy9rAAAAALFA8C8AAAAAoAAAAAAAAABYAgAAAAAAAIADAAAAAAAA8RZqvJXE/H4AAAAAFwAAAHRlbXBsYXRlcy90ZW1wbGF0ZS5odG1sAAMAAAACAAAAAAAAAHAvMFQwAwAAAAIAAAAAAAAAcC8xVDEDAAAAAgAAAAAAAABwLzJUMgMAAAACAAAAAAAAAHAvM1QzAwAAAAIAAAAAAAAAcC80VDQDAAAAAgAAAAAAAABwLzVUNQMAAAACAAAAAAAAAHAvNlQ2AwAAAAIAAAAAAAAAcC83VDcDAAAAAgAAAAAAAABwLzhUOAMAAAACAAAAAAAAAHAvOVQ5BAAAAAMAAAAAAAAAcC8xMFQxMAQAAAADAAAAAAAAAHAvMTFUMTEEAAAAAwAAAAAAAABwLzEyVDEyBAAAAAMAAAAAAAAAcC8xM1QxMwQAAAADAAAAAAAAAHAvMTRUMTQEAAAAAwAAAAAAAABwLzE1VDE1BAAAAAMAAAAAAAAAcC8xNlQxNgQAAAADAAAAAAAAAHAvMTdUMTcEAAAAAwAAAAAAAABwLzE4VDE4BAAAAAMAAAAAAAAAcC8xOVQxOQQAAAADAAAAAAAAAHAvMjBUMjAEAAAAAwAAAAAAAABwLzIxVDIxBAAAAAMAAAAAAAAAcC8yMlQyMgQAAAADAAAAAAAAAHAvMjNUMjMAAAAAAAAAABEAAAAiAAAAMwAAAEQAAABVAAAAZgAAAHcAAACIAAAAmQAAAKoAAAC9AAAA0AAAAOMAAAD2AAAACQEAABwBAAAvAQAAQgEAAFUBAABoAQAAewEAAI4BAAChAQAAtAEAAAAAAABtfzkkAHdrEFU8wa0hsAZq3cjDxHITvj8dxNCQzRr9cB2UwGjxpQnkBWX96qEVVFIt6PC+RWdZGP2YmI4RLUoXDci9RIFImkwllhzQrhaIzwH68Rd9dkiYn5IDWEKC0VkhqCHR9vVeBnvZrgUfv2G8Wcf1iTQUyJQfkwkxUU9vjWnQxpGcBDKMwy4I5DaUx1EBfc9hgSE89m/nCqIh8nNyh1i/zQ3OrrSlExyhkiqZnC8xq+sVpCmzwcJcj0sMKc/AWaxfUfHycnNbrF9R8vJyJl2sX1Hz8nLZXqxfUfTycoxgrF9R9fJyP2KsX1H28nLyY6xfUffycqVlrF9R+PJyvmqsX1H78nJxbKxfUfzyctDS3JFF/Sn/g9TckUX+Kf821tyRRf8p/+nX3JFFACr/oDblkUUGNP9TOOWRRQc0/zhE5ZFFDjT/60XlkUUPNP+eR+WRRRA0/1FJ5ZFFETT/BEvlkUUSNP+3TOWRRRM0/2pO5ZFFFDT/HVDlkUUVNP+DUdFrlabCQQIAAAADAAAAAAAAAAEAAAAGAAAABwAAAAQAAAAFAAAACAAAAAkAAAAUAAAAFQAAABYAAAAXAAAAEwAAABIAAAALAAAACgAAAA0AAAAMAAAADwAAAA4AAAARAAAAEAAAAA==")

SIDECAR_CACHE = base64.b64decode(
    "TklGVFMxAAABAAAAAQAAAAkAAABjb250ZW50L3B3gy9rAAAAAIp67y8AAAAA")


def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError(f"{label}: {detail}")

def run(root, *args, env=None):
    e = dict(os.environ, NIFT_INFO_PACK_THRESHOLD="8")
    if env:
        e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, capture_output=True, text=True, timeout=120)
    if p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    return p

def validation(stderr):
    for line in stderr.splitlines():
        if "NIFT_TRACKED_STATS validation=" in line:
            return line.split("validation=", 1)[1].strip()
    return None

def setup(root):
    for d in (".nift/public", "templates", "content/p", "public"):
        (root / d).mkdir(parents=True, exist_ok=True)
    (root / ".nift/config.json").write_text(json.dumps({"config": {
        "content-dir": "content/", "content-ext": ".html", "output-dir": "public/", "output-ext": ".html",
        "default-template": "templates/template.html", "build-threads": 2, "incremental-mode": "modified"}},
        separators=(",", ":")))
    (root / "templates/template.html").write_text("V:$[page.title]|@content")
    for i in range(24):
        (root / f"content/p/{i}.html").write_text(f"body{i}\n")
    tracked = root / ".nift/tracked.json"
    tracked.write_bytes(TRACKED)
    st = tracked.stat()
    cache = bytearray(V5_CACHE)
    struct.pack_into("<q", cache, 64, st.st_mtime_ns // 1_000_000_000)
    struct.pack_into("<I", cache, 72, st.st_mtime_ns % 1_000_000_000)
    struct.pack_into("<q", cache, 80, st.st_ctime_ns // 1_000_000_000)
    struct.pack_into("<I", cache, 88, st.st_ctime_ns % 1_000_000_000)
    (root / ".nift/public/sidecar-cache.bin").write_bytes(SIDECAR_CACHE)
    (root / ".nift/public/tracked-cache.bin").write_bytes(bytes(cache))

def cache_version(root):
    return struct.unpack_from("<I", (root / ".nift/public/tracked-cache.bin").read_bytes(), 16)[0]

with tempfile.TemporaryDirectory(prefix="nift-v422-v5-") as td:
    scratch = pathlib.Path(td)
    root = scratch / "legacy"
    setup(root)
    check("fixture: starts as V5", cache_version(root) == 5)
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("legacy V5: accepted via legacy digest", validation(out.stderr) == "full-digest", out.stderr)
    check("legacy V5: correct output", (root / "public/p/1.html").read_text() == "V:T1|body1")
    check("legacy V5: first reuse upgrades to V6", cache_version(root) == 6)
    cached = (root / ".nift/public/tracked-cache.bin").read_bytes()
    check("V6 upgrade: base source hash preserved", struct.unpack_from("<Q", cached, 24)[0] != 0)
    check("V6 upgrade: tracking index created", (root / ".nift/public/tracking-index.bin").is_file())
    time.sleep(2.2)
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("V6: legacy witness digest rejected, revalidated", validation(out.stderr) == "full-digest", out.stderr)
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("V6: settled cache fast path", validation(out.stderr) == "metadata-fast-path", out.stderr)
    check("V6: fast path keeps V6", cache_version(root) == 6)
    out = run(root, "build", "--all", env={"NIFT_TRACKED_STATS": "1"})
    check("V6: full open uses cache", cache_version(root) == 6, out.stderr)
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1", "NIFT_TRACKED_FULL_VALIDATE": "1"})
    check("V6: forced full validation", validation(out.stderr) == "full-digest", out.stderr)
    check("V6: forced output", (root / "public/p/1.html").read_text() == "V:T1|body1")
    cache = root / ".nift/public/tracked-cache.bin"
    raw = bytearray(cache.read_bytes())
    struct.pack_into("<q", raw, 64, struct.unpack_from("<q", raw, 64)[0] ^ 1)
    cache.write_bytes(bytes(raw))
    out = run(root, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("V6: header stamp mismatch rejected",
          validation(out.stderr) != "metadata-fast-path" and (root / "public/p/1.html").read_text() == "V:T1|body1", out.stderr)
    corrupt = scratch / "corrupt"
    setup(corrupt)
    ccache = corrupt / ".nift/public/tracked-cache.bin"
    raw = bytearray(ccache.read_bytes())
    raw[200] ^= 0x5a
    ccache.write_bytes(bytes(raw))
    out = run(corrupt, "build", "p/1", env={"NIFT_TRACKED_STATS": "1"})
    check("legacy V5: corrupt legacy checksum rejected",
          validation(out.stderr) != "metadata-fast-path" and (corrupt / "public/p/1.html").read_text() == "V:T1|body1", out.stderr)
    run(corrupt, "build", "--all")
    check("legacy V5: corrupt cache repaired as V6", cache_version(corrupt) == 6)
    # Upgraded projects retain lightweight tracking and overlay mutations.
    run(root, "track", "p/extra", "Extra", "templates/template.html")
    check("V6 upgrade: track creates overlay", (root / ".nift/public/tracked-overlay.bin").is_file())
    run(root, "build", "p/extra")
    check("V6 upgrade: added page builds", (root / "public/p/extra.html").read_text() == "V:Extra|")
print(f"PASS v422 tracked-cache V5 compatibility ({CHECKS} checks)")
