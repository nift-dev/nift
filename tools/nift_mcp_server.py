#!/usr/bin/env python3
"""Optional lightweight MCP (Model Context Protocol) stdio server for Nift.

Exposes read-only project/workspace inspection and diagnostics through the
standard MCP JSON-RPC stdio transport. Execution (`nift_run`) is disabled by
default and requires --allow-run or NIFT_MCP_ALLOW_RUN=1. Ordinary Nift commands
never depend on this script or on Python.

Example MCP client configuration:
  {"command": "python3", "args": ["/path/to/tools/nift_mcp_server.py",
   "--root", "/path/to/project"]}
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import urllib.request
from pathlib import Path

TOOL_DEFINITIONS = [
    ("nift_projects", "Enumerate workspace projects", {"type": "object", "properties": {
        "affected": {"type": "boolean"}, "base": {"type": "string"}, "head": {"type": "string"}}}),
    ("nift_project_details", "Inspect one workspace project", {"type": "object",
        "properties": {"project": {"type": "string"}}, "required": ["project"]}),
    ("nift_tasks", "Enumerate available tasks", {"type": "object", "properties": {
        "project": {"type": "string"}, "projects": {"type": "string"}}}),
    ("nift_task_graph", "Inspect task relationships and dependants", {"type": "object",
        "properties": {"tasks": {"type": "array", "items": {"type": "string"}},
                       "project": {"type": "string"}, "affected": {"type": "boolean"},
                       "base": {"type": "string"}, "head": {"type": "string"}}}),
    ("nift_affected", "Identify affected tasks from changed files", {"type": "object",
        "properties": {"base": {"type": "string"}, "head": {"type": "string"},
                       "changed_files": {"type": "array", "items": {"type": "string"}}}}),
    ("nift_explain", "Explain task configuration and cache decisions", {"type": "object",
        "properties": {"task": {"type": "string"}, "project": {"type": "string"}},
        "required": ["task"]}),
    ("nift_validate", "Validate project/workspace configuration", {"type": "object",
        "properties": {}}),
    ("nift_profile", "Inspect saved profiling evidence", {"type": "object",
        "properties": {"file": {"type": "string"}}}),
    ("nift_cache_status", "Inspect local and remote cache health", {"type": "object",
        "properties": {}}),
    ("nift_docs", "Retrieve relevant Nift task documentation", {"type": "object",
        "properties": {"query": {"type": "string"}, "limit": {"type": "integer"}}}),
    ("nift_workers", "Inspect distributed worker status", {"type": "object",
        "properties": {"coordinator": {"type": "string"}, "token_env": {"type": "string"}}}),
    ("nift_run", "Execute Nift tasks (requires explicit authorisation)", {"type": "object",
        "properties": {"tasks": {"type": "array", "items": {"type": "string"}},
                       "args": {"type": "array", "items": {"type": "string"}},
                       "force": {"type": "boolean"}, "affected": {"type": "boolean"},
                       "distributed": {"type": "boolean"},
                       "coordinator": {"type": "string"}}}),
]


class NiftMcp:
    def __init__(self, root: Path, nift: str, allow_run: bool):
        self.root = root
        self.nift = nift
        self.allow_run = allow_run
        self._doc_lines_cache: dict[tuple[str, int, int], list[str]] = {}

    def invoke(self, args, timeout=120):
        env = os.environ.copy()
        env["NIFT_BIN"] = self.nift
        proc = subprocess.run([self.nift, *args], cwd=self.root, env=env, text=True,
                              capture_output=True, timeout=timeout)
        return proc

    def tool_json(self, args):
        proc = self.invoke(args)
        try:
            data = json.loads(proc.stdout)
        except Exception:
            data = None
        if proc.returncode != 0:
            payload = {"error": proc.stderr.strip() or proc.stdout.strip() or "command failed",
                       "exitCode": proc.returncode}
            if data is not None:
                payload["details"] = data
            return False, payload
        if data is None:
            return True, {"stdout": proc.stdout, "stderr": proc.stderr}
        return True, data

    def call(self, name: str, arguments: dict):
        if name == "nift_projects":
            args = ["projects", "--json"]
            if arguments.get("affected"):
                args.append("--affected")
            if arguments.get("base"):
                args += ["--base", str(arguments["base"])]
            if arguments.get("head"):
                args += ["--head", str(arguments["head"])]
            return self.tool_json(args)
        if name == "nift_project_details":
            ok, data = self.tool_json(["projects", "--json"])
            if not ok:
                return ok, data
            for project in data.get("projects", []):
                if project.get("id") == arguments.get("project"):
                    return True, project
            return False, {"error": "unknown project"}
        if name == "nift_tasks":
            args = ["tasks", "--json"]
            if arguments.get("project"):
                args += ["--project", str(arguments["project"])]
            if arguments.get("projects"):
                args += ["--projects", str(arguments["projects"])]
            return self.tool_json(args)
        if name == "nift_task_graph":
            args = ["graph", "--json"]
            if arguments.get("project"):
                args += ["--project", str(arguments["project"])]
            if arguments.get("affected"):
                args.append("--affected")
            if arguments.get("base"):
                args += ["--base", str(arguments["base"])]
            if arguments.get("head"):
                args += ["--head", str(arguments["head"])]
            for task in arguments.get("tasks", []) or []:
                args.append(str(task))
            return self.tool_json(args)
        if name == "nift_affected":
            args = ["tasks", "--affected", "--json"]
            if arguments.get("base"):
                args += ["--base", str(arguments["base"])]
            if arguments.get("head"):
                args += ["--head", str(arguments["head"])]
            changed = arguments.get("changed_files")
            if changed:
                temp = self.root / ".nift" / "tasks" / "mcp-changed-files.txt"
                temp.parent.mkdir(parents=True, exist_ok=True)
                temp.write_text("\n".join(str(x) for x in changed) + "\n")
                args += ["--changed-files", ".nift/tasks/mcp-changed-files.txt"]
            return self.tool_json(args)
        if name == "nift_explain":
            args = ["explain", str(arguments.get("task", "")), "--json"]
            if arguments.get("project"):
                args += ["--project", str(arguments["project"])]
            return self.tool_json(args)
        if name == "nift_validate":
            return self.tool_json(["projects", "--json"])
        if name == "nift_profile":
            path = Path(arguments.get("file", ".nift/tasks/profile.json"))
            if not path.is_absolute():
                path = self.root / path
            try:
                return True, json.loads(path.read_text())
            except Exception as exc:
                return False, {"error": f"cannot read profile: {exc}"}
        if name == "nift_cache_status":
            return self.tool_json(["cache", "status", "--json"])
        if name == "nift_docs":
            query = str(arguments.get("query", "")).lower()
            limit = int(arguments.get("limit", 8))
            candidates = [self.root / "docs" / "TASKS.md", self.root / "HANDOVER.md",
                          self.root / "README.md"]
            matches = []
            for candidate in candidates:
                if not candidate.is_file():
                    continue
                try:
                    stat = candidate.stat()
                except OSError:
                    continue
                cache_key = (str(candidate), stat.st_mtime_ns, stat.st_size)
                lines = self._doc_lines_cache.get(cache_key)
                if lines is None:
                    lines = candidate.read_text(errors="replace").splitlines()
                    self._doc_lines_cache = {k: v for k, v in self._doc_lines_cache.items()
                                             if k[0] != str(candidate)}
                    self._doc_lines_cache[cache_key] = lines
                for index, line in enumerate(lines):
                    if query and query in line.lower():
                        start = max(0, index - 1)
                        end = min(len(lines), index + 3)
                        matches.append({"source": str(candidate.relative_to(self.root)),
                                        "line": index + 1,
                                        "text": "\n".join(lines[start:end])})
                        if len(matches) >= limit:
                            break
                if len(matches) >= limit:
                    break
            if not query:
                matches = [{"source": "docs/TASKS.md",
                            "text": (self.root / "docs" / "TASKS.md").read_text()[:4000]}
                           if (self.root / "docs" / "TASKS.md").is_file() else
                           {"text": "documentation not found"}]
            return True, {"matches": matches}
        if name == "nift_workers":
            coordinator = arguments.get("coordinator") or os.environ.get("NIFT_COORDINATOR_URL", "")
            if not coordinator:
                # try config
                try:
                    config = json.loads((self.root / ".nift" / "config.json").read_text())
                    holder = config.get("config", config)
                    coordinator = holder.get("task-coordinator-url", "")
                except Exception:
                    coordinator = ""
            if not coordinator:
                return False, {"error": "no coordinator configured"}
            token_env = arguments.get("token_env") or "NIFT_COORDINATOR_TOKEN"
            token = os.environ.get(token_env, "")
            request = urllib.request.Request(coordinator.rstrip("/") + "/v1/workers",
                                             headers={"Authorization": f"Bearer {token}"})
            try:
                with urllib.request.urlopen(request, timeout=10) as response:
                    return True, json.loads(response.read().decode())
            except Exception as exc:
                return False, {"error": f"coordinator request failed: {exc}"}
        if name == "nift_run":
            if not self.allow_run:
                return False, {"error": "nift_run is disabled; start the server with --allow-run or NIFT_MCP_ALLOW_RUN=1"}
            tasks = [str(x) for x in (arguments.get("tasks") or [])]
            if not tasks:
                return False, {"error": "nift_run requires at least one task"}
            args = ["run"]
            if arguments.get("force"):
                args.append("--force")
            if arguments.get("affected"):
                args.append("--affected")
            if arguments.get("distributed"):
                args.append("--distributed")
            if arguments.get("coordinator"):
                args += ["--coordinator", str(arguments["coordinator"])]
            args += tasks
            args.append("--json")
            extra = arguments.get("args") or []
            if extra:
                args.append("--")
                args += [str(x) for x in extra]
            return self.tool_json(args)
        return False, {"error": f"unknown tool {name}"}


def encode_message(payload: dict) -> str:
    return json.dumps(payload, separators=(",", ":")) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    parser.add_argument("--nift", default=os.environ.get("NIFT_BIN") or "nift")
    parser.add_argument("--allow-run", action="store_true",
                        default=os.environ.get("NIFT_MCP_ALLOW_RUN") == "1")
    args = parser.parse_args()
    server = NiftMcp(Path(args.root).resolve(), args.nift, args.allow_run)
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        if line.lower().startswith("content-length:"):
            # Optional LSP-style frame support.
            try:
                length = int(line.split(":", 1)[1].strip())
            except ValueError:
                continue
            # Read headers until blank then body
            while True:
                header = sys.stdin.readline()
                if header in ("\r\n", "\n", ""):
                    break
            body = sys.stdin.read(length)
            try:
                message = json.loads(body)
            except Exception:
                continue
        else:
            try:
                message = json.loads(line)
            except Exception:
                continue
        if not isinstance(message, dict):
            continue
        method = message.get("method")
        msg_id = message.get("id")
        if method == "initialize":
            response = {"jsonrpc": "2.0", "id": msg_id, "result": {
                "protocolVersion": "2024-11-05",
                "capabilities": {"tools": {"listChanged": False}},
                "serverInfo": {"name": "nift-mcp", "version": "4.26.0"},
            }}
            sys.stdout.write(encode_message(response))
            sys.stdout.flush()
        elif method == "notifications/initialized":
            continue
        elif method == "tools/list":
            tools = []
            for name, description, schema in TOOL_DEFINITIONS:
                tools.append({"name": name, "description": description, "inputSchema": schema})
            sys.stdout.write(encode_message({"jsonrpc": "2.0", "id": msg_id,
                                             "result": {"tools": tools}}))
            sys.stdout.flush()
        elif method == "tools/call":
            params = message.get("params") or {}
            name = params.get("name", "")
            arguments = params.get("arguments") or {}
            try:
                ok, data = server.call(name, arguments)
            except Exception as exc:
                ok, data = False, {"error": str(exc)}
            result = {"content": [{"type": "text", "text": json.dumps(data, indent=2)}],
                      "isError": not ok}
            sys.stdout.write(encode_message({"jsonrpc": "2.0", "id": msg_id, "result": result}))
            sys.stdout.flush()
        elif msg_id is not None:
            sys.stdout.write(encode_message({"jsonrpc": "2.0", "id": msg_id,
                                             "error": {"code": -32601,
                                                       "message": f"unknown method {method}"}}))
            sys.stdout.flush()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
