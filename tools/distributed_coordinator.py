#!/usr/bin/env python3
"""Reference self-hosted Nift distributed coordinator (v4.26).

The coordinator brokers task jobs between Nift clients and workers, enforces
per-project token scopes, assigns lease-based jobs with fencing, and stores
content-addressed task output artifacts. It deliberately does not execute
project code itself; workers must be trusted hosts (use containers/VMs for
untrusted workloads).

Protocol (JSON over HTTP/HTTPS):
  POST /v1/projects/{project}/jobs                 submit/deduplicate job
  GET  /v1/projects/{project}/jobs/{id}            job status/result
  POST /v1/workers/register                        worker registration
  POST /v1/workers/{id}/poll                       poll/lease a job
  POST /v1/projects/{project}/jobs/{id}/complete   complete a leased job
  GET  /v1/workers                                 worker inventory
  GET/PUT /v1/projects/{project}/artifacts/{sha}   content-addressed artifacts
"""
from __future__ import annotations

import argparse
import fnmatch
import hashlib
import heapq
import hmac
import json
import os
import re
import ssl
import sys
import threading
import time
import uuid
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


NS_RE = re.compile(r"^[A-Za-z0-9._-]{1,128}$")
SHA_RE = re.compile(r"^[0-9a-f]{64}$")
JOB_RE = re.compile(r"^/v1/projects/([^/]+)/jobs(?:/([0-9a-f-]+)(/complete)?)?$")
ART_RE = re.compile(r"^/v1/projects/([^/]+)/artifacts/([0-9a-f]{64})$")
WORKER_RE = re.compile(r"^/v1/workers(?:/([A-Za-z0-9._-]+))?(/poll)?$")
MAX_JSON = 16 * 1024 * 1024


class Coordinator:
    def __init__(self, root: Path, tokens: dict[str, list[tuple[str, tuple[str, ...]]]],
                 lease_seconds: float = 60.0, max_artifact_bytes: int = 256 * 1024 * 1024):
        self.root = root
        self.tokens = tokens
        self.lease_seconds = lease_seconds
        self.max_artifact_bytes = max_artifact_bytes
        self.lock = threading.Lock()
        self.jobs: dict[str, dict] = {}
        self.jobs_by_key: dict[tuple[str, str, str], str] = {}
        self.pending_jobs: set[str] = set()
        self.lease_heap: list[tuple[float, str]] = []
        self.workers: dict[str, dict] = {}
        root.mkdir(parents=True, exist_ok=True)
        self.state_path = root / "coordinator-state.json"
        self.load_state()

    def load_state(self) -> None:
        try:
            raw = self.state_path.read_text()
            data = json.loads(raw)
        except FileNotFoundError:
            return
        except Exception:
            return
        if not isinstance(data, dict):
            return
        jobs = data.get("jobs", {})
        if isinstance(jobs, dict):
            for job_id, record in jobs.items():
                if not isinstance(record, dict) or not isinstance(record.get("project"), str):
                    continue
                if record.get("status") == "running":
                    record["status"] = "pending"
                    record["worker"] = None
                    record["lease"] = None
                    record["lease_expires"] = 0
                    record["attempts"] = int(record.get("attempts", 0)) + 1
                self.jobs[str(job_id)] = record
                if record.get("status") == "pending":
                    self.pending_jobs.add(str(job_id))
                if isinstance(record.get("key"), str):
                    self.jobs_by_key[(record["project"], record["key"],
                                      str(record.get("sourceRevision", "")))] = str(job_id)
        workers = data.get("workers", {})
        if isinstance(workers, dict):
            for worker_id, worker in workers.items():
                if isinstance(worker, dict) and isinstance(worker.get("token_hash"), str):
                    worker["heartbeat"] = 0
                    self.workers[str(worker_id)] = worker

    def save_state(self) -> None:
        try:
            payload = json.dumps({"jobs": self.jobs, "workers": self.workers})
            temp = self.state_path.with_suffix(".tmp")
            fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(fd, "w") as handle:
                handle.write(payload)
                handle.flush()
                os.fsync(handle.fileno())
            os.replace(temp, self.state_path)
        except Exception:
            pass

    def authorized(self, token: str | None, need: set[str], project: str | None = None) -> bool:
        if not self.tokens:
            return True
        if not token:
            return False
        for role, namespaces in self.tokens.get(token, []):
            if role == "rw":
                capabilities = {"submit", "worker", "read", "write"}
            elif role == "client":
                capabilities = {"submit", "read", "write"}
            elif role == "worker":
                capabilities = {"worker", "read", "write"}
            elif role == "ro":
                capabilities = {"read"}
            else:
                continue
            if not need.issubset(capabilities):
                continue
            if project is None:
                return True
            for pattern in namespaces:
                if pattern == "*" or fnmatch.fnmatchcase(project, pattern):
                    return True
        return False

    def token_hash(self, token: str | None) -> str:
        return hashlib.sha256((token or "").encode()).hexdigest()

    def project_allowed(self, token: str | None, need: str, project: str) -> bool:
        if not self.tokens:
            return True
        if not token:
            return False
        for role, namespaces in self.tokens.get(token, []):
            if role == "rw":
                capabilities = {"submit", "worker", "read", "write"}
            elif role == "client":
                capabilities = {"submit", "read", "write"}
            elif role == "worker":
                capabilities = {"worker", "read", "write"}
            elif role == "ro":
                capabilities = {"read"}
            else:
                continue
            if need not in capabilities:
                continue
            for pattern in namespaces:
                if pattern == "*" or fnmatch.fnmatchcase(project, pattern):
                    return True
        return False

    def expire_leases(self, now: float) -> None:
        while self.lease_heap and self.lease_heap[0][0] <= now:
            expiry, job_id = heapq.heappop(self.lease_heap)
            job = self.jobs.get(job_id)
            if not job or job.get("status") != "running":
                continue
            if float(job.get("lease_expires", 0)) != float(expiry):
                continue
            attempts = job.get("attempts", 0) + 1
            job["attempts"] = attempts
            job["worker"] = None
            job["lease"] = None
            job["lease_expires"] = 0
            max_attempts = max(1, int(job.get("maxAttempts", 3)))
            if attempts >= max_attempts:
                job["status"] = "failed"
                job["finished"] = now
                job["exitCode"] = 1
                job["error"] = "job lease expired after maximum attempts"
            else:
                job["status"] = "pending"
                self.pending_jobs.add(job_id)

    def artifact_path(self, project: str, sha: str) -> Path:
        return self.root / "projects" / project / "artifacts" / sha[:2] / sha


def make_handler(coord: Coordinator, verbose: bool = False):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        server_version = "NiftCoordinator/1.0"

        def log_message(self, fmt, *args):
            if verbose:
                sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))

        def token(self):
            auth = self.headers.get("Authorization", "")
            return auth[7:].strip() if auth.startswith("Bearer ") else None

        def send_json(self, status: int, payload: dict):
            body = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def read_json(self):
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                raise ValueError("invalid content length")
            if length < 0 or length > MAX_JSON:
                raise ValueError("payload too large")
            raw = self.rfile.read(length) if length else b"{}"
            data = json.loads(raw.decode() or "{}")
            if not isinstance(data, dict):
                raise ValueError("JSON body must be an object")
            return data

        def do_GET(self):
            token = self.token()
            path = self.path.split("?", 1)[0]
            art = ART_RE.match(path)
            if art:
                project, sha = art.groups()
                if not NS_RE.match(project):
                    self.send_json(400, {"error": "invalid project"})
                    return
                if not coord.authorized(token, {"read"}, project):
                    self.send_json(403, {"error": "forbidden"})
                    return
                fp = coord.artifact_path(project, sha)
                if not fp.is_file():
                    self.send_json(404, {"error": "artifact missing"})
                    return
                size = fp.stat().st_size
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(size))
                self.end_headers()
                with open(fp, "rb") as handle:
                    while True:
                        chunk = handle.read(1024 * 1024)
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                return
            job = JOB_RE.match(path)
            if job and job.group(2) and not job.group(3):
                project, job_id, _ = job.groups()
                if not coord.authorized(token, {"submit", "read"}, project):
                    self.send_json(403, {"error": "forbidden"})
                    return
                now = time.time()
                with coord.lock:
                    coord.expire_leases(now)
                    record = coord.jobs.get(job_id)
                    if not record or record["project"] != project:
                        self.send_json(404, {"error": "job not found"})
                        return
                    self.send_json(200, record)
                return
            workers = WORKER_RE.match(path)
            if workers and workers.group(1) is None:
                if not coord.authorized(token, {"read", "submit"}):
                    self.send_json(403, {"error": "forbidden"})
                    return
                now = time.time()
                caller_namespaces = []
                for _role, patterns in coord.tokens.get(token, []):
                    for pattern in patterns:
                        if pattern not in caller_namespaces:
                            caller_namespaces.append(pattern)
                with coord.lock:
                    coord.expire_leases(now)
                    items = []
                    for worker in coord.workers.values():
                        if coord.tokens:
                            if worker.get("token_hash") != coord.token_hash(token):
                                visible = False
                                for cp in caller_namespaces:
                                    if cp == "*":
                                        visible = True
                                        break
                                    for wp in worker.get("namespaces", []):
                                        if wp == "*" or cp == wp or fnmatch.fnmatchcase(wp, cp) or \
                                           fnmatch.fnmatchcase(cp, wp):
                                            visible = True
                                            break
                                    if visible:
                                        break
                                if not visible:
                                    continue
                        item = {k: v for k, v in worker.items() if k != "token_hash"}
                        item["online"] = now - worker.get("heartbeat", 0) <= max(10.0, coord.lease_seconds)
                        items.append(item)
                    self.send_json(200, {"workers": items})
                return
            self.send_json(404, {"error": "not found"})

        def do_PUT(self):
            token = self.token()
            path = self.path.split("?", 1)[0]
            art = ART_RE.match(path)
            if not art:
                self.send_json(404, {"error": "not found"})
                return
            project, sha = art.groups()
            if not NS_RE.match(project) or not coord.authorized(token, {"write"}, project):
                self.send_json(403, {"error": "forbidden"})
                return
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self.send_json(400, {"error": "invalid content length"})
                return
            if length < 0 or length > coord.max_artifact_bytes:
                self.send_json(413, {"error": "artifact too large"})
                return
            tmp_dir = coord.root / "tmp"
            tmp_dir.mkdir(parents=True, exist_ok=True)
            import tempfile
            fd, temp_name = tempfile.mkstemp(prefix="artifact-", dir=tmp_dir)
            temp = Path(temp_name)
            try:
                remaining = length
                hasher = hashlib.sha256()
                with os.fdopen(fd, "wb") as out:
                    while remaining > 0:
                        chunk = self.rfile.read(min(1024 * 1024, remaining))
                        if not chunk:
                            raise ValueError("truncated artifact upload")
                        remaining -= len(chunk)
                        hasher.update(chunk)
                        out.write(chunk)
                    out.flush()
                    os.fsync(out.fileno())
                if hasher.hexdigest() != sha:
                    self.send_json(400, {"error": "artifact digest mismatch"})
                    return
                destination = coord.artifact_path(project, sha)
                destination.parent.mkdir(parents=True, exist_ok=True)
                if not destination.is_file():
                    os.replace(temp, destination)
                self.send_json(201, {"sha256": sha})
            except ValueError as exc:
                self.send_json(400, {"error": str(exc)})
            finally:
                try:
                    temp.unlink()
                except FileNotFoundError:
                    pass

        def do_POST(self):
            token = self.token()
            path = self.path.split("?", 1)[0]
            try:
                body = self.read_json()
            except Exception as exc:
                self.send_json(400, {"error": str(exc)})
                return
            now = time.time()
            # Job submit
            match = JOB_RE.match(path)
            if match and match.group(2) is None:
                project = match.group(1)
                if not NS_RE.match(project) or not coord.authorized(token, {"submit"}, project):
                    self.send_json(403, {"error": "forbidden"})
                    return
                for key in ("key", "task", "command"):
                    if not isinstance(body.get(key), str) or not body[key]:
                        self.send_json(400, {"error": f"{key} is required"})
                        return
                source_revision = body.get("sourceRevision", "")
                if not isinstance(source_revision, str):
                    self.send_json(400, {"error": "sourceRevision must be a string"})
                    return
                source_artifact = body.get("sourceArtifact", "")
                if not isinstance(source_artifact, str) or (source_artifact and not SHA_RE.match(source_artifact)):
                    self.send_json(400, {"error": "invalid sourceArtifact"})
                    return
                capabilities = body.get("capabilities", [])
                if not isinstance(capabilities, list) or not all(isinstance(x, str) and x for x in capabilities):
                    self.send_json(400, {"error": "capabilities must be an array of strings"})
                    return
                named_resources = body.get("namedResources", {})
                if not isinstance(named_resources, dict):
                    self.send_json(400, {"error": "namedResources must be an object"})
                    return
                clean_named = {}
                for name, count in named_resources.items():
                    try:
                        value = int(count)
                    except Exception:
                        self.send_json(400, {"error": "namedResources values must be integers"})
                        return
                    if value < 0:
                        self.send_json(400, {"error": "namedResources values must be non-negative"})
                        return
                    clean_named[str(name)] = value
                with coord.lock:
                    coord.expire_leases(now)
                    existing = coord.jobs_by_key.get((project, body["key"], source_revision))
                    if existing:
                        self.send_json(200, coord.jobs[existing])
                        return
                    job_id = str(uuid.uuid4())
                    record = {
                        "id": job_id, "project": project, "key": body["key"],
                        "task": body["task"], "command": body["command"],
                        "cwd": body.get("cwd", ""),
                        "platform": body.get("platform", ""),
                        "env": body.get("env", {}),
                        "envMode": body.get("envMode", "inherit"),
                        "outputs": body.get("outputs", []),
                        "minCpus": max(1, int(body.get("minCpus", 1))),
                        "minMemoryMb": max(0.0, float(body.get("minMemoryMb", 0.0))),
                        "namedResources": clean_named,
                        "capabilities": capabilities,
                        "priority": int(body.get("priority", 0)),
                        "criticalPath": int(body.get("criticalPath", 0)),
                        "maxAttempts": max(1, int(body.get("maxAttempts", 3))),
                        "sourceRevision": source_revision,
                        "sourceArtifact": source_artifact,
                        "sourceSize": int(body.get("sourceSize", 0)),
                        "timeoutSeconds": int(body.get("timeoutSeconds", 300)),
                        "status": "pending", "worker": None, "lease": None,
                        "lease_expires": 0, "attempts": 0,
                        "submitted": now, "finished": None,
                        "exitCode": None, "stdout": "", "stderr": "",
                        "resultOutputs": [], "error": "",
                    }
                    coord.jobs[job_id] = record
                    coord.jobs_by_key[(project, body["key"], source_revision)] = job_id
                    coord.pending_jobs.add(job_id)
                    coord.save_state()
                    self.send_json(201, record)
                return
            # Job completion
            if match and match.group(2) and match.group(3):
                project, job_id, _ = match.groups()
                if not coord.authorized(token, {"worker"}, project):
                    self.send_json(403, {"error": "forbidden"})
                    return
                with coord.lock:
                    coord.expire_leases(now)
                    record = coord.jobs.get(job_id)
                    if not record or record["project"] != project:
                        self.send_json(404, {"error": "job not found"})
                        return
                    worker = coord.workers.get(str(body.get("worker", "")))
                    if worker is None or worker.get("token_hash") != coord.token_hash(token):
                        self.send_json(403, {"error": "worker identity not authorised for this token"})
                        return
                    requested_exit = int(body.get("exitCode", 1))
                    if record["status"] in ("done", "failed"):
                        if record.get("lease") == body.get("lease") and \
                           record.get("worker") == body.get("worker") and \
                           record.get("exitCode") == requested_exit:
                            self.send_json(200, {"ok": True, "status": record["status"],
                                                 "idempotent": True})
                            return
                        self.send_json(409, {"error": "stale or invalid lease"})
                        return
                    if record["status"] != "running" or record.get("lease") != body.get("lease") or \
                       record.get("worker") != body.get("worker"):
                        self.send_json(409, {"error": "stale or invalid lease"})
                        return
                    record["status"] = "done" if requested_exit == 0 else "failed"
                    record["exitCode"] = requested_exit
                    record["stdout"] = str(body.get("stdout", ""))[:65536]
                    record["stderr"] = str(body.get("stderr", ""))[:65536]
                    record["resultOutputs"] = body.get("outputs", [])
                    record["finished"] = now
                    record["error"] = str(body.get("error", ""))
                    coord.pending_jobs.discard(job_id)
                    coord.save_state()
                    self.send_json(200, {"ok": True, "status": record["status"]})
                return
            # Worker register
            if path == "/v1/workers/register":
                if not coord.authorized(token, {"worker"}):
                    self.send_json(403, {"error": "forbidden"})
                    return
                worker_id = str(body.get("id", ""))
                if not re.match(r"^[A-Za-z0-9._-]{1,128}$", worker_id):
                    self.send_json(400, {"error": "invalid worker id"})
                    return
                with coord.lock:
                    existing_worker = coord.workers.get(worker_id)
                    if existing_worker is not None and \
                       existing_worker.get("token_hash") != coord.token_hash(token):
                        self.send_json(403, {"error": "worker identity belongs to another credential"})
                        return
                    namespaces = []
                    for _role, patterns in coord.tokens.get(token, []):
                        for pattern in patterns:
                            if pattern not in namespaces:
                                namespaces.append(pattern)
                    coord.workers[worker_id] = {
                        "id": worker_id, "platform": str(body.get("platform", "")),
                        "cpus": int(body.get("cpus", 1)), "memoryMb": int(body.get("memoryMb", 0)),
                        "named": body.get("named", {}),
                        "capabilities": body.get("capabilities", []), "heartbeat": now,
                        "token_hash": coord.token_hash(token), "namespaces": namespaces,
                        "registered": coord.workers.get(worker_id, {}).get("registered", now),
                    }
                    coord.save_state()
                    public_worker = {k: v for k, v in coord.workers[worker_id].items()
                                     if k != "token_hash"}
                    self.send_json(200, {"worker": public_worker})
                return
            # Worker poll/lease
            worker_match = WORKER_RE.match(path)
            if worker_match and worker_match.group(1) and worker_match.group(2):
                worker_id = worker_match.group(1)
                if not coord.authorized(token, {"worker"}):
                    self.send_json(403, {"error": "forbidden"})
                    return
                with coord.lock:
                    coord.expire_leases(now)
                    worker = coord.workers.get(worker_id)
                    if worker is None or worker.get("token_hash") != coord.token_hash(token):
                        self.send_json(403, {"error": "worker identity not authorised for this token"})
                        return
                    worker["heartbeat"] = now
                    platform = str(body.get("platform", ""))
                    assignment = None
                    worker_caps = set(worker.get("capabilities", []) or [])
                    worker_named = worker.get("named", {}) or {}
                    candidates = sorted(
                        (coord.jobs[job_id] for job_id in coord.pending_jobs
                         if job_id in coord.jobs and
                         coord.jobs[job_id].get("status") == "pending"),
                        key=lambda r: (-int(r.get("priority", 0)),
                                       -int(r.get("criticalPath", 0)),
                                       float(r.get("submitted", 0)),
                                       str(r.get("id", ""))))
                    for record in candidates:
                        if not coord.project_allowed(token, "worker", record["project"]):
                            continue
                        if record.get("platform") and platform and record["platform"] != platform:
                            continue
                        if int(record.get("minCpus", 1)) > int(worker.get("cpus", 1)):
                            continue
                        needed_memory = float(record.get("minMemoryMb", 0.0))
                        worker_memory = float(worker.get("memoryMb", 0.0))
                        if needed_memory > 0 and worker_memory > 0 and needed_memory > worker_memory:
                            continue
                        required_caps = record.get("capabilities", []) or []
                        if any(capability not in worker_caps for capability in required_caps):
                            continue
                        needed_named = record.get("namedResources", {}) or {}
                        if any(int(amount) > int(worker_named.get(name, 0))
                               for name, amount in needed_named.items()):
                            continue
                        record["status"] = "running"
                        record["worker"] = worker_id
                        record["lease"] = str(uuid.uuid4())
                        record["lease_expires"] = now + coord.lease_seconds
                        coord.pending_jobs.discard(str(record.get("id", "")))
                        heapq.heappush(coord.lease_heap,
                                       (float(record["lease_expires"]), str(record.get("id", ""))))
                        assignment = record
                        coord.save_state()
                        break
                    self.send_json(200, {"job": assignment, "leaseSeconds": coord.lease_seconds})
                return
            # Worker lease heartbeat/renewal
            heartbeat_match = re.match(r"^/v1/workers/([A-Za-z0-9._-]+)/heartbeat$", path)
            if heartbeat_match:
                worker_id = heartbeat_match.group(1)
                if not coord.authorized(token, {"worker"}):
                    self.send_json(403, {"error": "forbidden"})
                    return
                with coord.lock:
                    coord.expire_leases(now)
                    worker = coord.workers.get(worker_id)
                    if worker is None or worker.get("token_hash") != coord.token_hash(token):
                        self.send_json(403, {"error": "worker identity not authorised for this token"})
                        return
                    worker["heartbeat"] = now
                    project = str(body.get("project", ""))
                    job_id = str(body.get("job", ""))
                    lease = str(body.get("lease", ""))
                    record = coord.jobs.get(job_id)
                    if not record or record["project"] != project:
                        self.send_json(404, {"error": "job not found"})
                        return
                    if record["status"] != "running" or record.get("worker") != worker_id or \
                       record.get("lease") != lease:
                        self.send_json(409, {"error": "stale or invalid lease"})
                        return
                    if not coord.project_allowed(token, "worker", project):
                        self.send_json(403, {"error": "forbidden"})
                        return
                    record["lease_expires"] = now + coord.lease_seconds
                    heapq.heappush(coord.lease_heap,
                                   (float(record["lease_expires"]), str(record.get("id", job_id))))
                    self.send_json(200, {"ok": True, "leaseExpires": record["lease_expires"]})
                return
            self.send_json(404, {"error": "not found"})

    return Handler


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8788)
    parser.add_argument("--root", required=True)
    parser.add_argument("--token", default=os.environ.get("NIFT_COORDINATOR_TOKEN", ""))
    parser.add_argument("--submit-token", default="")
    parser.add_argument("--worker-token", default="")
    parser.add_argument("--grant", action="append", default=[],
                        help="TOKEN:ROLE:PROJECT[,PROJECT...] ROLE client/worker/rw/ro")
    parser.add_argument("--no-auth", action="store_true")
    parser.add_argument("--lease-seconds", type=float, default=60.0)
    parser.add_argument("--max-artifact-bytes", type=int, default=256 * 1024 * 1024)
    parser.add_argument("--cert", default="")
    parser.add_argument("--key", default="")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    tokens: dict[str, list[tuple[str, tuple[str, ...]]]] = {}
    def add(token: str, role: str, projects: tuple[str, ...]):
        tokens.setdefault(token, []).append((role, projects))
    if not args.no_auth:
        if args.token:
            add(args.token, "rw", ("*",))
        if args.submit_token:
            add(args.submit_token, "client", ("*",))
        if args.worker_token:
            add(args.worker_token, "worker", ("*",))
        for spec in args.grant:
            try:
                token, role, project_spec = spec.split(":", 2)
                if not token or role not in ("client", "worker", "rw", "ro"):
                    raise ValueError
                projects = tuple(x.strip() for x in project_spec.split(",") if x.strip())
                if not projects:
                    raise ValueError
            except ValueError:
                sys.stderr.write(f"error: invalid --grant {spec!r}; expected TOKEN:ROLE:PROJECT[,PROJECT...]\\n")
                return 2
            add(token, role, projects)
        if not tokens:
            sys.stderr.write("error: configure tokens or --no-auth\\n")
            return 2
    coord = Coordinator(Path(args.root), tokens, args.lease_seconds, args.max_artifact_bytes)
    server = LocalHTTPServer((args.host, args.port), make_handler(coord, args.verbose))
    if args.cert:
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
