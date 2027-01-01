#!/usr/bin/env python3
"""Reference self-hosted Nift v4.26 remote task cache service.

Protocol (v1):
  GET/HEAD /v1/{namespace}/objects/{sha256}
  PUT      /v1/{namespace}/objects/{sha256}
  GET/PUT  /v1/{namespace}/entries/{key}

Objects and manifests are stored under --root. Objects are verified on upload
and are immutable. Manifests are published only after their referenced objects
exist, and a conflicting valid-looking manifest under an existing immutable key
is rejected with HTTP 409 instead of silently overwritten.

This service is intentionally small and dependency-free so it can be used for
integration tests, a local team cache, or as a reference for other
implementations. Put it behind TLS (--cert/--key or a reverse proxy) for
untrusted networks and supply credentials outside committed configuration.
"""
from __future__ import annotations

import argparse
import fnmatch
import hashlib
import hmac
import json
import struct
import os
import re
import ssl
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import socketserver
from pathlib import Path

class LocalHTTPServer(ThreadingHTTPServer):
    """Avoid HTTPServer.server_bind()'s getfqdn() reverse-DNS stall on macOS."""
    def server_bind(self):
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = host
        self.server_port = port


NAMESPACE_RE = re.compile(r"^[A-Za-z0-9._-]{1,128}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
PATH_RE = re.compile(r"^/v1/([^/]+)/(entries|objects)/([0-9a-f]{64})$")
COLLECTION_RE = re.compile(r"^/v1/([^/]+)/(objects)/(query|pack)$")
MAX_JSON_BYTES = 64 * 1024 * 1024


class Store:
    def __init__(self, root: Path, max_object_bytes: int, read_only: bool,
                 tokens: dict[str, list[tuple[str, tuple[str, ...]]]],
                 signing_key: bytes | None = None, require_signature: bool = False,
                 max_pack_bytes: int = 512 * 1024 * 1024):
        self.root = root
        self.max_object_bytes = max_object_bytes
        self.max_pack_bytes = max_pack_bytes
        self.read_only = read_only
        self.tokens = tokens
        self.signing_key = signing_key
        self.require_signature = require_signature
        self.lock = threading.Lock()
        self.root.mkdir(parents=True, exist_ok=True)

    def namespace_dir(self, ns: str) -> Path:
        return self.root / "v1" / ns

    def object_path(self, ns: str, sha: str) -> Path:
        return self.namespace_dir(ns) / "objects" / sha[:2] / sha

    def entry_path(self, ns: str, key: str) -> Path:
        return self.namespace_dir(ns) / "entries" / key[:2] / (key + ".json")

    def authorized(self, token: str | None, need_write: bool, namespace: str) -> bool:
        if not self.tokens:
            return True
        if not token:
            return False
        grants = self.tokens.get(token)
        if not grants:
            return False
        for role, namespaces in grants:
            if role not in ("rw", "ro", "wo"):
                continue
            if need_write and role == "ro":
                continue
            if not need_write and role == "wo":
                continue
            for pattern in namespaces:
                if pattern == "*" or fnmatch.fnmatchcase(namespace, pattern):
                    return True
        return False

    def publish_atomic(self, destination: Path, source: Path) -> None:
        destination.parent.mkdir(parents=True, exist_ok=True)
        temp = destination.parent / f".tmp-{os.getpid()}-{threading.get_ident()}-{time.time_ns()}"
        try:
            with open(source, "rb") as src, open(temp, "wb") as dst:
                while True:
                    chunk = src.read(1024 * 1024)
                    if not chunk:
                        break
                    dst.write(chunk)
                dst.flush()
                os.fsync(dst.fileno())
            os.replace(temp, destination)
        finally:
            try:
                temp.unlink()
            except FileNotFoundError:
                pass


def signing_payload(manifest: dict) -> bytes:
    out = bytearray()
    def field(value: str):
        raw = value.encode()
        out.extend(struct.pack("<Q", len(raw)))
        out.extend(raw)
    field("nift-remote-manifest-signature-v1")
    field(str(manifest.get("schema", 0)))
    field(str(manifest.get("key", "")))
    field(str(manifest.get("task", "")))
    field(str(manifest.get("platform", "")))
    field(str(manifest.get("commandSha", "")))
    field(str(manifest.get("configSha", "")))
    field(str(manifest.get("exitCode", 0)))
    field("1" if manifest.get("outputless") else "0")
    outputs = list(manifest.get("outputs", []))
    outputs.sort(key=lambda x: str(x.get("path", "")))
    field(str(len(outputs)))
    for item in outputs:
        field(str(item.get("path", "")))
        field(str(item.get("type", "")))
        field(str(item.get("size", 0)))
        field(str(item.get("sha256", "")))
        field(str(item.get("mode", 0)))
        field(str(item.get("link", "")))
        field("1" if item.get("linkDirectory", False) else "0")
    return bytes(out)


def verify_manifest_signature(manifest: dict, key: bytes | None, required: bool) -> None:
    signature = manifest.get("signature", "")
    algorithm = manifest.get("signatureAlg", "")
    if not signature:
        if required:
            raise ValueError("manifest signature is required")
        return
    if key is None:
        if required:
            raise ValueError("server signing key is not configured")
        return
    if algorithm != "hmac-sha256":
        raise ValueError("unsupported manifest signature algorithm")
    expected = hmac.new(key, signing_payload(manifest), hashlib.sha256).hexdigest()
    if not hmac.compare_digest(expected, str(signature)):
        raise ValueError("manifest signature verification failed")


def canonical_manifest_semantics(manifest: dict) -> dict:
    outputs = []
    for item in manifest.get("outputs", []):
        if not isinstance(item, dict):
            raise ValueError("invalid output entry")
        outputs.append({
            "path": item.get("path"),
            "type": item.get("type"),
            "size": item.get("size"),
            "sha256": item.get("sha256"),
            "mode": item.get("mode"),
            "link": item.get("link"),
            "linkDirectory": item.get("linkDirectory", False),
        })
    outputs.sort(key=lambda x: str(x.get("path")))
    return {
        "schema": manifest.get("schema"),
        "key": manifest.get("key"),
        "task": manifest.get("task"),
        "platform": manifest.get("platform"),
        "commandSha": manifest.get("commandSha"),
        "configSha": manifest.get("configSha"),
        "exitCode": manifest.get("exitCode"),
        "outputless": manifest.get("outputless"),
        "outputs": outputs,
    }


def validate_manifest(manifest: dict, ns: str, key: str, store: Store) -> None:
    if not isinstance(manifest, dict):
        raise ValueError("manifest must be an object")
    if manifest.get("schema") != 1:
        raise ValueError("unsupported manifest schema")
    if manifest.get("key") != key:
        raise ValueError("manifest key mismatch")
    if not isinstance(manifest.get("task"), str) or not manifest["task"]:
        raise ValueError("manifest task missing")
    for required in ("platform", "commandSha", "configSha"):
        if not isinstance(manifest.get(required), str) or not manifest[required]:
            raise ValueError(f"manifest {required} missing")
    if manifest.get("exitCode") != 0:
        raise ValueError("manifest is not a successful result")
    if not isinstance(manifest.get("outputless"), bool):
        raise ValueError("manifest outputless flag invalid")
    outputs = manifest.get("outputs")
    if not isinstance(outputs, list) or manifest["outputless"] != (len(outputs) == 0):
        raise ValueError("manifest outputs/outputless mismatch")
    seen = set()
    for item in outputs:
        if not isinstance(item, dict):
            raise ValueError("invalid output entry")
        path = item.get("path")
        if not isinstance(path, str) or not path or path.startswith("/") or "\\" in path:
            raise ValueError("unsafe output path")
        parts = path.split("/")
        if any(p in ("", ".", "..") for p in parts):
            raise ValueError("unsafe output path")
        if parts[0] in (".nift", ".git"):
            raise ValueError("unsafe output path")
        if path in seen:
            raise ValueError("duplicate output path")
        seen.add(path)
        kind = item.get("type")
        if kind == "file":
            sha = item.get("sha256")
            if not isinstance(sha, str) or not HEX64_RE.match(sha):
                raise ValueError("invalid output digest")
            if not store.object_path(ns, sha).is_file():
                raise ValueError(f"manifest references missing object {sha}")
        elif kind == "symlink":
            link = item.get("link")
            if not isinstance(link, str) or not link or "\x00" in link:
                raise ValueError("invalid symlink target")
        elif kind != "directory":
            raise ValueError("unknown output type")


def make_handler(store: Store, verbose: bool = False):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        server_version = "NiftRemoteCache/1.0"

        def log_message(self, fmt, *args):
            if verbose:
                sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))

        def send_json(self, status: int, payload: dict):
            body = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def send_empty(self, status: int):
            self.send_response(status)
            self.send_header("Content-Length", "0")
            self.end_headers()

        def bearer_token(self):
            auth = self.headers.get("Authorization", "")
            if auth.startswith("Bearer "):
                return auth[7:].strip()
            return None

        def parse_path(self):
            path = self.path.split("?", 1)[0]
            match = PATH_RE.match(path)
            if match:
                ns, kind, ident = match.groups()
                if not NAMESPACE_RE.match(ns):
                    return None
                return ns, kind, ident
            collection = COLLECTION_RE.match(path)
            if collection:
                ns, kind, action = collection.groups()
                if not NAMESPACE_RE.match(ns):
                    return None
                return ns, kind, action
            return None

        def do_HEAD(self):
            self.handle_request(head=True)

        def do_GET(self):
            self.handle_request(head=False)

        def drain(self, length: int):
            remaining = length
            while remaining > 0:
                chunk = self.rfile.read(min(256 * 1024, remaining))
                if not chunk:
                    break
                remaining -= len(chunk)

        def do_POST(self):
            parsed = self.parse_path()
            if not parsed:
                self.close_connection = True
                self.send_json(400, {"error": "invalid path"})
                return
            ns, kind, action = parsed
            if kind != "objects" or action not in ("query", "pack"):
                self.send_json(404, {"error": "not found"})
                return
            if not store.authorized(self.bearer_token(), need_write=False, namespace=ns):
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                    if 0 <= length <= MAX_JSON_BYTES:
                        self.drain(length)
                except Exception:
                    pass
                self.send_json(403, {"error": "forbidden"})
                return
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self.send_json(400, {"error": "invalid content length"})
                return
            if length < 0 or length > MAX_JSON_BYTES:
                self.close_connection = True
                self.send_json(413, {"error": "payload too large"})
                return
            raw = self.rfile.read(length)
            try:
                request = json.loads(raw.decode() or "{}")
                digests = request.get("digests")
                if not isinstance(digests, list) or len(digests) > 10000:
                    raise ValueError("digests must be an array of at most 10000 entries")
                for digest in digests:
                    if not isinstance(digest, str) or not HEX64_RE.match(digest):
                        raise ValueError("invalid digest in collection request")
            except Exception as exc:
                self.send_json(400, {"error": str(exc)})
                return
            if action == "query":
                exists = [d for d in digests if store.object_path(ns, d).is_file()]
                present = set(exists)
                missing = [d for d in digests if d not in present]
                self.send_json(200, {"exists": exists, "missing": missing})
                return
            # pack: stream length-delimited records in request order. Missing
            # objects are reported explicitly so clients can recover/fallback.
            self.send_response(200)
            self.send_header("Content-Type", "application/x-nift-object-pack")
            self.send_header("Connection", "close")
            self.close_connection = True
            self.end_headers()
            try:
                buffer = bytearray()
                for digest in digests:
                    path = store.object_path(ns, digest)
                    try:
                        size = path.stat().st_size
                    except FileNotFoundError:
                        buffer.extend(f"missing {digest}\n".encode())
                        continue
                    buffer.extend(f"sha256 {digest} {size}\n".encode())
                    with open(path, "rb") as handle:
                        data = handle.read()
                    buffer.extend(data)
                    if len(buffer) >= 1024 * 1024:
                        self.wfile.write(buffer)
                        buffer.clear()
                if buffer:
                    self.wfile.write(buffer)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_PUT(self):
            parsed = self.parse_path()
            if not parsed:
                self.close_connection = True
                self.send_json(400, {"error": "invalid path"})
                return
            ns, kind, ident = parsed
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self.send_json(400, {"error": "invalid content length"})
                return
            is_pack = kind == "objects" and ident == "pack"
            limit = store.max_pack_bytes if is_pack else (store.max_object_bytes if kind == "objects" else MAX_JSON_BYTES)
            if length < 0 or length > limit:
                self.close_connection = True
                self.send_json(413, {"error": "payload too large"})
                return
            if not store.authorized(self.bearer_token(), need_write=True, namespace=ns):
                self.drain(length)
                self.send_json(403, {"error": "forbidden"})
                return
            if store.read_only:
                self.drain(length)
                self.send_json(403, {"error": "cache is read-only"})
                return
            if is_pack:
                tmp_dir = store.root / "tmp"
                tmp_dir.mkdir(parents=True, exist_ok=True)
                fd, pack_name = tempfile.mkstemp(prefix="pack-", dir=tmp_dir)
                pack_path = Path(pack_name)
                try:
                    remaining = length
                    with os.fdopen(fd, "wb") as out:
                        while remaining > 0:
                            chunk = self.rfile.read(min(1024 * 1024, remaining))
                            if not chunk:
                                raise ValueError("truncated pack upload")
                            remaining -= len(chunk)
                            out.write(chunk)
                    uploaded = 0
                    with open(pack_path, "rb") as pack_in:
                        while True:
                            header = pack_in.readline(256)
                            if not header:
                                break
                            line = header.decode().strip()
                            if not line:
                                continue
                            parts = line.split()
                            if len(parts) != 3 or parts[0] != "sha256" or not HEX64_RE.match(parts[1]):
                                raise ValueError("invalid pack object header")
                            digest = parts[1]
                            try:
                                size = int(parts[2])
                            except ValueError:
                                raise ValueError("invalid pack object size")
                            if size < 0 or size > store.max_object_bytes:
                                raise ValueError("pack object too large")
                            destination = store.object_path(ns, digest)
                            destination.parent.mkdir(parents=True, exist_ok=True)
                            obj_path = destination.parent / (
                                f".pack-{os.getpid()}-{threading.get_ident()}-{time.time_ns()}")
                            try:
                                hasher = hashlib.sha256()
                                remaining_obj = size
                                with open(obj_path, "wb") as obj_out:
                                    while remaining_obj > 0:
                                        chunk = pack_in.read(min(1024 * 1024, remaining_obj))
                                        if not chunk:
                                            raise ValueError("truncated pack object")
                                        remaining_obj -= len(chunk)
                                        hasher.update(chunk)
                                        obj_out.write(chunk)
                                if hasher.hexdigest() != digest:
                                    raise ValueError("pack object digest mismatch")
                                os.replace(obj_path, destination)
                                uploaded += 1
                            finally:
                                try:
                                    obj_path.unlink()
                                except FileNotFoundError:
                                    pass
                    self.send_json(200, {"uploaded": uploaded})
                except ValueError as exc:
                    self.send_json(400, {"error": str(exc)})
                finally:
                    try:
                        pack_path.unlink()
                    except FileNotFoundError:
                        pass
                return
            tmp_dir = store.root / "tmp"
            tmp_dir.mkdir(parents=True, exist_ok=True)
            fd, temp_name = tempfile.mkstemp(prefix="upload-", dir=tmp_dir)
            temp_path = Path(temp_name)
            try:
                remaining = length
                hasher = hashlib.sha256()
                with os.fdopen(fd, "wb") as out:
                    while remaining > 0:
                        chunk = self.rfile.read(min(1024 * 1024, remaining))
                        if not chunk:
                            raise ValueError("truncated upload")
                        remaining -= len(chunk)
                        hasher.update(chunk)
                        out.write(chunk)
                    out.flush()
                    os.fsync(out.fileno())
                if kind == "objects":
                    actual = hasher.hexdigest()
                    if actual != ident:
                        self.send_json(400, {"error": "artifact digest mismatch"})
                        return
                    destination = store.object_path(ns, ident)
                    existed = destination.is_file()
                    # Always replace atomically after verifying the upload: this
                    # repairs a previously corrupted object while remaining
                    # idempotent for identical content-addressed uploads.
                    store.publish_atomic(destination, temp_path)
                    self.send_json(200 if existed else 201, {"sha256": ident})
                    return
                try:
                    manifest = json.loads(temp_path.read_text())
                except Exception:
                    self.send_json(400, {"error": "invalid manifest JSON"})
                    return
                try:
                    validate_manifest(manifest, ns, ident, store)
                    verify_manifest_signature(manifest, store.signing_key,
                                              store.require_signature)
                except ValueError as exc:
                    self.send_json(400, {"error": str(exc)})
                    return
                destination = store.entry_path(ns, ident)
                with store.lock:
                    if destination.is_file():
                        try:
                            existing = json.loads(destination.read_text())
                            same = (canonical_manifest_semantics(existing) ==
                                    canonical_manifest_semantics(manifest))
                        except Exception:
                            self.send_json(409, {"error": "existing manifest is corrupt"})
                            return
                        if not same:
                            self.send_json(409, {"error": "conflicting manifest exists"})
                            return
                        self.send_json(200, {"key": ident, "unchanged": True})
                        return
                    store.publish_atomic(destination, temp_path)
                self.send_json(201, {"key": ident})
            except ValueError as exc:
                self.send_json(400, {"error": str(exc)})
            finally:
                try:
                    temp_path.unlink()
                except FileNotFoundError:
                    pass

        def handle_request(self, head: bool):
            parsed = self.parse_path()
            if not parsed:
                self.send_json(400, {"error": "invalid path"})
                return
            ns, kind, ident = parsed
            if not store.authorized(self.bearer_token(), need_write=False, namespace=ns):
                self.send_json(403, {"error": "forbidden"})
                return
            if kind == "objects" and ident in ("query", "pack"):
                self.send_json(405, {"error": "use POST for collection endpoints"})
                return
            if kind == "objects":
                path = store.object_path(ns, ident)
                if not path.is_file():
                    self.send_empty(404)
                    return
                size = path.stat().st_size
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(size))
                self.end_headers()
                if not head:
                    with open(path, "rb") as f:
                        while True:
                            chunk = f.read(1024 * 1024)
                            if not chunk:
                                break
                            self.wfile.write(chunk)
                return
            path = store.entry_path(ns, ident)
            if not path.is_file():
                self.send_empty(404)
                return
            data = path.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            if not head:
                self.wfile.write(data)

    return Handler


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8787)
    parser.add_argument("--root", required=True)
    parser.add_argument("--token", default=os.environ.get("NIFT_REMOTE_CACHE_TOKEN", ""))
    parser.add_argument("--read-token", default="")
    parser.add_argument("--write-token", default="")
    parser.add_argument("--grant", action="append", default=[],
                        help="TOKEN:ROLE:NAMESPACE[,NAMESPACE...] (repeatable; ROLE ro/wo/rw; fnmatch namespace patterns)")
    parser.add_argument("--no-auth", action="store_true")
    parser.add_argument("--signing-key-env", default="")
    parser.add_argument("--require-signature", action="store_true")
    parser.add_argument("--read-only", action="store_true")
    parser.add_argument("--max-artifact-bytes", type=int, default=256 * 1024 * 1024)
    parser.add_argument("--max-pack-bytes", type=int, default=512 * 1024 * 1024)
    parser.add_argument("--cert", default="")
    parser.add_argument("--key", default="")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    tokens: dict[str, list[tuple[str, tuple[str, ...]]]] = {}
    def add_grant(token: str, role: str, namespaces: tuple[str, ...]):
        tokens.setdefault(token, []).append((role, namespaces))
    if not args.no_auth:
        if args.token:
            add_grant(args.token, "rw", ("*",))
        if args.read_token:
            add_grant(args.read_token, "ro", ("*",))
        if args.write_token:
            add_grant(args.write_token, "wo", ("*",))
        for spec in args.grant:
            try:
                token, role, ns_spec = spec.split(":", 2)
                if not token or role not in ("ro", "wo", "rw"):
                    raise ValueError
                namespaces = tuple(x.strip() for x in ns_spec.split(",") if x.strip())
                if not namespaces:
                    raise ValueError
            except ValueError:
                sys.stderr.write(f"error: invalid --grant {spec!r}; expected TOKEN:ROLE:NS[,NS...]\n")
                return 2
            add_grant(token, role, namespaces)
        if not tokens:
            sys.stderr.write("error: configure --token/--read-token/--write-token/--grant or --no-auth\n")
            return 2
    signing_key = None
    if args.signing_key_env:
        value = os.environ.get(args.signing_key_env)
        if value is None:
            sys.stderr.write(f"error: signing key environment variable {args.signing_key_env!r} is not set\n")
            return 2
        signing_key = value.encode()
    store = Store(Path(args.root), args.max_artifact_bytes, args.read_only, tokens,
                  signing_key=signing_key, require_signature=args.require_signature,
                  max_pack_bytes=args.max_pack_bytes)
    server = LocalHTTPServer((args.host, args.port), make_handler(store, args.verbose))
    if args.cert:
        if not args.key:
            sys.stderr.write("error: --cert requires --key\n")
            return 2
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(args.cert, args.key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
