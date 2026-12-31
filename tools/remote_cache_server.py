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
import hashlib
import json
import os
import re
import ssl
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

NAMESPACE_RE = re.compile(r"^[A-Za-z0-9._-]{1,128}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
PATH_RE = re.compile(r"^/v1/([^/]+)/(entries|objects)/([0-9a-f]{64})$")
MAX_JSON_BYTES = 64 * 1024 * 1024


class Store:
    def __init__(self, root: Path, max_object_bytes: int, read_only: bool,
                 tokens: dict[str, str]):
        self.root = root
        self.max_object_bytes = max_object_bytes
        self.read_only = read_only
        self.tokens = tokens
        self.lock = threading.Lock()
        self.root.mkdir(parents=True, exist_ok=True)

    def namespace_dir(self, ns: str) -> Path:
        return self.root / "v1" / ns

    def object_path(self, ns: str, sha: str) -> Path:
        return self.namespace_dir(ns) / "objects" / sha[:2] / sha

    def entry_path(self, ns: str, key: str) -> Path:
        return self.namespace_dir(ns) / "entries" / key[:2] / (key + ".json")

    def authorized(self, token: str | None, need_write: bool) -> bool:
        if not self.tokens:
            return True
        if not token:
            return False
        role = self.tokens.get(token)
        if role is None:
            return False
        if role == "rw":
            return True
        return role == "ro" and not need_write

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
        protocol_version = "HTTP/1.0"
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
            if not match:
                return None
            ns, kind, ident = match.groups()
            if not NAMESPACE_RE.match(ns):
                return None
            return ns, kind, ident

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

        def do_PUT(self):
            parsed = self.parse_path()
            if not parsed:
                self.send_json(400, {"error": "invalid path"})
                return
            ns, kind, ident = parsed
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self.send_json(400, {"error": "invalid content length"})
                return
            limit = store.max_object_bytes if kind == "objects" else MAX_JSON_BYTES
            if length < 0 or length > limit:
                self.send_json(413, {"error": "payload too large"})
                return
            if not store.authorized(self.bearer_token(), need_write=True):
                self.drain(length)
                self.send_json(403, {"error": "forbidden"})
                return
            if store.read_only:
                self.drain(length)
                self.send_json(403, {"error": "cache is read-only"})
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
            if not store.authorized(self.bearer_token(), need_write=False):
                self.send_json(403, {"error": "forbidden"})
                return
            ns, kind, ident = parsed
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
    parser.add_argument("--no-auth", action="store_true")
    parser.add_argument("--read-only", action="store_true")
    parser.add_argument("--max-artifact-bytes", type=int, default=256 * 1024 * 1024)
    parser.add_argument("--cert", default="")
    parser.add_argument("--key", default="")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    tokens: dict[str, str] = {}
    if not args.no_auth:
        if args.token:
            tokens[args.token] = "rw"
        if args.read_token:
            tokens[args.read_token] = "ro"
        if args.write_token:
            tokens[args.write_token] = "rw"
        if not tokens:
            sys.stderr.write("error: configure --token/--read-token/--write-token or --no-auth\n")
            return 2
    store = Store(Path(args.root), args.max_artifact_bytes, args.read_only, tokens)
    server = ThreadingHTTPServer((args.host, args.port), make_handler(store, args.verbose))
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
