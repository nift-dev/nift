#!/usr/bin/env python3
"""Fail-closed pre-release certification guard for GitHub publication.

Before a release tag may publish, all maintained pre-release workflows must have
completed successfully on the exact commit being released. Release-only and
manual post-release channels are deliberately outside this guard.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import urllib.request
from collections import defaultdict

REQUIRED_WORKFLOWS = (
    "Process hardening contracts",
    "Init targets",
    "Performance regression guards",
    "Hosted certification diagnostic",
    "Gate 6B bytes value semantics",
    "Checkpoint 10 cross-platform equivalence",
    "Stage-1B identity native certification",
    "Gate 6A-R vendored libffi",
    "v4.4/v4.5 cross-platform",
    "packaging matrix (build-only, non-publishing)",
    "Test integrity guards",
    "FreeBSD",
    "Homebrew",
    "Snap",
    "Deep guards",
)

# Deliberately not pre-tag release gates; each is either release-only,
# post-release store propagation, human-controlled promotion, historical
# feature certification, or the closed benchmark campaign.
EXCLUDED_WORKFLOWS = {
    "Release artifacts": "tag/rehearsal workflow itself; rehearsal checked separately",
    "Chocolatey": "manual post-release package publication channel",
    "Promote completed Snap builds": "human-controlled Store promotion",
    "Distribution verification": "post-release public-channel verification",
    "Large-site performance certification": "closed benchmark campaign; not rerun for corrective release",
    "Runtime 2.0 cross-platform VM subset": "branch/runtime-2 subset certification",
    "Runtime 2.0 core vs runtime-2 regression suite": "runtime-2 branch certification",
    "Lambda metadata native certification": "historical feature-specific certification",
    "Scalar S0 numeric AST native certification": "historical feature-specific certification",
    "Compact Number sorting native certification": "historical feature-specific certification",
    "Template P0 native certification": "historical feature-specific certification",
    "Retained v4.0.12 Chocolatey local-install diagnostic": "historical incident diagnostic",
}


def latest_by_workflow(runs: list[dict], event: str | None = None) -> dict[str, dict]:
    latest: dict[str, dict] = {}
    for run in runs:
        if event is not None and run.get("event") != event:
            continue
        name = run.get("name") or run.get("workflow_name")
        if not name:
            continue
        previous = latest.get(name)
        if previous is None or (run.get("created_at", ""), run.get("id", 0)) > (
            previous.get("created_at", ""), previous.get("id", 0)
        ):
            latest[name] = run
    return latest


def evaluate(runs: list[dict], commit: str, require_rehearsal: bool = False) -> tuple[list[str], list[dict]]:
    failures: list[str] = []
    rows: list[dict] = []
    latest = latest_by_workflow(runs)
    for name in REQUIRED_WORKFLOWS:
        run = latest.get(name)
        ok = bool(
            run
            and run.get("head_sha") == commit
            and run.get("status") == "completed"
            and run.get("conclusion") == "success"
        )
        rows.append({
            "workflow": name,
            "tested_commit": commit,
            "run_url": run.get("html_url", "") if run else "",
            "conclusion": run.get("conclusion") or run.get("status") or "missing",
            "ok": ok,
        })
        if not ok:
            failures.append(
                f"{name}: no successful completed run for exact commit {commit}"
                + (f" (latest: {run.get('status')}/{run.get('conclusion')} at {run.get('html_url')})" if run else "")
            )
    if require_rehearsal:
        rehearsals = latest_by_workflow(runs, event="workflow_dispatch").get("Release artifacts")
        ok = bool(
            rehearsals
            and rehearsals.get("head_sha") == commit
            and rehearsals.get("status") == "completed"
            and rehearsals.get("conclusion") == "success"
        )
        rows.append({
            "workflow": "Release artifacts rehearsal",
            "tested_commit": commit,
            "run_url": rehearsals.get("html_url", "") if rehearsals else "",
            "conclusion": (rehearsals or {}).get("conclusion") or (rehearsals or {}).get("status") or "missing",
            "ok": ok,
        })
        if not ok:
            failures.append(f"Release artifacts rehearsal: no successful workflow_dispatch run for exact commit {commit}")
    return failures, rows


def fetch_runs(repo: str, commit: str, token: str) -> list[dict]:
    runs: list[dict] = []
    page = 1
    while page <= 20:
        url = (
            f"https://api.github.com/repos/{repo}/actions/runs"
            f"?head_sha={commit}&per_page=100&page={page}"
        )
        request = urllib.request.Request(
            url,
            headers={
                "Authorization": f"Bearer {token}",
                "Accept": "application/vnd.github+json",
                "X-GitHub-Api-Version": "2022-11-28",
                "User-Agent": "nift-release-certification-guard",
            },
        )
        with urllib.request.urlopen(request, timeout=30) as response:
            payload = json.load(response)
        batch = payload.get("workflow_runs", [])
        runs.extend(batch)
        if len(batch) < 100:
            break
        page += 1
    return runs


def self_test() -> int:
    commit = "a" * 40
    runs = []
    for index, name in enumerate(REQUIRED_WORKFLOWS):
        runs.append({
            "name": name,
            "head_sha": commit,
            "status": "completed",
            "conclusion": "success",
            "created_at": f"2026-01-01T00:00:{index:02d}Z",
            "html_url": f"https://example.invalid/{index}",
        })
    runs.append({
        "name": "Release artifacts",
        "event": "workflow_dispatch",
        "head_sha": commit,
        "status": "completed",
        "conclusion": "success",
        "created_at": "2026-01-01T00:01:00Z",
        "html_url": "https://example.invalid/rehearsal",
    })
    failures, rows = evaluate(runs, commit, require_rehearsal=True)
    assert not failures, failures
    assert len(rows) == len(REQUIRED_WORKFLOWS) + 1

    bad = [dict(run) for run in runs]
    bad[0]["conclusion"] = "failure"
    failures, _ = evaluate(bad, commit)
    assert failures and failures[0].startswith(REQUIRED_WORKFLOWS[0]), failures

    wrong = [dict(run) for run in runs]
    for run in wrong:
        run["head_sha"] = "b" * 40
    failures, _ = evaluate(wrong, commit)
    assert failures and len(failures) == len(REQUIRED_WORKFLOWS), failures

    no_rehearsal = [run for run in runs if run.get("event") != "workflow_dispatch"]
    failures, _ = evaluate(no_rehearsal, commit, require_rehearsal=True)
    assert failures and failures[-1].startswith("Release artifacts rehearsal"), failures

    # A tag-triggered Release artifacts run must not satisfy the rehearsal check.
    tag_run = [run for run in runs if run.get("event") != "workflow_dispatch"]
    tag_run.append({
        "name": "Release artifacts",
        "event": "push",
        "head_sha": commit,
        "status": "completed",
        "conclusion": "success",
        "created_at": "2026-01-01T00:02:00Z",
        "html_url": "https://example.invalid/tag",
    })
    failures, _ = evaluate(tag_run, commit, require_rehearsal=True)
    assert failures and failures[-1].startswith("Release artifacts rehearsal"), failures
    print("PASS: release certification guard self-test")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", default=os.environ.get("GITHUB_REPOSITORY", "nift-dev/nift"))
    parser.add_argument("--commit", default=os.environ.get("GITHUB_SHA", ""))
    parser.add_argument("--version", required=False)
    parser.add_argument("--token", default=os.environ.get("GITHUB_TOKEN", ""))
    parser.add_argument("--require-rehearsal", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--out", default="", help="write machine-readable evidence JSON")
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    if len(args.commit) != 40 or any(c not in "0123456789abcdef" for c in args.commit.lower()):
        print("FAIL: exact 40-character commit SHA is required", file=sys.stderr)
        return 1
    token = args.token or os.environ.get("GH_TOKEN", "")
    if not token:
        print("FAIL: GitHub token is required to query certification runs", file=sys.stderr)
        return 1
    try:
        runs = fetch_runs(args.repo, args.commit, token)
    except Exception as error:
        print(f"FAIL: could not query GitHub Actions certification runs: {error}", file=sys.stderr)
        return 1
    failures, rows = evaluate(runs, args.commit, args.require_rehearsal)
    print(f"Release certification guard: repo={args.repo} commit={args.commit} version={args.version or 'n/a'}")
    for row in rows:
        print(f"  {'PASS' if row['ok'] else 'FAIL'}  {row['workflow']}  {row['conclusion']}  {row['run_url']}")
    if args.out:
        import pathlib, time
        pathlib.Path(args.out).write_text(json.dumps({
            "gate": "source_level_certification",
            "status": "passed" if not failures else "failed",
            "commit": args.commit,
            "version": args.version or "",
            "require_rehearsal": args.require_rehearsal,
            "workflows": rows,
            "failures": failures,
            "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        }, indent=2, sort_keys=True) + "\n")
    if failures:
        for failure in failures:
            print(f"FAIL: {failure}", file=sys.stderr)
        return 1
    print("PASS: all required pre-release workflows are green on the exact commit")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
