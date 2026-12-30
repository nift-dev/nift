# Independent review record (v4.25 checkpoint candidate)

Three independent reviewer contexts (separate sessions, read-only repository
access, disposable fixtures) reviewed candidate `1cb6ea03` before the fixes in
`88a84b1f`/`e03bc979`. The reviews reproduced defects independently rather than
accepting prior handover claims. Self-review by the implementing session is not
described here as independent certification.

## Review 1 — Cache correctness and security

Confirmed and resolved:

1. **Inputs changing during execution were not revalidated before publication
   (High).** A task racing an input edit published artifacts under the
   pre-execution key. Fixed by recomputing the complete fingerprint after
   successful process execution and before output collection/publication; a
   changed key fails conservatively without manifest/state publication.
   Regression: `test_review_cache_regressions` input-race case.
2. **Input directory existence/empty directories absent from key (High).**
   Added directory entries (including empty directories) to input collection,
   key identity and state; recursion records directories.
3. **Toolchain capture overflow produced nondeterministic/colliding probe
   fingerprints (High).** Replaced bounded in-memory capture with temp-file
   output streamed through SHA-256 (size + digest + status), removing the
   1 MiB clearing race. Regression: 1.1 MB toolchain probe A/B/A.
4. **Input executable/mode bits ignored (Medium).** Input entries now record
   and key file/directory permission modes. Regression: chmod 755 -> 644
   changes behavior and is not a cache hit.
5. **Malformed manifests accepted missing/wrong-type fields/mode (Medium).**
   Strict schema/integer/range/type checks now cover schema, duration, exit
   code, output mode (required for files), size/digests, symlink fields and
   flags; verify/locked maintenance validation rejects them. Regression variants
   added for missing mode, fractional schema/duration, wrong platform, etc.
6. **Prune scope/refcount/failure-gating/`--max-bytes 0` semantics (Medium).**
   Reference counting now counts each unique object once per manifest;
   namespace-local pruning accounts current-namespace storage/objects rather
   than global totals; automatic prune runs only on successful non-cancelled
   invocations (routing away from legacy fast path when a limit is configured);
   explicit `--max-bytes 0` means unlimited; status reports current-namespace
   entries/objects; documentation clarifies best-effort per-namespace limits.
7. **Windows/portable path normalisation gaps (Medium static finding).**
   Relative-path normalisation now rejects colon, control bytes, trailing
   dot/space components and Windows device names; private-path and glob
   comparisons are case-insensitive on Windows; manifest/state paths are
   strictly checked. Native Windows CI runs the portable task suite.
8. **Custom cache directory inside recursive project scans (Medium).** Resolved
   cache root is excluded from recursive input/output scans and manifest
   restoration; explicit cache-dir inputs are rejected. Regression: cache dir
   inside `src/**` no longer self-invalidates.
9. **`envInputs` unset vs literal `<unset>` collision (Low).** Framed hashes use
   distinct set/unset tags; regression added.
10. **Stale output after task-state loss (Low/documented limitation).** Stale
    removal remains conservative based on recorded previous local state; docs
    now state that deleting `.nift/tasks` leaves unknown files untouched.
11. **`task-memory-budget-mb: 0` disagreement (Low).** Validation now accepts 0
    as unlimited, matching docs/scheduler.
12. **Script cache key runtime identity (Low).** Added a script-runtime
    compatibility domain to script task keys/config identity.
13. **TOCTOU note (Low).** Documented trusted-workspace assumption for local
    adversarial same-user mutation; ordinary symlink/traversal escapes remain
    blocked.

## Review 2 — Concurrency, scheduling and CLI

Confirmed and resolved:

1. **Cancellation after child exit still persisted success state/report
   (High).** Added cancellation checks before/after collection, stale removal,
   publication, state write and restore; cancelled tasks remove state and never
   report success. Regression: cancellation during 128 MiB output hashing.
2. **Concurrent symlink restoration raced and invalidated valid entries
   (High).** Symlinks are staged as unique per-process temporary links and
   renamed atomically; regular restore staging already process-unique.
   Regression: 10-way concurrent restore of 80 symlinks all cache-hit with one
   producer execution.
3. **Legacy foreground task ignored signals indefinitely (High).** Foreground
   signal handling now distinguishes stop/continue from cancellation, forwards
   the first termination signal, escalates on a second signal or after a
   bounded grace period, and returns the original signal status. Blocking wait
   is retained normally (no latency regression). Regression: stubborn
   `trap ''` legacy task exits 143 and child is gone.
4. **Automatic prune maintenance-lock wait was uninterruptible (High).**
   `prune`/`clean`/`verify` accept cancellation callbacks through lock waits and
   scans; auto-prune is cancellable. Regression: held maintenance lock +
   SIGINT exits 130 promptly.
5. **Auto-prune ran after failed/cancelled invocations (Medium).** Gated on
   invocation success and non-cancellation; docs aligned.
6. **Prune duplicate-object refcount leak (Medium).** Fixed via unique
   per-manifest reference increments; regression verifies object removal.
7. **Missing manifest file mode restored as mode 000 (Medium).** Strict
   manifest validation/fallback; regression in adversarial manifest tests.
8. **Interrupted restore temp debris was cached/propagated (Medium).** Restore
   temp names are excluded and cleaned during output collection/restoration;
   regression inserts stale debris and verifies exclusion.
9. **Resource scheduling could starve a large ready task (Medium).** Ready
   scheduling stops at the first resource-blocked task instead of bypassing it
   with later small tasks. Regression checks queue latency under memory budget.
10. **`nift run task arg` where arg matched another task changed legacy
    semantics (Medium).** Restored strict single-task forwarding; multiple
    roots now require explicit `nift run --roots task1 task2`. Docs/tests
    updated.
11. **Verify did not lock against maintenance (Low/Medium).** Verify takes the
    shared maintenance lock; prune/clean require exclusive and cannot create
    false corruption reports.
12. **Inputs-only uncached task never skipped (Low).** `incremental_eligible`
    includes inputs; regression verifies up-to-date skip.
13. **Blocked/skipped nodes reported exit_code 0 (Low).** Explicit nonzero
    exit codes for blocked/skipped/cancelled nodes; regression added.
14. **Failure-record timestamp race (Low).** `wait_begin` sampled before lock
    attempt; conservative re-execution remains safe.
15. **macOS/FreeBSD process-tree cancellation risk (static).** Task processes
    now run in their own process group and non-Linux POSIX tree termination
    kills the process group; portable test exercises cancellation on macOS and
    FreeBSD CI.

## Review 3 — Website isolation and documentation

Confirmed and resolved:

1. Inputs-only docs/code mismatch; stale output/prune/dry-run/toolchain scope
   documentation reconciled with implementation.
2. Shared-cache prune scope and `--max-bytes 0` behavior corrected and
   documented as best-effort per namespace.
3. `nift cache --cache-dir PATH` now defaults to `status`; syntax documented.
4. `task-memory-budget-mb: 0` accepted and documented.
5. Automatic prune failure/cancellation/legacy scope documented and implemented.
6. Dry-run toolchain probe behavior documented (probes treated as unknown and
   reported `toolchain-changed`).
7. Website Tasks documentation: 15 pages now cover overview/getting started,
   named tasks, graphs, inputs/outputs, caching, artifacts/restoration, shared
   caches/worktrees, parameters, scheduling, diagnostics, cache management, CI,
   security/portability/limitations and reference; all tracked, built, linked,
   included in sitemap/llms.txt/agents.md, and reachable from the Tasks sidebar
   group, desktop/mobile header link and docs landing page.
8. Recursive reason emitted; website reference list matches implementation.
9. Ordinary website isolation independently verified (identical file syscalls;
   zero task-cache/state references; build/rebuild/targeted/modes/VM smoke and
   crash recovery passed).

## Fix and regression traceability

The fixes landed in `88a84b1f` (product, tests and docs), with cross-platform
test portability in `e03bc979`/`c6cfa63d`; the certified product/test revision
is `c6cfa63d`. Traceability from review items to implementation and regression
coverage:

| Review context / findings | Fix commit(s) | Principal regression coverage |
|---|---|---|
| Cache 1–4, 5–7, 8–9, 11–13 (input races, directory/mode keys, toolchain streaming, strict manifests, prune scope/refcounts/zero limit, path/cache-dir/`envInputs`/memory-limit/runtime-domain fixes) | `88a84b1f` | `tests/v425_task_runner.py::test_review_cache_regressions`, `test_cache_corruption_security`, `test_adversarial_manifests_and_secrets`, `test_cache_management_and_leaks`, `test_automatic_cache_limit_prune`, `test_more_cache_security_and_params`; `tests/v425_task_runner_crossplatform.py::test_basic_workflow_and_cache`, `test_graph_parameters_and_env`, `test_unicode_mode_and_manifest_corruption` |
| Scheduler/CLI 1–15 (cancellation persistence, symlink staging, legacy signal escalation, maintenance cancellation, auto-prune gating, strict manifest mode, restore debris, fairness, single-task forwarding/`--roots`, verify lock, inputs-only skip, exit codes, process-group cancellation) | `88a84b1f`, `e03bc979`, `c6cfa63d` | `tests/v425_task_runner.py::test_review_scheduler_regressions`, `test_scheduler_stress_and_cancellation_edges`, `test_empty_directory_and_waiting_cancellation`, `test_cancellation`, `test_shared_worktrees_and_dedup`, `test_graph_scheduling`, `test_dry_run_explain_graph`; cross-platform `test_input_race_and_cancellation`, `test_shared_cache_and_dedup`, `test_legacy_fast_path`; native CI v4.4/v4.5 runs `52689318130` |
| Website/docs 1–9 (schema/limitations reconciliation, prune semantics, cache-dir default, zero budgets, dry-run toolchain behavior, 15 Tasks pages and migration examples, reason/reference alignment, isolation audit) | `88a84b1f`, `3cfeb758`, release-prep docs | `docs/TASKS.md`, website `content/docs/tasks/*.html`, `website-isolation.md`, `test_website_isolation`; website syscall tests/audit retained in `website_100k_syscall_*.txt` and `website_isolation/` |

All items were reproduced before fixing; reviewer sessions were separate
read-only contexts and are not the implementing session. The final source and
test trees are recorded in `release-candidate-verification.md`.
