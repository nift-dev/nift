# Independent Review A — Correctness and Security (v4.26 R26.1)

Date: 2027-01-02
Reviewer scope: distributed scheduling, persistence, leases, cache isolation, artifact validation, concurrency, filesystem/watch behaviour.

## 1. Final re-review identity (frozen candidate)

- Repository/worktree: `/home/nick/Repositories/nift/v426-work/dev`
- Frozen commit: `86f6f24477ebdf94b378d325f58d14f22b21318f`
- Tree: `d1bd515048f3dd1a31697ac8f107aa37dc9bcb51`
- Prior freezes: `0b01075ecb554e8a9374e22e86da35ad74818ac6` (tree `84bfcf88...`, annotation-only) and `1cf151e1e385562f5eabfac958c0cacfd935c00f` (tree `2f616a65...`)
- Base candidate: `fee56f760110f9fa8a3c9dac9e21994d2f0bd8ac`
- Final artifact contract:
  - Linux executable SHA-256: `27d2530f4a462866eeee7a99652aba7cbfe24e44e4373c0658887d915aedb426`
  - Linux archive SHA-256: `cfa310694ed8c0c8a7f6c2913db82e11071123990b751d58538d72ec27f2b326`
  - Earlier executable-identical freeze executable `8fa0813d...`, archive `dccbff59...` (historical)
- Source SHA-256 values on final commit:
  - `tools/distributed_coordinator.py`: `322433b1df0bbd97cbdf432ac2059b74a07f473a3e04fe955103add0f9c97ad1` (unchanged)
  - `src/tasks/TaskRunner.cpp`: `973331af23ae20ad76ae1f8c025c6b7a6094d5dd2629e5c012cd09cc65dc231b`
  - `src/tasks/TaskDistributed.cpp`: `762c8a3a48620483d1b0bdbab15016ac4d259eb45b70c3b5f5fb5ee80d6ab672`
  - `src/tasks/TaskFiles.cpp`: `d18afdc08566a0a6ea503d2afbd8c342daf32d1e567eae6825475ec6abc5673e`
  - `tests/v426_scalability.py`: `9c608484ed7309c5fde81db6e71a29179b36939241cd7260026d422900d4d7de` (unchanged)
  - `tests/v426_adversarial.py`: `a25275453ae1f4abdcbf4383121ef71e4f7ca470930fd60b1973be1263075741` (unchanged)
- Diff `0b01075e..86f6f244` is limited to `src/tasks/TaskFiles.cpp` (+2/-1): `match_pattern_with_ancestors` stores `raw_segments = split_segments(path)` before taking `string_views(raw_segments)`, fixing a dangling-view temporary. Prior `1cf151e1..0b01075e` was annotation-only (`TaskRunner.cpp:8228-8229`, `TaskDistributed.cpp:810`).
- Working-tree note: tracked tree matches `86f6f244`; only untracked build temp `src/ProjectRead.o.tmp.3541940` is present. It is not part of the commit/tree or release archive. Final provenance records `tracked_status == ""` and lists that untracked path in `status_porcelain`.
- Extracted final archive binary verified independently: `27d2530f...`; `dev/nift` matches. Final provenance records commit `86f6f244...`, tree `d1bd5150...`, archive `cfa31069...`, binary `27d2530f...`.

No source files were modified during this review. Temporary verification artifacts were confined to `/tmp`.

## 2. Final verdict

**APPROVE for final freeze `86f6f24477ebdf94b378d325f58d14f22b21318f` — no release-blocking correctness or security issue remains in the reviewed frozen candidate.**

The four blockers from the first review are resolved and independently verified below. Freeze `0b01075e` was annotation-only and executable-identical; final freeze `86f6f244` fixes a genuine dangling `string_view` temporary in exclusion ancestor matching, verified correct with no remaining similar sites. Remaining items are non-blocking test/evidence-publication limitations.

## 3. Resolution of prior blocking findings

### F1 — RESOLVED: nested workspace `.nift/project.json` inotify coverage

File: `src/tasks/TaskRunner.cpp:8066-8076`

The final code now calls `add_dir(child)` for every discovered `.nift` directory at any depth, then disables recursion:

```cpp
if (name == ".nift") {
    add_dir(child);
    it.disable_recursion_pending();
    continue;
}
```

This restores non-recursive watches on nested workspace metadata directories such as `apps/a/.nift` (catching in-place `project.json` changes) while still avoiding recursive watches of internal task-state/cache subtrees under `.nift/tasks` and `.nift/task-cache`. Root `.nift/config.json` remains covered by the root `.nift` watch.

Regression coverage added: `test_watch_nested_workspace_project_metadata_change` (`tests/v426_adversarial.py`), which edits nested `apps/a/.nift/project.json` and verifies the executing task definition updates. Independently reran both new watch tests with the extracted exact archive binary (`8fa0813d...`): both pass. Full adversarial suite on the exact extracted binary: **15 passed, 0 failed**.

Residual non-blocking test note: the watch tests do not assert that inotify (rather than polling fallback) was actually used; on hosts with exhausted inotify watches they can pass via polling. The code path itself is now correct by inspection, and the new test protects against regressions where inotify is active.

### F2 — RESOLVED: exact candidate/evidence bindings

Verified independently:

- Extracted binary from final `release-r261/artifacts/nift-4.26.0-linux-x86_64.tar.gz` hashes to `8fa0813d26dfb22eb33158642a14be311cec9f2fd0f798fc67a47815c2568a92`; final archive hashes to `dccbff59de78b7e7f091b8d446f14adbfe75205cf6f2111306075815b14d0f92`.
- `release-provenance-linux-x86_64.json` binds commit `0b01075e...`, tree `84bfcf88...`, archive `dccbff59...`, binary `8fa0813d...`, clean tracked tree (`tracked_status == ""`; untracked build temp only in `status_porcelain`), and matching build-environment git identity.
- All 9 gates in `release-r261/evidence/evidence.json` (`website_generator_performance`, `website_generator_memory`, `task_runner_performance`, `task_runner_correctness`, `distribution_certification`, `cern_prepared_exact_artifact`, `distributed_execution_certification`, `large_website_scaling_exact`, `infrastructure_cleanup`) are bound to final commit `0b01075e...`, final archive `dccbff59...`, executable `8fa0813d...`, and marked `passed`.
- `R261_EXECUTABLE_IDENTICAL_COMMIT_RECONCILIATION.md` (also copied under `evidence/files/`) documents the source-only freeze, byte-identical executable, archive mtime hash change, unchanged coordinator source hash, and why reused website/coordinator measurements remain valid; CERN prepared-input and distribution certification were rerun under `0b01075e...`. Website certificate metadata still names `1cf151e1` as historical candidate commit, explicitly reconciled to the identical `8fa0813d` executable and final provenance.
- `coordinator_heartbeat_r261.json`, `coordinator_heterogeneous_r261.json` and `coordinator_lock_contention_r261.json` record `coordinator_commit: 1cf151e1...` and `coordinator_sha256: 322433b1...`, matching the unchanged reviewed coordinator service source for `0b01075e`.
- `watch_profile_responsiveness_r261.json` records `nift_sha256: 8fa0813d...`; executable-identical reuse reconciled by the note.
- Dedicated-host `website_cert_linode_r261.json` records candidate binary `8fa0813d...`, baseline binary `505eecf1...`, all verification flags true, and summary ratios within the 3% budget (max wall 1.01089, max CPU 1.020379, max RSS 1.013053, max CI95 half 2.298%).
- `distribution_certification.json`, `cern_prepared_exact.json`, `task_runner_perf_r261_local.json`, and collected logs bind to the final commit/binary hashes where rerun or via the executable-identical reconciliation; logs report 890/890 v4.26, 718/718 v4.25, 95/95 cross-platform, 10/10 scalability, 15/15 adversarial.

### F3 — RESOLVED: bounded `_top_heap`; unused `_seen_group_keys` removed

File: `tools/distributed_coordinator.py:299-309, 978-981`

`_seen_group_keys` is removed. `_compact_top_heap()` rebuilds `_top_heap` from current non-empty `pending_heaps` group tops and is invoked in `lease_next()` whenever `len(_top_heap) > max(1000, 4 * len(pending_heaps) + 1000)`; stale top pops are also counted. Focused stress check confirmed `_top_heap` stays within the expected bound while sparse selection proceeds. Selection semantics remain validated by the reference fuzz below.

### F4 — RESOLVED: `_journal_records` initialized from replayed journal events

File: `tools/distributed_coordinator.py:416-417`

During `load_state()`, journal records with `record_seq > self._journal_seq` now add `len(payload["events"])` to `self._journal_records`. Focused restart check confirmed two persisted journal events replay to `jobs == {a,b}`, `journal_seq == 2`, `journal_records == 2`. Event-count checkpoint triggering and compaction accounting now include replayed journal history correctly.

## 4. Focused verification rerun on final candidate

All read-only, on final frozen candidate/source:

- Extracted exact archive binary `/tmp/nift-r261-final` = `8fa0813d...`, reports `Nift v4.26.0`.
- New coordinator scalability guards (heterogeneous ordering/constraints, concurrent polling + slow consumer, checkpoint outside lock + journal retention, sustained multi-worker heartbeats): **4/4 PASS**.
- Full adversarial suite on exact extracted archive binary: **15/15 PASS** (including both new watch tests).
- Extended independent reference differential (not just lexical baseline): 200 seeds x 1,000 operations = 200,000 operations covering submit, lease, expire, complete, requeue, priority/criticalPath/caps/project/minCpus mutation, worker re-registration/removal, with post-operation invariant checks for pending index, per-job entry identity, group membership, heap presence and exact brute-force priority ordering: **all PASS**.
- F4 replay accounting check: **PASS**.
- F3 `_top_heap` bound check: **PASS**.
- Evidence/provenance binding consistency check across `evidence.json`, provenance, build environment and reconciliation JSON hashes: **PASS**.

Previously reviewed invariants remain unchanged by the fixes:

- Coordinator eligibility ordering/constraints and recreated/stale group behavior match the reference; per-job entry identity avoids the old stale-key ordering defect.
- Checkpoint snapshot capture under lock, streamed write/fsync outside lock, sequence-based journal retention, deferred transaction checkpointing, failure backoff and lease fencing preserve durability; no acknowledged-job loss path found.
- HTTP responses are built under transaction state lock and serialized/written outside it; response snapshots are shallow copies of records that are replaced rather than mutated in place; broken-pipe handling present.
- Task state JSON streaming/reserve/move writes the same sorted keys/schema and validation; `collect_inputs` no-exclusion and hinted-insertion paths are equivalent to prior filtering/insertion semantics.
- Artifact validation/cache isolation/lease ownership paths unchanged from previously reviewed sound state.

## 5. Remaining non-blocking observations / gaps

- Watch tests can pass through polling fallback if the test host's inotify watches are exhausted; ideally assert inotify mode or report fallback explicitly in a future test enhancement.
- Concurrent checkpoint tests cover one commit during a slow snapshot and direct failure paths; a multi-threaded snapshot+compaction race/failure stress test would further strengthen coverage, though no defect was found in code review, focused tests or 200k-operation fuzz.
- Known non-blocking limitations are already documented in `docs/evidence/release-4.26.0/R26_1_CLOSURE_REPORT.md` (watch polling-fallback idle CPU/latency, checkpoint serialization/compaction scaling with retained jobs, worst-case half-feasible profile mixes, remaining shared-fingerprint targets).
- Four-platform archive/executable hash lists are to be populated after release rehearsal as noted by the requester; this does not affect the code/evidence correctness verdict above.

## 6. Final source-only freeze verification (`0b01075e`)

- `git diff 1cf151e1..0b01075e` changes only:
  - `src/tasks/TaskRunner.cpp:8228-8229`: `[[maybe_unused]]` on `polling_fallback` and `force_scan`.
  - `src/tasks/TaskDistributed.cpp:810`: `[[maybe_unused]]` on `task_timeout`.
- Verified HEAD `0b01075e...`, tree `84bfcf88...`, archive `dccbff59...`; extracted archive binary hash is `8fa0813d...` (byte-identical to the previously reviewed executable), and coordinator source hash remains `322433b1...`.
- Verified final evidence bindings (9/9 gates), provenance, build-environment git identity, reconciliation note, and rerun CERN/distribution records under `0b01075e...`.
- Since the diff contains only warning-suppression attributes with no runtime/logic change and yields a byte-identical executable and unchanged coordinator service, no new correctness or security issue is introduced. No rerun of behavioral suites is required for these annotations; prior `8fa0813d` test results remain exact-binary valid.

## 7. Final executable-changing freeze verification (`86f6f244`)

- `git diff 0b01075e..86f6f244` changes only `src/tasks/TaskFiles.cpp:133-136`:
  `const auto segments = string_views(split_segments(path));` is replaced with:
  ```cpp
  const auto raw_segments = split_segments(path);
  const auto segments = string_views(raw_segments);
  ```
  The previous code created string_views into a temporary vector destroyed at the end of the full expression, so `segments` dangled during exclusion ancestor matching (undefined behaviour; exposed under macOS/libc++). The fix stores the owned string vector for the lifetime of the views.
- Exhaustive `string_views(` usage audit: only three call sites exist in `src/tasks/TaskFiles.cpp` — lines 118, 136 and 621. Lines 118 and 621 already pass a named local vector (`raw_path`); line 136 now passes named `raw_segments`. No other `string_views(temporary)` site remains in `src/`.
- Other temporary-segment calls (`match_segments_strings(pat_segments, split_segments(relative))` at lines 437/1153/1163 and similar) consume the temporary synchronously within the full expression and do not retain views.
- Focused regression check on the final `27d2530f...` binary: `tests/v426_task_runner.py exclusions` — **26 checks passed, 0 failures**. The macOS diagnostic reported 866/866 applicable checks (890 minus 24 baseline-dependent skips when the legacy baseline binary is absent), resolving the prior macOS exclusion failures.
- Final build binding verified independently: archive `cfa31069...` contains executable `27d2530f...`; `dev/nift` matches; coordinator source remains `322433b1...`; final provenance binds commit `86f6f244...`, tree `d1bd5150...` and updated archive/executable. Reconciliation note `R261_EXECUTABLE_IDENTICAL_COMMIT_RECONCILIATION.md` now records the executable-changing fix and states the hosted exact-candidate reruns are being performed against `27d2530f...`; coordinator measurements remain valid because the service source is byte-identical. Full hosted/evidence-manifest refresh is a publication step, not a code-correctness blocker.

## 8. Final verdict statement

**APPROVE for final freeze commit `86f6f24477ebdf94b378d325f58d14f22b21318f` (tree `d1bd515048f3dd1a31697ac8f107aa37dc9bcb51`) / executable `27d2530f4a462866eeee7a99652aba7cbfe24e44e4373c0658887d915aedb426` / archive `cfa310694ed8c0c8a7f6c2913db82e11071123990b751d58538d72ec27f2b326`.** The previously reported F1/F2/F3/F4 blockers are fixed and verified; the final source fix removes a genuine undefined-behaviour dangling-view defect with no remaining similar `string_views` temporary sites, and introduces no new correctness or security issue. No release-blocking correctness or security defect remains in the reviewed scope.
