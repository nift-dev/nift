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
try:
    import fcntl
except ImportError:
    fcntl = None
try:
    import msvcrt
except ImportError:
    msvcrt = None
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


class CoordinatorPersistenceError(RuntimeError):
    """Raised when durable coordinator state cannot be read or committed."""


class Coordinator:
    def __init__(self, root: Path, tokens: dict[str, list[tuple[str, tuple[str, ...]]]],
                 lease_seconds: float = 60.0, max_artifact_bytes: int = 256 * 1024 * 1024,
                 checkpoint_events: int = 10000, checkpoint_interval_seconds: float = 300.0,
                 clock=None, monotonic_clock=None):
        self.root = root
        self.tokens = tokens
        self.lease_seconds = lease_seconds
        self.max_artifact_bytes = max_artifact_bytes
        self.checkpoint_events = max(1, int(checkpoint_events))
        self.checkpoint_interval_seconds = max(0.0, float(checkpoint_interval_seconds))
        self.clock = clock if clock is not None else time.time
        self.monotonic_clock = monotonic_clock if monotonic_clock is not None else time.monotonic
        self._last_checkpoint_monotonic = self.monotonic()
        self._checkpoint_failures = 0
        self._checkpoint_retry_not_before = 0.0
        self.lock = threading.Lock()
        self.jobs: dict[str, dict] = {}
        self.jobs_by_key: dict[tuple[str, str, str], str] = {}
        self.pending_jobs: set[str] = set()
        self.pending_heaps: dict[str, list[tuple]] = {}
        self.running_jobs: set[str] = set()
        self.lease_heap: list[tuple[float, str]] = []
        self.workers: dict[str, dict] = {}
        self._journal_records = 0
        self._journal_seq = 0
        self._persistence_error: str | None = None
        root.mkdir(parents=True, exist_ok=True)
        self.state_path = root / "coordinator-state.json"
        self.journal_path = root / "coordinator-journal.jsonl"
        self._ownership_path = root / "coordinator.lock"
        self._ownership_fd: int | None = None
        try:
            self._acquire_ownership()
            self.load_state()
        except Exception:
            self.close()
            raise

    def _acquire_ownership(self) -> None:
        try:
            fd = os.open(self._ownership_path, os.O_RDWR | os.O_CREAT, 0o600)
        except OSError as exc:
            raise CoordinatorPersistenceError(
                f"cannot open coordinator ownership lock: {exc}") from exc
        try:
            if fcntl is not None:
                try:
                    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except OSError as exc:
                    raise CoordinatorPersistenceError(
                        "coordinator storage directory is already owned by another process") from exc
            elif msvcrt is not None:
                try:
                    os.lseek(fd, 0, os.SEEK_SET)
                    if os.fstat(fd).st_size == 0:
                        os.write(fd, b"0")
                        os.lseek(fd, 0, os.SEEK_SET)
                    msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
                except OSError as exc:
                    raise CoordinatorPersistenceError(
                        "coordinator storage directory is already owned by another process") from exc
            else:
                raise CoordinatorPersistenceError(
                    "no supported interprocess file locking mechanism is available")
            os.ftruncate(fd, 0)
            os.lseek(fd, 0, os.SEEK_SET)
            os.write(fd, (str(os.getpid()) + "\n").encode())
            try:
                os.fsync(fd)
            except OSError as exc:
                raise CoordinatorPersistenceError(
                    f"cannot synchronize coordinator ownership lock: {exc}") from exc
            self._ownership_fd = fd
        except Exception:
            try:
                os.close(fd)
            except OSError:
                pass
            raise

    def close(self) -> None:
        fd = getattr(self, "_ownership_fd", None)
        if fd is None:
            return
        self._ownership_fd = None
        try:
            if fcntl is not None:
                fcntl.flock(fd, fcntl.LOCK_UN)
            elif msvcrt is not None:
                os.lseek(fd, 0, os.SEEK_SET)
                msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
        except OSError:
            pass
        try:
            os.close(fd)
        except OSError:
            pass

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    def now(self) -> float:
        return float(self.clock())

    def monotonic(self) -> float:
        return float(self.monotonic_clock())

    @staticmethod
    def _job_sort_key(record: dict) -> tuple:
        return (-int(record.get("priority", 0)),
                -int(record.get("criticalPath", 0)),
                float(record.get("submitted", 0)),
                str(record.get("id", "")))

    @staticmethod
    def _job_group_key(record: dict) -> tuple:
        named = record.get("namedResources", {}) or {}
        return (str(record.get("project", "")),
                str(record.get("platform", "") or ""),
                tuple(sorted(str(c) for c in (record.get("capabilities", []) or []))),
                tuple(sorted((str(k), int(v)) for k, v in named.items())),
                max(1, int(record.get("minCpus", 1))),
                float(record.get("minMemoryMb", 0.0) or 0.0))

    def _enqueue_pending(self, job_id: str) -> None:
        record = self.jobs.get(job_id)
        if not record or record.get("status") != "pending":
            self.pending_jobs.discard(job_id)
            return
        self.pending_jobs.add(job_id)
        group = self._job_group_key(record)
        heapq.heappush(self.pending_heaps.setdefault(group, []),
                       (*self._job_sort_key(record), job_id))

    def _rebuild_indexes(self) -> None:
        self.jobs_by_key = {}
        self.pending_jobs = set()
        self.pending_heaps = {}
        self.running_jobs = set()
        self.lease_heap = []
        for job_id, record in self.jobs.items():
            if isinstance(record.get("key"), str):
                self.jobs_by_key[(record["project"], record["key"],
                                  str(record.get("sourceRevision", "")))] = job_id
            if record.get("status") == "pending":
                self._enqueue_pending(job_id)
            elif record.get("status") == "running":
                self.running_jobs.add(job_id)

    def _apply_journal_events(self, events: list) -> None:
        for event in events:
            if not isinstance(event, dict) or not isinstance(event.get("t"), str):
                raise CoordinatorPersistenceError("corrupt coordinator journal event")
            kind = event["t"]
            ident = event.get("id")
            record = event.get("record")
            if not isinstance(ident, str) or not isinstance(record, dict):
                raise CoordinatorPersistenceError("corrupt coordinator journal payload")
            if kind == "job":
                if not isinstance(record.get("project"), str):
                    raise CoordinatorPersistenceError("corrupt coordinator journal job")
                self.jobs[ident] = record
            elif kind == "worker":
                if not isinstance(record.get("token_hash"), str):
                    raise CoordinatorPersistenceError("corrupt coordinator journal worker")
                self.workers[ident] = record
            else:
                raise CoordinatorPersistenceError("unknown coordinator journal event")

    def load_state(self) -> None:
        data: dict = {}
        if self.state_path.exists():
            try:
                raw = self.state_path.read_text()
                data = json.loads(raw)
            except Exception as exc:
                raise CoordinatorPersistenceError(
                    f"cannot read coordinator state {self.state_path}: {exc}") from exc
            if not isinstance(data, dict):
                raise CoordinatorPersistenceError("coordinator state is not an object")
        try:
            snapshot_seq = int(data.get("journal_seq", 0))
        except Exception as exc:
            raise CoordinatorPersistenceError("coordinator snapshot journal_seq invalid") from exc
        self._journal_seq = max(0, snapshot_seq)
        jobs = data.get("jobs", {})
        if not isinstance(jobs, dict):
            raise CoordinatorPersistenceError("coordinator state jobs are invalid")
        for job_id, record in jobs.items():
            if not isinstance(record, dict) or not isinstance(record.get("project"), str):
                raise CoordinatorPersistenceError("coordinator state contains an invalid job")
            self.jobs[str(job_id)] = record
        workers = data.get("workers", {})
        if not isinstance(workers, dict):
            raise CoordinatorPersistenceError("coordinator state workers are invalid")
        for worker_id, worker in workers.items():
            if not isinstance(worker, dict) or not isinstance(worker.get("token_hash"), str):
                raise CoordinatorPersistenceError("coordinator state contains an invalid worker")
            worker["heartbeat"] = 0
            self.workers[str(worker_id)] = worker
        if self.journal_path.exists():
            try:
                raw_bytes = self.journal_path.read_bytes()
            except Exception as exc:
                raise CoordinatorPersistenceError(
                    f"cannot read coordinator journal: {exc}") from exc
            last_newline = raw_bytes.rfind(b"\n")
            if last_newline == -1:
                complete_bytes = b""
                tail = raw_bytes
            else:
                complete_bytes = raw_bytes[:last_newline + 1]
                tail = raw_bytes[last_newline + 1:]
            try:
                text = complete_bytes.decode("utf-8")
            except Exception as exc:
                raise CoordinatorPersistenceError(
                    f"cannot decode coordinator journal: {exc}") from exc
            for line in text.splitlines():
                if not line.strip():
                    continue
                try:
                    payload = json.loads(line)
                except Exception as exc:
                    raise CoordinatorPersistenceError("corrupt coordinator journal line") from exc
                if not isinstance(payload, dict) or not isinstance(payload.get("events"), list):
                    raise CoordinatorPersistenceError("corrupt coordinator journal record")
                try:
                    record_seq = int(payload.get("seq", 0))
                except Exception as exc:
                    raise CoordinatorPersistenceError("corrupt coordinator journal sequence") from exc
                if record_seq <= self._journal_seq:
                    continue
                self._apply_journal_events(payload["events"])
                self._journal_seq = record_seq
            if tail:
                # An unterminated tail is an unacknowledged torn write. Remove it
                # before any future append so it can never corrupt the next line.
                try:
                    with open(self.journal_path, "r+b") as handle:
                        handle.truncate(len(complete_bytes))
                        (os.fdatasync(handle.fileno()) if hasattr(os, "fdatasync")
                         else os.fsync(handle.fileno()))
                except OSError as exc:
                    raise CoordinatorPersistenceError(
                        f"cannot truncate torn coordinator journal tail: {exc}") from exc
        # Crash recovery: any running lease from a prior process is retried,
        # and the normalization is journaled so repeated restarts do not keep
        # incrementing attempts for the same interruption.
        normalized = []
        for job_id, record in self.jobs.items():
            if record.get("status") == "running":
                updated = dict(record)
                attempts = int(updated.get("attempts", 0)) + 1
                updated["attempts"] = attempts
                updated["worker"] = None
                updated["lease"] = None
                updated["lease_expires"] = 0
                max_attempts = max(1, int(updated.get("maxAttempts", 3)))
                if attempts >= max_attempts:
                    updated["status"] = "failed"
                    updated["finished"] = self.now()
                    updated["exitCode"] = 1
                    updated["error"] = "job lease expired after maximum attempts"
                else:
                    updated["status"] = "pending"
                self.jobs[job_id] = updated
                normalized.append({"t": "job", "id": job_id, "record": updated})
        if normalized:
            self._append_journal(normalized)
        self._rebuild_indexes()

    def _persistence_failure(self, message: str) -> None:
        self._persistence_error = message
        raise CoordinatorPersistenceError(message)

    def _check_persistence(self) -> None:
        if self._persistence_error:
            raise CoordinatorPersistenceError(self._persistence_error)

    def _sync_file(self, fd: int) -> None:
        if hasattr(os, "fdatasync"):
            os.fdatasync(fd)
        else:
            os.fsync(fd)

    def _fsync_dir(self, path: Path) -> None:
        # Windows does not expose directory fsync through this API; document
        # that limitation rather than pretending it succeeded there.
        if os.name == "nt":
            return
        try:
            fd = os.open(path, os.O_RDONLY)
        except OSError as exc:
            self._persistence_failure(f"cannot open coordinator directory for sync: {exc}")
            return
        try:
            os.fsync(fd)
        except OSError as exc:
            self._persistence_failure(f"cannot sync coordinator directory: {exc}")
        finally:
            os.close(fd)

    def _write_snapshot(self) -> None:
        self._check_persistence()
        temp = self.state_path.with_suffix(".tmp")
        try:
            payload = json.dumps({"jobs": self.jobs, "workers": self.workers,
                                  "journal_seq": self._journal_seq},
                                 separators=(",", ":")).encode()
            fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            try:
                view = memoryview(payload)
                while view:
                    written = os.write(fd, view)
                    if written <= 0:
                        raise OSError("short coordinator state write")
                    view = view[written:]
                self._sync_file(fd)
            finally:
                os.close(fd)
            os.replace(temp, self.state_path)
            self._fsync_dir(self.root)
        except CoordinatorPersistenceError:
            try: os.unlink(temp)
            except OSError: pass
            raise
        except Exception as exc:
            try: os.unlink(temp)
            except OSError: pass
            raise CoordinatorPersistenceError(
                f"cannot persist coordinator state: {exc}") from exc

    def save_state(self) -> None:
        self._write_snapshot()

    def _append_journal(self, events: list[dict]) -> None:
        self._check_persistence()
        if not events:
            return
        next_seq = self._journal_seq + 1
        line = (json.dumps({"seq": next_seq, "events": events},
                           separators=(",", ":")) + "\n").encode()
        try:
            created = not self.journal_path.exists()
            previous_size = 0 if created else self.journal_path.stat().st_size
        except OSError as exc:
            raise CoordinatorPersistenceError(
                f"cannot inspect coordinator journal: {exc}") from exc
        fd = -1
        try:
            fd = os.open(self.journal_path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
            view = memoryview(line)
            while view:
                written = os.write(fd, view)
                if written <= 0:
                    raise OSError("short coordinator journal write")
                view = view[written:]
            self._sync_file(fd)
        except Exception as exc:
            rollback_ok = False
            if fd >= 0:
                try:
                    os.ftruncate(fd, previous_size)
                    self._sync_file(fd)
                    rollback_ok = True
                except OSError as rollback_exc:
                    self._persistence_failure(
                        f"coordinator journal rollback failed after write error ({exc}); "
                        f"rollback error: {rollback_exc}; fail-safe mode engaged")
            if not rollback_ok and self._persistence_error is None:
                if created:
                    try: os.unlink(self.journal_path)
                    except OSError as unlink_exc:
                        self._persistence_failure(
                            f"cannot remove incomplete journal after write error ({exc}): {unlink_exc}")
                rollback_ok = self._persistence_error is not None or not created or not self.journal_path.exists()
            if fd >= 0:
                try: os.close(fd)
                except OSError: pass
                fd = -1
            if self._persistence_error:
                raise CoordinatorPersistenceError(self._persistence_error) from exc
            raise CoordinatorPersistenceError(
                f"cannot persist coordinator journal: {exc}") from exc
        finally:
            if fd >= 0:
                try: os.close(fd)
                except OSError: pass
        if created:
            self._fsync_dir(self.root)
        self._journal_seq = next_seq
        self._journal_records += len(events)

    def _maybe_checkpoint(self) -> None:
        if self._journal_records <= 0:
            self._last_checkpoint_monotonic = self.monotonic()
            return
        now_mono = self.monotonic()
        if now_mono < self._checkpoint_retry_not_before:
            return
        due_events = self._journal_records >= self.checkpoint_events
        due_time = (self.checkpoint_interval_seconds > 0 and
                    max(0.0, now_mono - self._last_checkpoint_monotonic) >=
                    self.checkpoint_interval_seconds)
        if not due_events and not due_time:
            return
        try:
            self.checkpoint()
            self._last_checkpoint_monotonic = self.monotonic()
            self._checkpoint_failures = 0
            self._checkpoint_retry_not_before = 0.0
        except CoordinatorPersistenceError as exc:
            self._checkpoint_failures += 1
            backoff = min(60.0, 2.0 * (2 ** min(self._checkpoint_failures - 1, 5)))
            self._checkpoint_retry_not_before = self.monotonic() + backoff
            sys.stderr.write(f"coordinator checkpoint failed (journal retained): {exc}\n")

    def checkpoint(self) -> None:
        self._check_persistence()
        self._write_snapshot()
        temp = self.journal_path.with_suffix(".journal.tmp")
        try:
            fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            try:
                self._sync_file(fd)
            finally:
                os.close(fd)
            os.replace(temp, self.journal_path)
            self._fsync_dir(self.root)
            self._journal_records = 0
        except CoordinatorPersistenceError:
            try: os.unlink(temp)
            except OSError: pass
            raise
        except OSError as exc:
            try: os.unlink(temp)
            except OSError: pass
            raise CoordinatorPersistenceError(
                f"cannot reset coordinator journal: {exc}") from exc

    def commit_jobs(self, updates: dict[str, dict], checkpoint: bool = True) -> None:
        if not updates:
            return
        events = [{"t": "job", "id": job_id, "record": record}
                  for job_id, record in updates.items()]
        self._append_journal(events)
        for job_id, record in updates.items():
            old = self.jobs.get(job_id)
            self.jobs[job_id] = record
            self._enqueue_pending(job_id)
            if record.get("status") == "running":
                self.running_jobs.add(job_id)
            else:
                self.running_jobs.discard(job_id)
            if record.get("status") == "running" and \
               float(record.get("lease_expires", 0)) > 0:
                heapq.heappush(self.lease_heap,
                               (float(record["lease_expires"]), str(job_id)))
        self._maybe_checkpoint()

    def commit_new_job(self, job_id: str, record: dict) -> None:
        self._append_journal([{"t": "job", "id": job_id, "record": record}])
        self.jobs[job_id] = record
        self.jobs_by_key[(record["project"], record["key"],
                          str(record.get("sourceRevision", "")))] = job_id
        self._enqueue_pending(job_id)
        if record.get("status") == "running":
            self.running_jobs.add(job_id)
        self._maybe_checkpoint()

    def commit_worker(self, worker_id: str, record: dict) -> None:
        self._append_journal([{"t": "worker", "id": worker_id, "record": record}])
        self.workers[worker_id] = record
        self._maybe_checkpoint()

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
        updates: dict[str, dict] = {}
        popped_valid: list[tuple[float, str]] = []
        while self.lease_heap and self.lease_heap[0][0] <= now:
            expiry, job_id = heapq.heappop(self.lease_heap)
            job = self.jobs.get(job_id)
            if not job or job.get("status") != "running":
                continue
            if float(job.get("lease_expires", 0)) != float(expiry):
                continue
            popped_valid.append((expiry, job_id))
            updated = dict(job)
            attempts = int(updated.get("attempts", 0)) + 1
            updated["attempts"] = attempts
            updated["worker"] = None
            updated["lease"] = None
            updated["lease_expires"] = 0
            max_attempts = max(1, int(updated.get("maxAttempts", 3)))
            if attempts >= max_attempts:
                updated["status"] = "failed"
                updated["finished"] = now
                updated["exitCode"] = 1
                updated["error"] = "job lease expired after maximum attempts"
            else:
                updated["status"] = "pending"
            updates[job_id] = updated
        if updates:
            try:
                self.commit_jobs(updates)
            except Exception:
                # Persistence failed: restore the still-expired heap entries so
                # the next attempt can retry them instead of stranding leases.
                for entry in popped_valid:
                    heapq.heappush(self.lease_heap, entry)
                raise
        running_count = len(self.running_jobs)
        if len(self.lease_heap) > max(1000, 4 * running_count + 1000):
            rebuilt = []
            for jid in self.running_jobs:
                job = self.jobs.get(jid)
                if job and job.get("status") == "running" and float(job.get("lease_expires", 0)) > 0:
                    rebuilt.append((float(job["lease_expires"]), jid))
            self.lease_heap = rebuilt
            heapq.heapify(self.lease_heap)

    def eligible(self, record: dict, worker: dict, worker_platform: str,
                 token: str | None) -> bool:
        if not self.project_allowed(token, "worker", record["project"]):
            return False
        job_platform = str(record.get("platform", "") or "")
        if job_platform and job_platform != worker_platform:
            return False
        needed_cpus = max(1, int(record.get("minCpus", 1)))
        try:
            worker_cpus = int(worker.get("cpus", 0) or 0)
        except Exception:
            worker_cpus = 0
        if worker_cpus <= 0 or needed_cpus > worker_cpus:
            return False
        needed_memory = float(record.get("minMemoryMb", 0.0))
        try:
            worker_memory = float(worker.get("memoryMb", 0.0) or 0.0)
        except Exception:
            worker_memory = 0.0
        if needed_memory > 0 and (worker_memory <= 0 or needed_memory > worker_memory):
            return False
        required_caps = record.get("capabilities", []) or []
        worker_caps = set(worker.get("capabilities", []) or [])
        if any(capability not in worker_caps for capability in required_caps):
            return False
        worker_named = worker.get("named", {}) or {}
        for name, amount in (record.get("namedResources", {}) or {}).items():
            try:
                available = int(worker_named.get(name, 0))
                needed = int(amount)
            except Exception:
                return False
            if needed > available:
                return False
        return True

    def lease_next(self, worker: dict, worker_id: str, worker_platform: str,
                   token: str | None, now: float) -> dict | None:
        try:
            worker_cpus = int(worker.get("cpus", 0) or 0)
            worker_memory = float(worker.get("memoryMb", 0.0) or 0.0)
        except Exception:
            return None
        worker_caps = set(worker.get("capabilities", []) or [])
        worker_named = worker.get("named", {}) or {}
        candidates = []
        for group, heap in list(self.pending_heaps.items()):
            project, platform, caps, named_req, min_cpus, min_memory = group
            if platform and platform != worker_platform:
                continue
            if not self.project_allowed(token, "worker", project):
                continue
            if min_cpus > worker_cpus or (min_memory > 0 and
               (worker_memory <= 0 or min_memory > worker_memory)):
                continue
            if any(cap not in worker_caps for cap in caps):
                continue
            named_ok = True
            for name, amount in named_req:
                try:
                    if amount > int(worker_named.get(name, 0)):
                        named_ok = False
                        break
                except Exception:
                    named_ok = False
                    break
            if not named_ok:
                continue
            while heap:
                entry = heap[0]
                job_id = entry[-1]
                record = self.jobs.get(job_id)
                if (not record or record.get("status") != "pending" or
                        self._job_group_key(record) != group):
                    heapq.heappop(heap)
                    continue
                candidates.append((entry, group))
                break
            if not heap:
                self.pending_heaps.pop(group, None)
        if not candidates:
            return None
        candidates.sort(key=lambda item: item[0])
        entry, group = candidates[0]
        job_id = entry[-1]
        heap = self.pending_heaps.get(group, [])
        if heap and heap[0] == entry:
            heapq.heappop(heap)
        else:
            try:
                heap.remove(entry)
                heapq.heapify(heap)
            except ValueError:
                pass
        if not heap:
            self.pending_heaps.pop(group, None)
        record = self.jobs.get(job_id)
        if not record:
            return None
        updated = dict(record)
        updated["status"] = "running"
        updated["worker"] = worker_id
        updated["lease"] = str(uuid.uuid4())
        updated["lease_expires"] = self.now() + self.lease_seconds
        try:
            self.commit_jobs({job_id: updated})
        except Exception:
            heapq.heappush(self.pending_heaps.setdefault(group, []), entry)
            raise
        required_remaining = min(1.0, self.lease_seconds * 0.5)
        if updated["lease_expires"] - self.now() <= max(0.001, required_remaining):
            requeued = dict(updated)
            requeued["status"] = "pending"
            requeued["worker"] = None
            requeued["lease"] = None
            requeued["lease_expires"] = 0
            try:
                self.commit_jobs({job_id: requeued}, checkpoint=False)
            except Exception:
                pass
            return None
        return updated

    def artifact_path(self, project: str, sha: str) -> Path:
        return self.root / "projects" / project / "artifacts" / sha[:2] / sha


def make_handler(coord: Coordinator, verbose: bool = False):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        disable_nagle_algorithm = True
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
            try:
                self._do_GET()
            except CoordinatorPersistenceError as exc:
                self.send_json(503, {"error": f"coordinator persistence failed: {exc}", "retryable": True})

        def _do_GET(self):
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
                with coord.lock:
                    now = coord.now()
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
                caller_namespaces = []
                for _role, patterns in coord.tokens.get(token, []):
                    for pattern in patterns:
                        if pattern not in caller_namespaces:
                            caller_namespaces.append(pattern)
                with coord.lock:
                    now = coord.now()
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
            try:
                self._do_PUT()
            except CoordinatorPersistenceError as exc:
                self.send_json(503, {"error": f"coordinator persistence failed: {exc}", "retryable": True})

        def _do_PUT(self):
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
            try:
                self._do_POST()
            except CoordinatorPersistenceError as exc:
                self.send_json(503, {"error": f"coordinator persistence failed: {exc}", "retryable": True})

        def _do_POST(self):
            token = self.token()
            path = self.path.split("?", 1)[0]
            try:
                body = self.read_json()
            except Exception as exc:
                self.send_json(400, {"error": str(exc)})
                return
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
                    now = coord.now()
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
                    coord.commit_new_job(job_id, record)
                    self.send_json(201, record)
                return
            # Job completion
            if match and match.group(2) and match.group(3):
                project, job_id, _ = match.groups()
                if not coord.authorized(token, {"worker"}, project):
                    self.send_json(403, {"error": "forbidden"})
                    return
                with coord.lock:
                    now = coord.now()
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
                    updated = dict(record)
                    updated["status"] = "done" if requested_exit == 0 else "failed"
                    updated["exitCode"] = requested_exit
                    updated["stdout"] = str(body.get("stdout", ""))[:65536]
                    updated["stderr"] = str(body.get("stderr", ""))[:65536]
                    updated["resultOutputs"] = body.get("outputs", [])
                    updated["finished"] = now
                    updated["error"] = str(body.get("error", ""))
                    coord.commit_jobs({job_id: updated})
                    self.send_json(200, {"ok": True, "status": updated["status"]})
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
                    now = coord.now()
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
                    new_worker = {
                        "id": worker_id, "platform": str(body.get("platform", "") or ""),
                        "cpus": int(body.get("cpus", 1)), "memoryMb": int(body.get("memoryMb", 0)),
                        "named": body.get("named", {}) if isinstance(body.get("named", {}), dict) else {},
                        "capabilities": body.get("capabilities", []) if isinstance(body.get("capabilities", []), list) else [],
                        "heartbeat": now,
                        "token_hash": coord.token_hash(token), "namespaces": namespaces,
                        "registered": coord.workers.get(worker_id, {}).get("registered", now),
                    }
                    coord.commit_worker(worker_id, new_worker)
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
                    now = coord.now()
                    coord.expire_leases(now)
                    worker = coord.workers.get(worker_id)
                    if worker is None or worker.get("token_hash") != coord.token_hash(token):
                        self.send_json(403, {"error": "worker identity not authorised for this token"})
                        return
                    worker["heartbeat"] = now
                    worker_platform = str(worker.get("platform", "") or "")
                    request_platform = body.get("platform", "")
                    if request_platform is None:
                        request_platform = ""
                    if not isinstance(request_platform, str):
                        self.send_json(400, {"error": "platform must be a string"})
                        return
                    if request_platform and request_platform != worker_platform:
                        self.send_json(400, {"error": "poll platform conflicts with registered worker platform"})
                        return
                    assignment = coord.lease_next(worker, worker_id, worker_platform, token, now)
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
                    now = coord.now()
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
                    updated = dict(record)
                    updated["lease_expires"] = now + coord.lease_seconds
                    coord.commit_jobs({job_id: updated}, checkpoint=False)
                    required_remaining = min(1.0, coord.lease_seconds * 0.5)
                    if updated["lease_expires"] - coord.now() <= max(0.001, required_remaining):
                        self.send_json(409, {"error": "lease renewal could not be durably guaranteed"})
                        return
                    self.send_json(200, {"ok": True, "leaseExpires": updated["lease_expires"]})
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
    parser.add_argument("--checkpoint-events", type=int, default=10000)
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
    coord = Coordinator(Path(args.root), tokens, args.lease_seconds, args.max_artifact_bytes,
                        checkpoint_events=args.checkpoint_events)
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
