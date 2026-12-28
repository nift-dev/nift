#!/usr/bin/env python3
"""v4.24 safe build cancellation and resumable recovery.

Permanent contract tests for graceful SIGINT/SIGTERM cancellation, preservation
of completed pages, and ordinary `nift build` resumption.  Deterministic pause
points (NIFT_TEST_PAUSE_AT) cover interruption before/during output and metadata
commits; hook/external-process tests cover responsiveness.  Recovery failure
paths remain conservative: SIGKILL/OOM/power loss still use .unfinished and
`nift build --repair`/automatic recovery.
"""
import json, os, shutil, signal, subprocess, sys, tempfile, time
from pathlib import Path

NIFT = str(Path(os.environ.get("NIFT_BIN", "./nift")).resolve())
fails = []
checks = 0


def check(label, cond, detail=""):
    global checks
    checks += 1
    if not cond:
        fails.append(label)
        print(f"  FAIL {label}" + (f": {detail}" if detail else ""), flush=True)


def run(root, *args, env=None, timeout=60):
    e = dict(os.environ)
    for key in list(e):
        if key.startswith("NIFT_TEST_PAUSE") or key in ("NIFT_CANCEL_GRACE_MS", "NIFT_TEST_HOLD_CANCEL_MS"):
            e.pop(key, None)
    if env:
        e.update(env)
    p = subprocess.run([NIFT, *args], cwd=root, env=e, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True, timeout=timeout)
    return p.returncode, p.stdout + p.stderr


def marker(root):
    return (root / ".nift/.unfinished").exists()


def write(root, rel, text, settle=True):
    p = root / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)
    if settle:
        time.sleep(0.02)


def make_project(root, pages=6, mode="modified", threads=1, config=None,
                 hooks=None, names=None, optional_content=False):
    root.mkdir(parents=True, exist_ok=True)
    (root / ".nift").mkdir(exist_ok=True)
    (root / "public").mkdir(exist_ok=True)
    (root / "content").mkdir(exist_ok=True)
    (root / "templates").mkdir(exist_ok=True)
    cfg = {"config": {
        "content-dir": "content/", "content-ext": ".html",
        "output-dir": "public/", "output-ext": ".html",
        "default-template": "templates/t.html", "build-threads": threads,
        "incremental-mode": mode,
    }}
    if optional_content:
        cfg["config"]["optional-content"] = True
    if config:
        cfg["config"].update(config)
    (root / ".nift/config.json").write_text(json.dumps(cfg))
    if names is None:
        names = [f"p{i}" for i in range(1, pages + 1)]
    tracked = []
    for name in names:
        entry = {"name": name, "title": name.upper(), "template": "templates/t.html"}
        if hooks:
            entry.update(hooks)
        tracked.append(entry)
    (root / ".nift/tracked.json").write_text(json.dumps({"tracked": tracked}))
    (root / "templates/t.html").write_text("$[title]|@content")
    for name in names:
        write(root, f"content/{name}.html", f"body-{name}", settle=False)
    if hooks and any("scripts/" in str(v) for v in hooks.values()):
        (root / "scripts").mkdir(exist_ok=True)


def snapshot_public(root):
    out = {}
    pub = root / "public"
    if pub.exists():
        for p in sorted(pub.rglob("*")):
            if p.is_file():
                out[p.relative_to(root).as_posix()] = p.read_bytes()
    return out


def clean_oracle(root, scratch, label, env=None):
    fresh = scratch / ("oracle-" + str(time.monotonic_ns()))
    fresh.mkdir(parents=True)
    for item in (".nift/config.json", ".nift/tracked.json"):
        src = root / item
        if src.exists():
            (fresh / item).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(src, fresh / item)
    for d in ("content", "templates", "data", "scripts"):
        if (root / d).exists():
            shutil.copytree(root / d, fresh / d)
    rc, out = run(fresh, "build", "--all", env=env)
    check(f"{label}: clean oracle builds", rc == 0, out[-300:])
    want = snapshot_public(fresh)
    shutil.rmtree(fresh)
    got = snapshot_public(root)
    diff = sorted(k for k in set(got) | set(want) if got.get(k) != want.get(k))
    check(f"{label}: outputs equivalent to clean oracle", not diff, ", ".join(diff[:6]))


def start_paused(root, args, pause, signal_number=signal.SIGINT, env=None, timeout=20,
                 expect_ready=True):
    ready = root.parent / ("ready-" + str(time.monotonic_ns()))
    e = dict(os.environ)
    for key in list(e):
        if key.startswith("NIFT_TEST_PAUSE") or key in ("NIFT_CANCEL_GRACE_MS", "NIFT_TEST_HOLD_CANCEL_MS"):
            e.pop(key, None)
    if env:
        e.update(env)
    e["NIFT_TEST_PAUSE_AT"] = pause
    e["NIFT_TEST_PAUSE_READY"] = str(ready)
    e["NIFT_TEST_PAUSE_MS"] = "15000"
    t0 = time.monotonic()
    p = subprocess.Popen([NIFT, *args], cwd=root, env=e, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and not ready.exists():
        if p.poll() is not None:
            break
        time.sleep(0.01)
    if expect_ready:
        check(f"pause {pause}: reached", ready.exists(), p.poll())
    sent = time.monotonic()
    if p.poll() is None:
        p.send_signal(signal_number)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        p.kill()
        out, err = p.communicate()
        check(f"pause {pause}: cancellation completed", False, "timeout")
    elapsed = time.monotonic() - sent
    ready.unlink(missing_ok=True)
    return p.returncode, out + err, elapsed


def pending_names(root):
    p = root / ".nift/failed.json"
    if not p.exists():
        return set(), set()
    try:
        d = json.loads(p.read_text())
    except Exception:
        return set(), set()
    return set(d.get("failed", [])), set(d.get("pending", []))


def cancel_basic(scratch):
    for signame, signum in (("SIGINT", signal.SIGINT), ("SIGTERM", signal.SIGTERM)):
        root = scratch / f"basic-{signame}"
        make_project(root, pages=6)
        rc, out = run(root, "build", "--all")
        check(f"basic {signame}: baseline", rc == 0, out)
        for name in [f"p{i}" for i in range(1, 7)]:
            write(root, f"content/{name}.html", f"v2-{name}")
        rc, out, elapsed = start_paused(root, ["build", "--all"], "page-start:p4", signum)
        check(f"basic {signame}: cancellation exit status 128+signal", rc == 128 + signum, out[-300:])
        check(f"basic {signame}: responsive", elapsed < 5, elapsed)
        check(f"basic {signame}: cancellation summary", "Cancelling build safely" in out and "Build state saved successfully" in out, out)
        check(f"basic {signame}: lock/marker released", not marker(root), out)
        failed, pending = pending_names(root)
        check(f"basic {signame}: pending recorded", pending == {"p4", "p5", "p6"}, (failed, pending))
        check(f"basic {signame}: completed output kept", (root / "public/p3.html").read_text() == "P3|v2-p3")
        rc, out = run(root, "build")
        check(f"basic {signame}: ordinary build resumes", rc == 0 and "built p4" in out and "built p3" not in out, out)
        check(f"basic {signame}: pending cleared", not (root / ".nift/failed.json").exists())
        rc, out = run(root, "build")
        check(f"basic {signame}: following build is no-op", rc == 0 and "up to date" in out, out)
        clean_oracle(root, scratch, f"basic {signame}")


def pause_points(scratch):
    cases = [
        ("before-page", ["build", "--all"], "page-start:p1", {"p1", "p2", "p3", "p4"}),
        ("after-output", ["build", "--all"], "page-output:p2", {"p2", "p3", "p4"}),
        ("before-metadata", ["build", "--all"], "page-post:p2", {"p2", "p3", "p4"}),
        ("after-pages-before-post-hooks", ["build", "--all"], "before-post-hooks", set()),
        ("before-finalize", ["build", "--all"], "before-finalize", set()),
    ]
    for label, args, pause, expected_pending in cases:
        root = scratch / f"point-{label}"
        make_project(root, pages=4)
        rc, out = run(root, *args)
        check(f"point {label}: baseline", rc == 0, out)
        for name in [f"p{i}" for i in range(1, 5)]:
            write(root, f"content/{name}.html", f"new-{name}")
        rc, out, _ = start_paused(root, args, pause)
        check(f"point {label}: exit cancellation", rc == 130, out[-400:])
        check(f"point {label}: marker released", not marker(root), out)
        failed, pending = pending_names(root)
        if expected_pending:
            check(f"point {label}: pending set", pending == expected_pending, (failed, pending))
        else:
            check(f"point {label}: no outstanding pending at late pause", not pending, pending)
        rc, out = run(root, "build")
        check(f"point {label}: plain build resumes/reconciles", rc == 0, out[-500:])
        rc2, out2 = run(root, "build")
        check(f"point {label}: settles clean", rc2 == 0 and "up to date" in out2, out2)
        clean_oracle(root, scratch, f"point {label}")

    # Pause between metadata commit and validation-sidecar write on an
    # authoritative large modified-mode project.
    root = scratch / "point-before-sidecar"
    env = {"NIFT_INFO_PACK_THRESHOLD": "4"}
    make_project(root, pages=6)
    rc, out = run(root, "build", "--all", env=env)
    check("point before-sidecar: baseline authoritative", rc == 0, out)
    for name in [f"p{i}" for i in range(1, 7)]:
        write(root, f"content/{name}.html", f"side-{name}")
    rc, out, _ = start_paused(root, ["build"], "before-sidecar", env=env)
    check("point before-sidecar: exit cancellation", rc == 130, out[-400:])
    check("point before-sidecar: marker released", not marker(root), out)
    check("point before-sidecar: page-cache committed", (root / ".nift/public/page-cache.bin").exists())
    rc, out = run(root, "build", env=env)
    check("point before-sidecar: next build repairs sidecar without page rebuild",
          rc == 0 and "up to date" in out, out)
    check("point before-sidecar: sidecar present", (root / ".nift/public/authoritative-fast.bin").exists())
    clean_oracle(root, scratch, "point before-sidecar", env=env)


def authoritative_initial(scratch):
    root = scratch / "authoritative-initial"
    env = {"NIFT_INFO_PACK_THRESHOLD": "4"}
    make_project(root, pages=6)
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p4", env=env)
    check("authoritative initial: cancel exit", rc == 130, out[-300:])
    check("authoritative initial: marker released", not marker(root), out)
    failed, pending = pending_names(root)
    check("authoritative initial: no huge pending list needed (metadata carries progress)", not pending, pending)
    cache_exists = (root / ".nift/public/page-cache.bin").exists()
    check("authoritative initial: placeholder base committed", cache_exists)
    rc, out = run(root, "build", env=env)
    check("authoritative initial: resume builds only unfinished pages",
          rc == 0 and "built p1" not in out and "built p4" in out and "built p6" in out, out)
    rc, out = run(root, "build", env=env)
    check("authoritative initial: settles clean", rc == 0 and "up to date" in out, out)
    clean_oracle(root, scratch, "authoritative initial", env=env)

    # Same on an ordinary initial build (no --all): placeholders represent the
    # missing metadata for unfinished pages.
    root = scratch / "authoritative-initial-ordinary"
    env = {"NIFT_INFO_PACK_THRESHOLD": "4"}
    make_project(root, pages=6)
    rc, out, _ = start_paused(root, ["build"], "page-start:p4", env=env)
    check("authoritative initial ordinary: cancel exit", rc == 130, out[-300:])
    check("authoritative initial ordinary: marker released", not marker(root), out)
    check("authoritative initial ordinary: placeholder base committed", (root / ".nift/public/page-cache.bin").exists())
    rc, out = run(root, "build", env=env)
    check("authoritative initial ordinary: resume builds only unfinished pages",
          rc == 0 and "built p1" not in out and "built p4" in out and "built p6" in out, out[-500:])
    check("authoritative initial ordinary: recovery folded page-cache delta",
          not (root / ".nift/public/page-cache-delta.bin").exists())
    rc, out = run(root, "build", env=env, )
    check("authoritative initial ordinary: settles clean", rc == 0 and "up to date" in out, out[-300:])
    stats = {"NIFT_TARGETED_STATS": "1", "NIFT_PACK_STATS": "1", **env}
    rc, out = run(root, "build", "p1", env=stats)
    check("authoritative initial ordinary: targeted stays partial after recovery",
          rc == 0 and "partial=1" in out and "pack_materialized=0" in out, out[-300:])
    clean_oracle(root, scratch, "authoritative initial ordinary", env=env)

    # Forced clean authoritative rebuild: completed pages keep metadata/delta,
    # unfinished pages are pending, and the next ordinary build resumes only
    # those pending pages.
    root = scratch / "authoritative-forced"
    env = {"NIFT_INFO_PACK_THRESHOLD": "4"}
    make_project(root, pages=6)
    run(root, "build", "--all", env=env)
    time.sleep(2.2)
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3", env=env)
    check("authoritative forced: cancel exit", rc == 130, out[-300:])
    check("authoritative forced: marker released", not marker(root), out)
    check("authoritative forced: pending pages recorded", pending_names(root)[1] == {"p3", "p4", "p5", "p6"}, pending_names(root))
    rc, out = run(root, "build", env=env)
    check("authoritative forced: resume builds pending only",
          rc == 0 and "built p3" in out and "built p6" in out and "built p1" not in out and "built p2" not in out, out[-500:])
    rc, out = run(root, "build", env=env)
    check("authoritative forced: settles clean", rc == 0 and "up to date" in out, out[-300:])
    clean_oracle(root, scratch, "authoritative forced", env=env)


def repeated_and_changes(scratch):
    root = scratch / "repeated"
    make_project(root, pages=8)
    rc, out = run(root, "build", "--all")
    check("repeated: baseline", rc == 0, out)
    for signame, pause in (("first", "page-start:p3"), ("second", "page-start:p6")):
        for i in range(1, 9):
            write(root, f"content/p{i}.html", f"{signame}-p{i}")
        rc, out, _ = start_paused(root, ["build"], pause)
        check(f"repeated {signame}: cancelled", rc == 130, out[-300:])
        check(f"repeated {signame}: no marker", not marker(root), out)
    # Changes between cancellation and resumption: source, template, new page,
    # removed page, and dependency change.
    write(root, "content/p5.html", "changed-after-cancel-p5")
    write(root, "templates/t.html", "<article>$[title]</article>@content")
    write(root, "data/shared.txt", "dep-v1")
    write(root, "content/p6.html", 'change6-@input("data/shared.txt")')
    write(root, "content/p9.html", "new-page-9")
    tr = json.loads((root / ".nift/tracked.json").read_text())
    tr["tracked"].append({"name": "p9", "title": "P9", "template": "templates/t.html"})
    (root / ".nift/tracked.json").write_text(json.dumps(tr))
    rc, out = run(root, "build")
    check("repeated: resume with changes succeeds", rc == 0, out[-500:])
    rc, out = run(root, "build")
    check("repeated: settles clean", rc == 0 and "up to date" in out, out[-300:])
    clean_oracle(root, scratch, "repeated and changes")

    # Missing/corrupted completed output must not be trusted as up to date.
    root = scratch / "broken-output"
    make_project(root, pages=4)
    run(root, "build", "--all")
    for i in range(1, 5):
        write(root, f"content/p{i}.html", f"fresh-{i}")
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p4")
    check("broken output: cancelled", rc == 130, out[-300:])
    (root / "public/p2.html").unlink()
    # Page metadata corruption/truncation must force a rebuild; arbitrary
    # output-byte corruption is outside modified-mode detection (documented).
    info = root / ".nift/public/p1.info.json"
    info.chmod(0o600)
    info.write_text("{truncated")
    rc, out = run(root, "build")
    check("broken output: resume repairs missing output and corrupted metadata",
          rc == 0 and "built p1" in out and "built p2" in out and "built p4" in out, out[-500:])
    clean_oracle(root, scratch, "broken output")

    # Damaged failed/pending metadata falls back conservatively.
    root = scratch / "damaged-list"
    make_project(root, pages=4)
    run(root, "build", "--all")
    for i in range(1, 5):
        write(root, f"content/p{i}.html", f"dmg-{i}")
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3")
    check("damaged list: cancelled", rc == 130, out[-300:])
    failed_path = root / ".nift/failed.json"
    failed_path.chmod(0o600)
    failed_path.write_text('{"failed": ["p1"], "pending": "torn"}')
    rc, out = run(root, "status")
    check("damaged list: status reports conservative work", rc == 0 and ("need rebuilding" in out or "need" in out), out[-300:])
    rc, out = run(root, "build")
    check("damaged list: build recovers conservatively", rc == 0, out[-300:])
    clean_oracle(root, scratch, "damaged list")


def failures_and_hooks(scratch):
    # Failed page plus a later pending page.
    root = scratch / "failed-pending"
    make_project(root, pages=4, threads=1)
    run(root, "build", "--all")
    write(root, "content/p1.html", '<p>bad</p>@input("data/missing.txt")')
    write(root, "content/p2.html", "ok2")
    write(root, "content/p3.html", "ok3")
    write(root, "content/p4.html", "ok4")
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3")
    check("failed+pending: cancelled", rc == 130, out[-300:])
    failed, pending = pending_names(root)
    check("failed+pending: failed page preserved", "p1" in failed, (failed, pending))
    check("failed+pending: pending page preserved", "p3" in pending and "p4" in pending, (failed, pending))
    write(root, "content/p1.html", "fixed1")
    rc, out = run(root, "build")
    check("failed+pending: fix resumes both failed and pending",
          rc == 0 and "built p1" in out and "built p3" in out and "built p4" in out, out[-500:])
    check("failed+pending: list cleared", not (root / ".nift/failed.json").exists())
    clean_oracle(root, scratch, "failed+pending")

    # Hook cancellation: interruptible Nift sleep, busy loop, and external
    # process (must be terminated without orphaning).
    for label, hook, check_stray in (
        ("sleep", "sleep(5000)\n", None),
        ("busy", "while(true){}\n", None),
        ("external", 'run("sh","-c","sleep 23")\n', ("sh", "sleep 23")),
    ):
        root = scratch / f"hook-{label}"
        make_project(root, pages=1, hooks={"pre-build": "scripts/hook.f"})
        (root / "scripts").mkdir(exist_ok=True)
        (root / "scripts/hook.f").write_text(hook)
        p = subprocess.Popen([NIFT, "build", "--all"], cwd=root, text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(0.35)
        t0 = time.monotonic()
        p.send_signal(signal.SIGINT)
        try:
            out, err = p.communicate(timeout=6)
        except subprocess.TimeoutExpired:
            p.kill(); out, err = p.communicate()
            check(f"hook {label}: responsive cancellation", False, "hung")
            continue
        elapsed = time.monotonic() - t0
        check(f"hook {label}: responsive cancellation", elapsed < 2.5, elapsed)
        check(f"hook {label}: cancelled cleanly", p.returncode == 130 and not marker(root), out + err)
        if check_stray:
            # No leftover test process (exact pattern avoids unrelated user jobs).
            ps = subprocess.run(["pgrep", "-af", "sh -c sleep 23"], capture_output=True, text=True)
            check(f"hook {label}: no orphan external process", not ps.stdout.strip(), ps.stdout)
        (root / "scripts/hook.f").write_text('print("ok")\n')
        rc, out = run(root, "build")
        check(f"hook {label}: resumable after hook cancellation", rc == 0, out[-300:])
        clean_oracle(root, scratch, f"hook {label}")

    # Repeated targeted/global coordination: pending global work survives a
    # targeted build, and targeted unfinished work is recorded.
    root = scratch / "targeted-coordination"
    make_project(root, pages=6)
    run(root, "build", "--all")
    for i in range(1, 7):
        write(root, f"content/p{i}.html", f"coord-{i}")
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3")
    check("targeted coordination: global cancelled", rc == 130, out[-300:])
    failed, pending = pending_names(root)
    check("targeted coordination: global pending", pending == {"p3", "p4", "p5", "p6"}, pending)
    rc, out = run(root, "build", "p1")
    check("targeted coordination: targeted build succeeds", rc == 0, out[-300:])
    check("targeted coordination: targeted build kept global pending",
          pending_names(root)[1] == {"p3", "p4", "p5", "p6"}, pending_names(root))
    rc, out = run(root, "build")
    check("targeted coordination: global resume does not rebuild p1",
          rc == 0 and "built p3" in out and "built p1" not in out, out[-500:])
    clean_oracle(root, scratch, "targeted coordination")

    root = scratch / "targeted-cancel"
    make_project(root, pages=5)
    run(root, "build", "--all")
    for i in range(1, 6):
        write(root, f"content/p{i}.html", f"tc-{i}")
    rc, out, _ = start_paused(root, ["build", "p1", "p2", "p3"], "page-start:p2")
    check("targeted cancellation: exit", rc == 130, out[-300:])
    failed, pending = pending_names(root)
    check("targeted cancellation: unfinished targets pending", pending == {"p2", "p3"}, pending)
    rc, out = run(root, "build", "p2")
    check("targeted cancellation: rerun removes completed target from pending",
          rc == 0 and pending_names(root)[1] == {"p3"}, (out[-300:], pending_names(root)))
    rc, out = run(root, "build")
    check("targeted cancellation: global resumes remaining only",
          rc == 0 and "built p3" in out and "built p1" not in out and "built p2" not in out, out[-500:])
    clean_oracle(root, scratch, "targeted cancellation")

    # Forced-clean negative control: completed work survives, and a pending
    # page is actually rebuilt (proved by a per-page hook side effect).
    root = scratch / "pending-negative-control"
    make_project(root, pages=4, hooks={"pre-build": "scripts/hook.f"})
    (root / "scripts").mkdir(exist_ok=True)
    (root / "scripts/hook.f").write_text(
        'x := run("sh","-c","echo rebuilt >> hook.log")\nprint("hook-ok")\n')
    rc, out = run(root, "build", "--all")
    check("negative control: baseline", rc == 0, out)
    (root / "hook.log").write_text("")
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3")
    check("negative control: cancelled forced clean build", rc == 130, out[-300:])
    log_after_cancel = (root / "hook.log").read_text().splitlines()
    check("negative control: p1/p2 completed before cancel", len(log_after_cancel) == 2, log_after_cancel)
    failed, pending = pending_names(root)
    check("negative control: clean unfinished pages recorded pending", pending == {"p3", "p4"}, pending)
    rc, out = run(root, "build")
    log_after_resume = (root / "hook.log").read_text().splitlines()
    check("negative control: resume rebuilds exactly pending forced-clean pages",
          rc == 0 and len(log_after_resume) == 4, out[-400:] + str(log_after_resume))
    clean_oracle(root, scratch, "pending negative control")

    # Optional content and recovery-during-recovery behaviour.
    root = scratch / "optional"
    make_project(root, pages=3, optional_content=True)
    (root / "content/p2.html").unlink()
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3")
    check("optional: cancelled", rc == 130, out[-300:])
    rc, out = run(root, "build")
    check("optional: resumes", rc == 0, out[-300:])
    rc, out = run(root, "build")
    check("optional: settles", rc == 0 and "up to date" in out, out[-300:])
    clean_oracle(root, scratch, "optional")

    # Interruption during recovery itself retains conservative crash evidence.
    root = scratch / "during-recovery"
    make_project(root, pages=4)
    run(root, "build", "--all")
    write(root, "content/p1.html", "recover-1")
    write(root, "content/p2.html", "recover-2")
    (root / ".nift/.unfinished").write_text("stale crash evidence\n")
    rc, out, _ = start_paused(root, ["build", "--repair"], "page-start:p2")
    check("during-recovery: cancelled repair exits cancellation", rc == 130, out[-300:])
    check("during-recovery: stale marker retained", marker(root), out[-300:])
    rc, out = run(root, "build")
    check("during-recovery: plain build recovers automatically",
          rc == 0 and "Recovering automatically" in out and not marker(root), out[-400:])
    clean_oracle(root, scratch, "during recovery")

    # A second interruption forces immediate termination and leaves the
    # conservative crash marker for the next ordinary build.
    root = scratch / "double-signal"
    make_project(root, pages=4)
    ready = root.parent / "double-ready"
    env = dict(os.environ, NIFT_TEST_PAUSE_AT="page-start:p2",
               NIFT_TEST_PAUSE_READY=str(ready), NIFT_TEST_PAUSE_MS="15000",
               NIFT_TEST_HOLD_CANCEL_MS="5000")
    p = subprocess.Popen([NIFT, "build", "--all"], cwd=root, env=env, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    for _ in range(1000):
        if ready.exists() or p.poll() is not None:
            break
        time.sleep(0.01)
    check("double signal: reached pause", ready.exists())
    p.send_signal(signal.SIGINT)
    time.sleep(0.2)
    if p.poll() is None:
        p.send_signal(signal.SIGINT)
    try:
        out, err = p.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        p.kill(); out, err = p.communicate()
        check("double signal: terminates promptly", False, "hung")
    ready.unlink(missing_ok=True)
    check("double signal: exits cancellation status", p.returncode == 130, out[-300:] + err[-300:])
    check("double signal: conservative marker retained", marker(root), out[-300:])
    rc, out = run(root, "build")
    check("double signal: next build recovers automatically",
          rc == 0 and "Recovering automatically" in out and not marker(root), out[-400:])
    clean_oracle(root, scratch, "double signal")

    # Concurrent build protection while a cancellable build holds the lock.
    root = scratch / "concurrent"
    make_project(root, pages=4)
    ready = root.parent / "concurrent-ready"
    env = dict(os.environ, NIFT_TEST_PAUSE_AT="page-start:p3",
               NIFT_TEST_PAUSE_READY=str(ready), NIFT_TEST_PAUSE_MS="15000")
    p = subprocess.Popen([NIFT, "build", "--all"], cwd=root, env=env, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    for _ in range(1000):
        if ready.exists() or p.poll() is not None:
            break
        time.sleep(0.01)
    rc2, out2 = run(root, "build")
    check("concurrent: second build refused while live", rc2 == 1 and "another build appears to be running" in out2, out2[-300:])
    p.send_signal(signal.SIGINT)
    out, err = p.communicate(timeout=15)
    ready.unlink(missing_ok=True)
    check("concurrent: first cancels cleanly", p.returncode == 130 and not marker(root), out + err)
    rc, out = run(root, "build")
    check("concurrent: build allowed after cancellation", rc == 0, out[-300:])
    clean_oracle(root, scratch, "concurrent")


def resume_shapes(scratch):
    # Initial project build (ordinary `build`, no --all): interrupted before
    # any page completes; missing metadata drives the resume.
    root = scratch / "initial-ordinary"
    make_project(root, pages=4)
    rc, out, _ = start_paused(root, ["build"], "page-start:p1")
    check("initial ordinary: cancelled", rc == 130 and not marker(root), out[-300:])
    rc, out = run(root, "build")
    check("initial ordinary: resumes missing outputs", rc == 0 and "built p1" in out and "built p4" in out, out[-400:])
    clean_oracle(root, scratch, "initial ordinary")

    # Global incremental: completed dirty pages kept; shared template changes
    # between cancellation and resume invalidate all dependents.
    root = scratch / "global-template"
    make_project(root, pages=5)
    run(root, "build", "--all")
    for i in range(1, 6):
        write(root, f"content/p{i}.html", f"g-{i}")
    rc, out, _ = start_paused(root, ["build"], "page-start:p3")
    check("global incremental: cancelled", rc == 130 and not marker(root), out[-300:])
    check("global incremental: completed p1/p2 stale-safe", (root / "public/p2.html").read_text() == "P2|g-2")
    write(root, "templates/t.html", "<section>$[title]</section>@content")
    rc, out = run(root, "build")
    check("global incremental: template change forces dependents on resume",
          rc == 0 and "built p1" in out and "built p5" in out, out[-500:])
    rc, out = run(root, "build")
    check("global incremental: settles clean", rc == 0 and "up to date" in out, out[-300:])
    clean_oracle(root, scratch, "global incremental template")

    # Tracking deletion after cancellation: pending entry is pruned and the
    # resume converges to a clean project without the removed page.
    root = scratch / "tracking-delete"
    make_project(root, pages=5)
    run(root, "build", "--all")
    for i in range(1, 6):
        write(root, f"content/p{i}.html", f"del-{i}")
    rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3")
    check("tracking delete: cancelled", rc == 130, out[-300:])
    failed, pending = pending_names(root)
    check("tracking delete: pending includes removed later", pending == {"p3", "p4", "p5"}, pending)
    rc, out = run(root, "rm", "p4")
    check("tracking delete: rm succeeds after graceful cancel", rc == 0, out[-300:])
    check("tracking delete: rm prunes pending entry", pending_names(root)[1] == {"p3", "p5"}, pending_names(root))
    rc, out = run(root, "build")
    check("tracking delete: resume builds remaining pending only",
          rc == 0 and "built p3" in out and "built p5" in out and "built p1" not in out, out[-500:])
    clean_oracle(root, scratch, "tracking delete")


def modes_matrix(scratch):
    for mode in ("modified", "hash", "hybrid", "hybrid-exp"):
        root = scratch / f"mode-{mode}"
        make_project(root, pages=4, mode=mode, threads=2)
        rc, out, _ = start_paused(root, ["build", "--all"], "page-start:p3")
        check(f"mode {mode}: cancel", rc == 130, out[-300:])
        check(f"mode {mode}: marker released", not marker(root), out)
        rc, out = run(root, "build")
        check(f"mode {mode}: resume", rc == 0, out[-400:])
        rc, out = run(root, "build")
        check(f"mode {mode}: settles", rc == 0 and "up to date" in out, out[-300:])
        clean_oracle(root, scratch, f"mode {mode}")


def main():
    with tempfile.TemporaryDirectory(prefix="nift-cancel-resume-") as td:
        scratch = Path(td)
        cancel_basic(scratch)
        pause_points(scratch)
        authoritative_initial(scratch)
        repeated_and_changes(scratch)
        resume_shapes(scratch)
        failures_and_hooks(scratch)
        modes_matrix(scratch)
    if fails:
        print(f"v4.24 cancellation/resume: {len(fails)} of {checks} checks FAILED")
        for f in fails[:20]:
            print("  -", f)
        return 1
    print(f"PASS v4.24 cancellation/resume: {checks} checks")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
