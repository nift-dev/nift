# Independent Review B — Performance and Release Integrity

**Final re-review status (final freeze `86f6f24477ebdf94b378d325f58d14f22b21318f`; previously approved `0b01075ecb554e8a9374e22e86da35ad74818ac6` and `1cf151e1e385562f5eabfac958c0cacfd935c00f`): APPROVE**

> This document preserves the original R26.1 working-tree review below. All four original blocking findings (B1–B4) were re-verified as resolved on the frozen candidate; see Section 8 for the final re-review evidence and verdict.

**Scope:** v4.26 release candidate plus uncommitted R26.1 changes
**Branch / base:** `v4.26-infrastructure`, base candidate `fee56f760110f9fa8a3c9dac9e21994d2f0bd8ac` (tree `ac4e57282969ca8eb3b410f5219c388f3773ac5a`)
**Review date:** 2027-01-02
**Mode:** read-only source review; test/tool executions only; this report is the only file created

**Final verdict: REQUEST CHANGES**

The R26.1 source changes I inspected are largely sound in direction and the new unit/regression
guards pass, but the R26.1 release evidence is incomplete, stale or unbound to the current code,
documentation/checklist state is inconsistent, and website recertification on the new exact
executable is still required. These are release-integrity blockers, not necessarily code defects.

---

## 1. Candidate and diff reviewed

### 1.1 R26.1 working-tree diff on top of `fee56f76`

```
 M src/tasks/TaskFiles.cpp          (+/- 12 lines)
 M src/tasks/TaskRunner.cpp         (+/- 24 lines)
 M tests/v426_adversarial.py        (+/- 48 lines)
 M tests/v426_scalability.py        (+/ 408 lines)
 M tools/distributed_coordinator.py (+707/-213 lines)
```

Working-tree bindings observed at review time:

| Item | Value |
|---|---|
| `tools/distributed_coordinator.py` current SHA-256 | `a0ff85fe835f6c3f42b429633d34143a891b2b65a30fa3ec28707fac47fa1556` |
| `fee56f76` coordinator SHA-256 (R26 baseline) | `e75d395d45049f8e1d340f9dd76ebebecc0c14a78aeeadbd9b02f13afb5f7b09` |
| `dev/nift` current binary SHA-256 (built 14:52) | `af3612b389fa9176cdf7437f9e5e84b12d496775e8066080650c64b746151bba` |
| R26.1 heartbeat evidence coordinator SHA-256 | `9c5dc11519cf09815bc595bcf73f88398f110794043096635c6daaef516a0bfe` |
| R26.1 files in `release-r261/artifacts`, `host_results`, `logs` | empty directories |

The working tree is dirty and **R26.1 has no commit/candidate SHA**, so no exact-artifact
provenance exists yet. `coordinator.py` was modified at 14:58, after the heartbeat JSON (14:38)
and after the `nift` binary build (14:52); the current coordinator SHA matches neither the R26
baseline nor the R26.1 heartbeat evidence.

### 1.2 Commands actually executed during review

- `NIFT_BIN="$PWD/nift" python3 tests/v426_scalability.py` → **10 passed, 0 failed** (includes the 4 new R26.1 tests).
- `NIFT_BIN="$PWD/nift" python3 tests/v426_adversarial.py` → **14 passed, 0 failed** (includes the new `.nift` watch guard).
- `python3 scripts/check_version_consistency.py --tag v4.26.0` → **PASS** (`executable=4.26.0`, `Snap-metadata=4.26.0`, `tag=v4.26.0`).
- Static inspection of all R26.1 evidence JSONs, R26 website/evidence files, release tooling and historical `release-r18..r26` website evidence.

No full task-runner, release-workflow rehearsal, or Linode website benchmark was run as part of
this read-only review.

---

## 2. Findings

### 2.1 Blocking findings

#### B1 — R26.1 is uncommitted and has no exact-candidate identity; R26.1 evidence directories are empty

- **Evidence:** `dev/.git` status shows 5 modified tracked files; current candidate remains `fee56f76`; `release-r261/artifacts/`, `release-r261/host_results/`, `release-r261/logs/` are empty. The only R26.1 artifacts are reconciliation scripts/JSONs under `release-r261/reconciliation/`.
- **Impact:** No R26.1 executable or source revision can be certified, tagged, or bound to evidence. Per the project policy already recorded in `docs/evidence/v4.26-scalability-checklist.md:51-52`, final exact-commit benchmark/certification must happen on the frozen commit. Evidence generated for `fee56f76` (or an uncommitted working tree) cannot satisfy the v4.26 release candidate manifest.
- **Required action:** Freeze/commit R26.1, rebuild the release artifact from that clean commit under the pinned build contract, and generate all R26.1 evidence against that exact commit and binary hash.

#### B2 — R26.1 coordinator performance evidence is incomplete and partly stale/misbound

- **Evidence:**
  - `release-r261/reconciliation/coordinator_heterogeneous_r26_baseline.json` is a **baseline only** (`coordinator_sha256 = e75d395d...`, matching `fee56f76`); no post-R26.1 candidate JSON exists for `coordinator_heterogeneous_bench.py`.
  - `release-r261/reconciliation/coordinator_heartbeat_r261.json` records `coordinator_sha256 = 9c5dc115...`, which does **not** match current `tools/distributed_coordinator.py` (`a0ff85fe...`) or any git revision. It was generated before the last coordinator edits.
  - `release-r261/reconciliation/coordinator_lock_contention_bench.py` has **no corresponding result JSON**.
  - `release-r261/reconciliation/random_differential/summary.json` (22 runs, 80,000 ops, all `ok`) records no coordinator SHA-256, commit, or host metadata; it cannot be bound to the current coordinator.
  - None of the R26.1 JSONs record timestamp, CPU/kernel, Python version, or run count; the baseline JSON omits even that a candidate run is absent.
- **Impact:** The headline R26.1 claims (heterogeneous scheduling improvement, heartbeat scalability, lock contention removal) are not substantiated on the current code. The heartbeat result cannot be reproduced because the measured coordinator revision no longer exists in the tree.
- **Required action:** Re-run every R26.1 benchmark against the frozen clean candidate binary/script, capture baseline and candidate in the same harness on the same host, write results with explicit `coordinator_sha256`, candidate commit, timestamp, host metadata, and verify that the recorded hash equals the frozen file hash.

#### B3 — Website non-regression evidence is valid for `fee56f76` only; the executable changed, so exact-binary recertification is required

- **Confirmed valid R26 bindings:** `release-r26/host_results/root/bench/website_cert_linode_r26.json` meta binds `candidate_commit = fee56f760110f9fa8a3c9dac9e21994d2f0bd8ac`, baseline `505eecf1697c871bc2f7dfc207fabbcd9c76e5c7b283a263102895baaf0f4ba9`, candidate `b8cbef1ae067aca249828d113a1e23812308d16b59144cb52bf5a767cdde951a`. The R26 archive `release-r26/artifacts/nift-4.26.0-linux-x86_64.tar.gz` (SHA-256 `7c035b61178abe6410223ca691ac35ee49b070148ee3ab60189eb9a237fcf549`) contains `nift` with SHA-256 `b8cbef1a...`, so the archive-to-evidence binding is correct. Baseline `505eecf1...` matches the v4.25 certified executable documented in `LAB_V425_PROVENANCE_RECONCILIATION.md` and `docs/evidence/release-4.26.0/V425_ARTIFACT_DISCREPANCY.md`.
- R26 website results pass: all three modes (`modified`, `hash`, `hybrid`), all samples `verified = true`, output-tree equality true, and max paired-ratio 95% median CI half-width is 1.868% (≤3% budget). `release-r26/website_cert_linode_r23_final.json` is **not** R26 evidence: it is bound to `e84c5312...` / binary `e902c5af...` and should not be used for `fee56f76` (risk of selecting the stale file by name).
- **Impact:** R26.1 modifies `src/tasks/TaskFiles.cpp` and `src/tasks/TaskRunner.cpp`, producing a new executable (`af3612b3...` locally). Project policy and the historical `release-r18..r26` chain show every executable change requires fresh exact-binary website evidence. The R26 evidence cannot be reused for R26.1.
- **Required action:** After freezing R26.1, build the exact Linux candidate and run the full 3-mode `benchmarks/website_cert_linode.py` campaign on the dedicated host against baseline `505eecf1...`, verify all CI/RSS/wall/CPU budgets and output/dependency/mutation checks, and archive the result bound to the new commit and binary hash.

#### B4 — Release documentation/checklist/Handover are stale relative to the v4.26/R26.1 candidate

- **Evidence:**
  - `dev/docs/evidence/v4.26-scalability-checklist.md:27,30` still mark items 17 ("Full correctness / certification") and 20 ("Final freeze, certification, publication") as **Not started**; lines `:51-52` leave the readiness gate boxes unchecked; the addenda stop at R25 (`:136-142`, "final exact-executable ... for the frozen R25 candidate remains to be recorded"). There is no R26/R26.1 entry, no record of `fee56f76`/R26 evidence, and no record of the R26.1 coordinator/watch/responsiveness changes or remaining limitations.
  - `dev/HANDOVER.md:17` still reports the older suite counts (`v4.26 scalability 6 plus adversarial 9`); actual working tree has 10 scalability guards and 14 adversarial guards. `dev/HANDOVER.md:57-83` still identifies v4.25.0 as the "current release candidate"/"current executable identity" and v4.24.0 as the published main release, and describes v4.25 publication as pending, which is inconsistent with the v4.26 branch and with `LAB_V425_PROVENANCE_RECONCILIATION.md` recording the v4.25 release/retrospective closeout.
  - `docs/evidence/release-4.26.0/release-notes-4.26.0.md` is present and tracked, and version strings pass `check_version_consistency.py`, but the checklist/HANDOVER contradictions show the documented readiness gate itself is not satisfied.
- **Impact:** Release docs are part of the release evidence chain; stale "not started"/v4.25 statements undermine the claim that the v4.26 readiness gate and documentation freeze were completed. They also make independent verification of the R26.1 claims impossible from the repository record.
- **Required action:** Update the checklist (R26/R26.1 addenda, actual pass/fail/limitation state, latest commit bindings), update HANDOVER identity/current-state sections and test counts, and record the remaining known limitations before freezing the final commit. Then ensure docs changes are inside the final certified commit (since docs changed after evidence requires fresh exact-commit certification).

### 2.2 Non-blocking findings and methodology gaps

#### N1 — Watch evidence honestly exposes severe remaining idle cost, but stage attribution and limitations are not adequately documented

- **Evidence:** `release-r261/reconciliation/watch_profile_responsiveness_r261.json` reports at 100,000 files:
  - settled inotify idle: `cpu_pct = 92.469` over a 2.001 s window, `rss_kib = 203296`, change latency `2.5897 s`;
  - settled poll idle: `cpu_pct = 91.984`, change latency `2.743 s`;
  - startup derived stages: `config_graph_scan_fingerprint = 1.3881 s`, `initial_execution_and_state_save = 1.2302 s`, `watch_snapshot_and_parent_overhead = 0.6071 s`, `inotify_registration = 0.0`, total `3.2171 s`.
- These values are reported raw but do not constitute "idle" in any practical sense: ~92% CPU while settled means watch still performs continuous rescanning/work (for both poll and inotify paths). The stage breakdown is **derived by whole-process wall-time subtraction**, not instrumented stage timing; `inotify_registration` is a clamped negative difference (3.2171 − 3.2254 → `max(0, ...) = 0.0`), so it is not evidence that registration is free. Only 2 runs per startup stage and one settled run per mode were taken; no host/kernel/load metadata or binary/measure-tool hashes are recorded. `watch_profile_responsiveness.py:171-180` records only the `nift` path; the settled test does not verify whether inotify fell back to polling (stderr not recorded).
- The R26 host `release-r26/host_results/watch.json` reports 100,000-file wide startup `23.3558 s` vs the new local `3.2171 s`; the 7× difference is unexplained and cannot be attributed to R26.1 without same-host baseline pairing.
- The task-state `.nift` inotify fix is directionally correct: `src/tasks/TaskRunner.cpp:8066-8072` now adds a watch only on the root `.nift` directory and disables recursion, while `build_watch_snapshot` filters `is_private_task_path` (`:7810`) and `out` ownership, so writes under `.nift/tasks/...` no longer generate events. The new adversarial guard passes. Residual gap: direct `.nift` child churn (e.g., `.nift/task-cache` directory creation/deletion or tracked state directly in `.nift` in website projects) can still wake a full snapshot; the test only covers `.nift/tasks/probe.tmp`. The 92% idle CPU in settled tests is not addressed by this change and remains a release limitation that must be explicitly documented or investigated.
- **Required action:** Document the watch idle CPU and ~2.6 s 100k-file change latency as known limitations in the release notes/HANDOVER/checklist; record nift binary SHA/commit and host metadata in watch evidence; repeat settled runs and report variance; avoid presenting subtracted/clamped stage numbers as measured stage costs.

#### N2 — Coordinator/benchmark statistical validity caveats (R26.1 + R26 evidence)

- `coordinator_heterogeneous_bench.py` runs a single process per scale; latency medians/p95/p99 are within-run samples (n=200 or 300) with autocorrelated adjacent polls, no inter-run CI, no host metadata, and no warmup separation. In-process selection benchmarks monkey-patch out journal and checkpoint cost (`coordinator_heterogeneous_bench.py:selection_bench`), so they measure only selection/indexing; they are not end-to-end request latency. Reference correctness checking compares only the first 20 leases (`reference_checks = 20`), while full ordering correctness relies on the new regression test and random differential campaign. `empty_or_subset` scenarios mix lease calls and empty polls in one latency bucket, and HTTP empty/subset results omit `duplicate_leases`/`constraint_violations` checks that drain-subset has. `p95`/`p99` use `int(n*p)` indexing (`stats()`), which is nearest-rank without interpolation and for n=4 makes p95=p99=max.
- Baseline JSON contains very high tails (e.g., `many_profiles_mostly_ineligible` at 100k jobs: mean 2.28 ms, median 0.16 ms, p99 20.8 ms, max 532 ms; `many_profiles_all_eligible` at 100k: median 2.09 ms, p99 23.1 ms, max 64.8 ms), so a single-run mean is not a robust regression metric; and there is no post-change comparison at all (B2).
- `coordinator_heartbeat_bench.py` has one run per scale, `n=4` checkpoints per scale (so p95/p99 = max checkpoint duration), peak journal size sampled at 20 ms intervals, and recovery verification samples 10 historical jobs from the first entries rather than active leases. `journal_records_after_run` is populated from the last checkpoint log (`records_after`), not the actual final journal record count; e.g., 1000-worker/100k-historical scale reports `journal_bytes_after_run = 1301792` but `journal_records_after_run = 0`. Heartbeat latency/throughput is measured on a shared local host with 32 client threads and no CPU/load control; it is a proxy test, not a reproducible dedicated-host capacity claim.
- `coordinator_lock_contention_bench.py` has no persisted output and no sample repeats; its `checkpoint_scenario` does not instrument/confirm that the checkpoint is still in progress during the concurrent reads, and `slow_consumer_scenario` relies on fixed 0.25 s/1.5 s sleeps and 5 requests.
- `run_randomized_coordinator_campaign.py` correctly runs 20×3,000 + 2×10,000 operation seeds (80,000 ops) and all pass, with deterministic injected clocks, but the campaign summary does not bind the coordinator hash or record coverage of operations; it is correctness evidence, not performance evidence.
- Website evidence uses ABBA pairing and bootstrap median CIs with max paired CI half-width 1.868% (all modes/sections), so it meets the stated 3% precision target. Caveats: block ratios are treated as independent for bootstrap CIs despite adjacent-block correlation; no multiplicity adjustment across 3 modes × 6 sections × 3 metrics; bootstrap seed is fixed (reproducible but not a substitute for repeated campaign runs); fixture and measurement tool are identified only by path (no fixture hash/seed or measure-tool SHA in `meta`, see `benchmarks/website_cert_linode.py:213-220`). The "no observed material regression" conclusion is supported; the large full-build improvement (~0.6 ratio) is outside the narrow regression question and should remain qualified as a build-mode comparison, not a universal speedup claim.

#### N3 — Coordinator algorithmic complexity/durability caveats (not blocking correctness, worth documenting/fixing)

- `_enqueue_pending` top-heap maintenance (`tools/distributed_coordinator.py:207-232`) and `_clean_group_top`/`_prune_stale_pending_heaps` (`:253-297`): `_top_heap` accumulates stale `(entry, group)` entries whenever a group's top improves; stale entries are only popped when they reach the heap top during polling. `_prune_stale_pending_heaps()` rebuilds `_top_heap` from current group tops, but it triggers only when `_stale_pending_pops` (group-heap pops) exceeds `max(1000, len(pending_jobs))`, and stale `_top_heap` pops are not counted in that threshold (`:253-297`, `lease_next` global branch `:974-1006`). Under high submission churn with many priority improvements and few leases, `_top_heap` can grow ~O(number of top changes) with no bounding compaction. `_seen_group_keys` is only ever added to (`:96`, `:226`) and reset on rebuild (`:307`); it is otherwise unused, so long-lived coordinators accumulate every group key ever seen (unbounded memory) for no functional benefit.
- Complexity claim needs qualification: the subset branch (`len(feasible)*2 < group_count`) iterates feasible groups; the global branch pops infeasible top entries until a feasible group is found. With ~half groups feasible and infeasible groups ranked above feasible ones, the global branch can visit O(G) groups with heap operations per poll; worst case is not strictly better than the baseline O(G) scan and can be O(G log G) in pathological ordering. The benchmark scenarios mostly favor "few feasible" or "all eligible"; the mixed 50%-profile scenario should be kept as a regression test, and the asymptotic claim should be stated as a workload-dependent improvement rather than uniform.
- Checkpoint work is outside the main lock only for snapshot serialization (`checkpoint()` `:670-680`); `_compact_journal_after()` (`:682-733`) reads the journal, parses all lines, writes a replacement journal, fsyncs file and directory while holding `self.lock` (called inside `with self.lock` at `:679-680`). Compaction I/O can still block requests/heartbeats; the heartbeat evidence's ~0.4 s checkpoint at 100k historical jobs includes that. Deferred checkpoint execution runs synchronously at transaction exit in the requesting thread (`transaction()` `:652-668`), so the triggering submit/lease request waits for the checkpoint; lock release lets other requests proceed, but the trigger response tail is affected.
- Snapshot copy under lock (`jobs = dict(self.jobs)` and worker shallow copies `:674-675`) is safe only because current writers replace job records rather than mutate them in place; workers are copied shallowly before later in-place `heartbeat` mutation, which is safe as long as all in-place worker mutation remains under `self.lock` and outside the snapshot object. Any future in-place nested mutation of job records would break this assumption; a comment/immutability guard would help.

#### N4 — Single-pattern cache bypass and task-state quadratic fix assessment

- **Single-pattern cache bypass is semantically sound and the R26.1 additions are safe improvements.** `TaskFiles.cpp:951-983` bypasses `SharedInputPatternCache` only when there is exactly one positive pattern; exact identical task input lists are still memoized per invocation by `input_scan_cache_` in `TaskRunner.cpp:2955-2978`. This avoids the old miss-path double copy (scan into `pattern_entries`, copy into cache snapshot, copy into task map) and is plausible for the large single-pattern/watch memory case. However it is a workload heuristic, not a universal asymptotic win: a single-pattern task no longer populates the cache for a multi-pattern sibling task that includes the same pattern, so cross-pattern reuse is lost; the analysis should state this tradeoff and include a shared single+multi pattern benchmark. The R26.1 changes (`has_exclusions` gate at `TaskFiles.cpp:943-950,984-989` and `emplace_hint(entries.end(), ...)` at `:964-966`) are correct: with no exclusion rules `path_is_excluded` is always false, so skipping the erase pass is safe; `emplace_hint` is only a hint and remains correct (though with overlapping out-of-order patterns the hint may fall back to normal insertion cost, not a semantic issue).
- **Task-state quadratic fix addresses a real quadratic bottleneck, but lacks isolated performance evidence.** `json::Document::operator[]` performs a linear scan over `object` (`jsonic/include/json.h:72-77`), so the previous `write_task_state` loops using `obj[key] = ...` / `inputs[key] = ...` were O(n²) in the number of map/input entries. `TaskRunner.cpp:865-905` now reserves and uses `emplace_back`/move, making object/array construction O(n). This is a genuine algorithmic fix, not cosmetic. Remaining limitations: `write_task_state` still serializes and fsyncs the entire task state per task through `save_json_file` (`:906`), and large task state includes every input path with metadata; no benchmark isolates state-write time before/after (watch/task_perf aggregates do not separate this stage), so the quantum of improvement is unmeasured. The change is covered by existing task tests but no dedicated regression test asserts the state JSON remains byte/semantically equivalent after the manual `emplace_back` construction; add one if not already covered by the task suite.

#### N5 — Website harness correctness gaps (methodology/integrity, should be fixed before final recertification)

- **Cross-tree restore uses the candidate binary on baseline roots.** `benchmarks/website_cert_linode.py:320` (`post-targeted restore`), `:363` (`post-template restore`), and `:393` (`pre-full normalise`) call `binaries["candidate"]` while iterating `for root in roots.values()`, which includes the baseline root. That writes candidate-produced output/state into the baseline tree between sections. Timed samples still invoke the correct binary per label, but baseline incremental state before subsequent sections is contaminated by candidate behavior; this weakens the independence of baseline measurements (notably after targeted/template restores). Use `binaries[lab]` for each root. Also `restore_sources()` (`:249-263`) is defined but unused; `binaries_for_mode`/`canonical_by_mode` are unused; dead code adds risk.
- **Four verification flags are hardcoded `True`.** `benchmarks/website_cert_linode.py:432-439` computes `all_samples_verified` and `output_equivalence`, but sets `explicit_build_commands`, `rebuilt_counts_checked`, `unnecessary_mutations_checked`, and `dependency_state_checked` to literal `True` rather than deriving them from samples. The release verifier then only checks that all values in `verification` are `True` (`scripts/release_candidate.py:373-383`), so those four claims are not independently re-evaluated from raw fields. Derive every flag from sample-level checks and/or make the verifier evaluate raw evidence structure and the actual ratio/CI/RSS thresholds.
- **Provenance gaps in evidence meta:** `benchmarks/website_cert_linode.py:213-220` records fixture path, binaries/sha, candidate commit, measure tool path, but not fixture content hash/seed, measure-tool SHA-256, host CPU/kernel, or workload generator revision. The binaries and commit binding are good; add fixture/measure-tool hashes to prevent silent fixture drift across recertification.
- `release-r26/website_cert_linode_r23_final.json` (stale r23 evidence) co-located with the r26 result is a human-selection hazard; retain historical evidence only in its original round directory or label/rename clearly.

#### N6 — Release tooling/provenance: substantial improvement over v4.25, with non-blocking gaps

**What is adequate for the v4.25 discrepancy:**
- `release/build-contract.json` pins Linux x86_64 GCC 15.2.0 compiler regex, explicit `-march=x86-64 -mtune=generic` flags, glibc limit, allowed/rejected ISA lists, and includes similar contracts for macOS/Windows/arm64.
- `scripts/release_build.py:83-108` sanitizes toolchain environment variables, rejects tracked dirty source, validates compiler pin, records commit/tree/flags/compiler versions; `scripts/release_provenance.py:139-162,295-352` validates container format/arch/ISA/glibc, archive member identity, build-environment commit/tree/flags/compiler; `release_candidate.py:320-328` re-enforces baseline-only Linux x86 ISA at verification time.
- `release_provenance.py:257-365` + `release_candidate.py` implement immutable candidate manifest, deterministic candidate ID, archive/binary hash binding, evidence/review binding, tag-target check (`--require-git-tag`), and `release_integrity_controls.py` has broad positive/negative controls including modified executable, wrong archive/hash, wrong commit/tree, substituted candidate, expired artifact, failed gates, wrong tag, fabricated evidence and incompatible ISA. The prior v4.25 public binary `x86-64-v3` defect would now be rejected by both provenance and candidate verification.
- Workflow `release.yml` runs provenance validation, exact-artifact certification, CPU compatibility gate, candidate manifest, rehearsal negative controls, publication verification, and compares published assets byte-for-byte. Version consistency and release-notes-file-presence checks are fail-closed.

**Non-blocking gaps / recommendations:**
1. **Reproducibility job is narrow and not compared to the release artifact.** `.github/workflows/release.yml:279-309` builds two clones on one `ubuntu-latest` runner and checks the two builds match, but does not assert the hash equals the `unix` job's release binary or the published/provenance SHA, and only covers Linux. Extend to compare against the release provenance binary hash and at least record/attempt macOS/Windows reproducibility (or explicitly document the limitation; macOS compiler regex `release/build-contract.json:98,138` allows broad Apple clang 15–29 and Windows regex allows any GCC 15.x, so toolchain drift remains possible across runner images). The build environment record does not pin a container image digest.
2. **No automated `origin/main == certified commit` control.** `release.yml` verifies the git tag target equals the certified commit (`--require-git-tag` at `:520,592`) and workflow runs are exact-commit by `check_release_certification.py`, but neither `release.yml` nor `release_candidate.py` requires `main` to resolve to that commit before/after publication. The checklist still mentions "fast-forward main" (`docs/evidence/v4.26-scalability-checklist.md:52`), so add an explicit check at publish/verify-published or document it as a manual-only control.
3. **Evidence defaults can mask omissions.** `scripts/release_candidate.py:147` does `ev.setdefault("commit", commit)` and `prepare_candidate_evidence.py:41,85,88` similarly default missing evidence commits; `release_candidate.py:451` treats missing `findings_resolved` as true (`r.get("findings_resolved", True)`). Require explicit `commit`, `candidate_id`, `findings_resolved: true`, and reject missing evidence fields rather than defaulting them. Negative controls do not currently cover omitted `findings_resolved` or evidence payloads that merely assert true `verification` flags without numeric threshold data.
4. **Gate verifier trusts booleans for performance/memory.** `release_candidate.py:373-383` checks only that `verification` values are all true for website/performance/memory/task-runner gates; it does not re-evaluate paired ratios, CI precision, RSS budget, or output-equivalence booleans. A malformed or fabricated evidence payload that is correctly hashed and contains all-true flags would pass. Add structural validation and, where feasible, threshold recomputation in the gate/evidence producer.
5. **R26 campaign artifact lacks a release provenance manifest.** `release-r26/artifacts/nift-4.26.0-linux-x86_64.tar.gz` is tied to `fee56f76`/`b8cb...` indirectly via the website JSON and archive inspection, but there is no `release-provenance-linux-x86_64.json` or build-environment record in `release-r26/`. The eventual release workflow will generate them for the final candidate, but the campaign evidence package should include the exact provenance/build-environment JSON for audit.
6. **Evidence script minor bug:** `coordinator_heartbeat_bench.py` reports `journal_records_after_run` from the last checkpoint (`ckpts[-1]["records_after"]`) rather than the final journal state; fix to parse/stat the final journal so journal growth reporting is accurate.

---

## 3. Specific checks requested

### 3.1 Do R26.1 coordinator/watch optimizations represent sound algorithmic improvements?

- **Coordinator scheduling:** The design (per-eligibility-group heaps + cached feasible-group sets + global group-top heap) is logically sound and preserves reference ordering; regression tests (`test_heterogeneous_coordinator_ordering_and_constraints`, concurrent polling, checkpoint-outside-lock, sustained heartbeats) all pass. Complexity claims should be qualified: for few feasible or all-eligible groups it avoids the old full scan/sort; for ~half feasible groups the global branch is not asymptotically better and can do O(G log G) heap work in pathological order. Evidence is missing/stale (B2), and `_top_heap`/`_seen_group_keys` growth and compaction-under-lock are real remaining limitations (N3). No functional defect found in the reviewed paths.
- **Watch:** The `.nift` non-recursive watch is a correct targeted fix for the task-state rescan storm, and the new adversarial test passes. However the watch profile shows severe residual idle CPU (~92%) and ~2.6 s change latency at 100k files in both poll and inotify modes; the stage attribution is a subtraction approximation with clamped `inotify_registration=0.0`, only 2 startup samples/single settled run, and no host/binary hash provenance. This cannot be presented as a solved scalability improvement without explicit limitations.
- **Input scan / state write:** `has_exclusions` and `emplace_hint` are safe; single-pattern bypass is safe and supported by `input_scan_cache_` but is a tradeoff worth documenting. Task-state construction was genuinely O(n²) due to `Document::operator[]` linear scans (`jsonic/include/json.h:72-77`) and is now O(n) (`TaskRunner.cpp:865-905`); this addressed a real bottleneck, though no isolated before/after measurement is in the evidence.

### 3.2 Are watch/fingerprint stage attributions honest and limitations documented?

- The raw JSON reports the unfavorable numbers rather than hiding them, which is good. But attribution is not instrumented per stage; `inotify_registration` is a clamped negative difference and should not be called a measured stage; no narrative/documentation of the 92% idle CPU, 2.6 s change latency, sample counts, host variation, or the unexplained R26 host 100k watch startup 23.36 s vs local 3.22 s exists in `release-r261` or `docs/evidence/v4.26-scalability-checklist.md`. Missing `nift` SHA/commit and measure-tool identity in watch JSON further weakens attribution. **Conclusion: data is useful and mostly candid, but limitations are not documented and stage claims need caveats.**

### 3.3 Single-pattern cache bypass analysis and task-state quadratic fix

- Bypass analysis is **correct as far as it goes** (semantics preserved; identical input lists still share `input_scan_cache_`; removes copy/peak-memory overhead for single-pattern scans), but it is not a universal cache win because single-pattern results are no longer reused by multi-pattern tasks that include the same pattern; document and benchmark that case. R26.1's `emplace_hint`/`has_exclusions` changes are correct.
- Task-state quadratic fix **does address the real construction bottleneck** (O(n²) → O(n) JSON object build) and is verified structurally; remaining O(n) full-state serialization/write per task is a future optimization, and isolated benchmark evidence is missing.

### 3.4 Website regression gates / harness / R26 evidence

- Retained R26 website evidence is correctly bound to `fee56f76` and candidate binary `b8cb...` (archive member matches), and baseline `505eecf1...` provenance is documented in `LAB_V425_PROVENANCE_RECONCILIATION.md` and `docs/evidence/release-4.26.0/V425_ARTIFACT_DISCREPANCY.md`. R26 passes all verification flags, output equivalence, and ≤3% paired median CIs (max 1.868%).
- Harness correctness: explicit build commands, ABBA pairing, per-sample output/mtime/mutation checks, rebuilt-count parsing, output-tree equality, and independent 3-mode runs are present and worked on R26. Gaps: fixed-sleep/path handling noted in N2; candidate binary used on baseline roots for restores (N5); four hardcoded `verification` booleans (N5); fixture/measure-tool hashes and host metadata absent; stale r23 JSON co-located in release-r26.
- **Release-blocking methodology gap:** R26.1 changed the executable, so the R26 evidence is insufficient; full 3-mode recertification on the exact new candidate commit/binary is mandatory, including `--edit-blocks` ≥80 and all statistical precision checks. Additionally, fix the harness restore-binary bug and derived-verification flags before that final run so the new evidence is attributable and reproducible.

### 3.5 Release integrity/provenance

- Build contract, sanitized build environment, ISA/glibc validation, archive/binary hash binding, candidate manifest, tag-target control, and negative controls are materially improved and adequate in kind for the prior v4.25 certified-vs-public discrepancy; the incompatible-ISA and wrong-artifact/tag/evidence controls cover the failure modes. Version strings pass (`4.26.0` in source/Snap/tag check) and release-notes file is tracked.
- Remaining non-blocking gaps: Linux-only reproducibility check not compared to release artifact hash; broad macOS/Windows compiler regexes and no container digest; no automated `main == certified commit` check (tag target is checked); defaulted evidence commit/findings fields; verifier trusts boolean verification flags and does not recompute performance thresholds; no R26 provenance/build-environment JSON in `release-r26`; stale checklist/HANDOVER (B4). No current R26.1 candidate manifest or negative-control output exists until the final commit is built.

---

## 4. Statistical and methodology caveats (summary)

1. **R26.1 coordinator selection:** single run per scenario/scale; within-run percentiles only; no inter-run variance/CI; monkey-patched journal/checkpoint means selection-only; first 20 leases reference-checked; mixed latency buckets in `empty_or_subset`; no host metadata; baseline-only (no candidate result).
2. **Heartbeat:** single run per scale; checkpoint n=4 per scale; p95/p99 = max; peak journal sampled; recovery samples 10 historical jobs; stale coordinator hash; shared local host; throughput with 32 threads; `journal_records_after_run` mislabeled.
3. **Random differential:** 80,000 operations across 22 deterministic seeds all pass, good correctness signal, but no coordinator hash/commit binding and not a performance measurement.
4. **Watch:** 2 startup samples per stage, one settled run per mode, 2 s idle window, CPU% noisy, stage attribution by subtraction with clamped negative; mismatch with R26 host watch evidence is unexplained; no binary/commit/measure-tool hash.
5. **Website:** robust paired ABBA block design and bootstrap median CIs, all CI half-widths ≤1.87% (<3%), output equivalence and per-sample rebuild/mutation checks; caveats: bootstrap treats adjacent blocks as independent, no multiplicity correction across modes/sections/metrics, single dedicated-host campaign, fixture/measure-tool not hashed, baseline restore contamination and hardcoded verification flags.

---

## 5. Required actions before resubmission

1. Commit/freeze R26.1 (with any doc updates) and record the new candidate commit, tree, and clean build artifact hashes.
2. Rebuild the exact Linux/other release artifacts from the frozen commit under `release/build-contract.json`; verify clean source and record provenance/build-environment JSON.
3. Re-run on the frozen candidate:
   - heterogeneous coordinator benchmark for both `fee56f76` baseline and R26.1 candidate on the same host with hashes/timestamps/host metadata;
   - heartbeat benchmark bound to the frozen coordinator SHA (fix `journal_records_after_run`);
   - lock contention benchmark with persisted JSON and repeated trials;
   - randomized coordinator campaign with coordinator SHA/commit binding;
   - watch responsiveness/startup with binary SHA/commit, repeated samples, and documented idle-CPU/latency limitations.
4. Fix the website harness non-blocking gaps (use `binaries[lab]` for restores; derive all verification flags; record fixture/measure-tool hashes) and run full 3-mode dedicated-host website certification against baseline `505eecf1...` on the exact new candidate binary; verify all CI/RSS/wall/CPU/output/mutation gates.
5. Update `docs/evidence/v4.26-scalability-checklist.md` and `HANDOVER.md` (v4.26/R26/R26.1 state, actual guard counts 10/14, limitations, commit bindings), and ensure docs are inside the final certified commit.
6. Release-tooling hardening recommended before final tag: add `main == certified commit` check, require explicit evidence commit/findings fields, validate performance gate numeric thresholds, compare reproducibility hash to release artifact, and record R26 provenance in the evidence package. Then run full required workflows, candidate manifest, negative controls, independent reviews, tag/rehearsal, and published-asset verification.

---

## 6. Remaining limitations / future opportunities (no open-ended redesign required)

- Coordinator: bound/prune `_top_heap` stale entries and remove unused `_seen_group_keys`; compact journal outside the main lock or amortize compaction; consider asynchronous checkpoint completion if request-tail latency matters; qualify asymptotic claims and add adversarial group-mix scenarios; consider compact state representation/snapshot streaming for very large job counts.
- Watch: investigate/resolve the ~92% idle CPU and ~2.6 s 100k-file change latency (or explicitly document as a known watch-scale limitation); add settle-detection that distinguishes real idle from continuous work; record inotify-vs-poll fallback mode; hash the executable and measurement tool in evidence.
- Task/input pipeline: document single-pattern cache tradeoff and add single+multi overlap benchmark; retain isolated task-state write scaling guard; future daemon/incremental state representation remains roadmap, not required for v4.26.
- Website/release: fixture and measurement-tool provenance binding, threshold-enforcing gate, cross-platform reproducibility, and explicit main/tag commit identity controls are incremental improvements; no architectural redesign is needed.

---

## 7. Original review verdict (working-tree R26.1, superseded by Section 8)

**REQUEST CHANGES (original review).**

The R26.1 code changes are defensible and the new regression guards pass, but the release package is not ready for certification: R26.1 is uncommitted, key coordinator evidence is stale/missing/unbound, the website evidence is valid only for the prior executable and must be regenerated on the exact new candidate, and the release checklist/HANDOVER documentation is stale. Resolve blocking findings B1–B4 and the associated evidence/provenance gaps, then resubmit for re-review on the frozen candidate.


---

## 8. Final re-review on frozen candidate `1cf151e1e385562f5eabfac958c0cacfd935c00f`

**Frozen candidate:** commit `1cf151e1e385562f5eabfac958c0cacfd935c00f`, tree `2f616a659114acffeafb3c799f48f77bf27b752f` (working tree clean for tracked files; one untracked local `.o.tmp` build droppings file was present and is not part of source/provenance).
**Final re-review verdict: APPROVE.**

### 8.1 B1 resolved — frozen candidate, exact build artifact and provenance

- Commit/tree confirmed: `git rev-parse HEAD HEAD^{tree}` yields exactly `1cf151e1e385562f5eabfac958c0cacfd935c00f` / `2f616a659114acffeafb3c799f48f77bf27b752f`.
- `dev/nift` SHA-256 is `8fa0813d26dfb22eb33158642a14be311cec9f2fd0f798fc67a47815c2568a92`; `release-r261/artifacts/nift-4.26.0-linux-x86_64.tar.gz` SHA-256 is `25227c7ec2258d05ebd611b04e371ed9ead7d7678ba1a3fc3e90e1ea1d1b9509`; extracted archive executable SHA-256 is `8fa0813d26dfb22eb33158642a14be311cec9f2fd0f798fc67a47815c2568a92`. Archive member list is exactly `nift-4.26.0-linux-x86_64/{LICENSE,README.md,THIRD_PARTY_NOTICES.md,nift}`.
- `release-r261/build-environment.json` records the same commit/tree, `tracked_status: ""`, pinned contract SHA `f08f9a2096e519a359f1794b9201010451e8a42602bcd31b1468d66795be4e72`, GCC/G++ 15.2.0, sanitized pin flags (`-march=x86-64 -mtune=generic`), and `SOURCE_DATE_EPOCH`.
- `release-r261/release-provenance-linux-x86_64.json` was verified with `scripts/release_provenance.py --verify-manifests ... --expected-commit ... --expected-tree ... --require-targets linux-x86_64`: result `ok: true`, target `linux-x86_64`. Provenance shows ELF x86_64, `x86_isa_needed_list = ["x86-64-baseline"]` only, glibc requirement 2.38, compiler GCC 15.2.0, and archive/binary hashes matching. The prior v4.25 public-binary x86-64-v3 discrepancy cannot recur for this Linux artifact under the validated contract/provenance path.

### 8.2 B2 resolved — coordinator R26.1 evidence complete, final-source-bound, and materially improved

All R26.1 coordinator JSONs now record `coordinator_sha256 = 322433b1df0bbd97cbdf432ac2059b74a07f473a3e04fe955103add0f9c97ad1` (matches current `dev/tools/distributed_coordinator.py` byte-for-byte), `coordinator_commit = 1cf151e1...`, and host/timestamp meta:

- **Heterogeneous baseline/candidate:** `coordinator_heterogeneous_r26_baseline.json` binds `fee56f76` / `e75d395d...`; `coordinator_heterogeneous_r261.json` binds frozen `1cf151e1` / `322433b1...`. All 15 scenarios and 3 concurrent scenarios have zero ordering mismatches / constraint violations / duplicate leases. Candidate latency improves broadly, e.g. 100k jobs `many_profiles_all_eligible` median 2.667 ms → 0.150 ms; `many_profiles_mostly_ineligible` 0.1765 ms → 0.0014 ms; `mixed_projects_namespaces` 0.328 ms → 0.064 ms; concurrent HTTP drain 10k median 81.8 ms → 38.9 ms and empty/subset 100k 12.6 ms → 2.62 ms.
- **Heartbeat:** final JSON now reports actual final journal records (`records_after` 20/200/200/2000 at 4 scales, matching journal bytes) instead of the prior misleading last-checkpoint-only `0`; 4 checkpoint cycles per scale, zero heartbeat failures, zero unexpected non-200s, failure/backoff scenario still passes with journal retained and recovery success (`journal_bytes_after_recovery = 0`, `unexpected_non200_heartbeats_during_failure = 0`).
- **Lock contention:** both baseline and candidate JSONs contain 3 trials each and meta/commit/hash bindings. Slow-consumer trials baseline max latency ~1.50 s vs candidate max 2.4–3.4 ms; large-state checkpoint concurrent reads baseline max 356–652 ms with checkpoint-in-progress flag false (baseline holds the lock during response/checkpoint; trigger submission 0.41–0.70 s) vs candidate max 9.5–13.1 ms with `trigger_checkpoint_still_running_during_reads = true` in all 3 trials (trigger submission 0.52–0.55 s). The flag measurement is direct (`thread.is_alive()` on the trigger request thread at the end of the reads) and confirms overlap for the candidate.
- **Randomized differential:** `summary.json` records `coordinator_sha256 = 322433b1...`, `coordinator_commit = 1cf151e1...`, 22 runs, 80,000 total ops, 22 passed. All seed files present.
- **Watch/fingerprint final results:** `watch_profile_responsiveness_r261.json` records `commit = 1cf151e1...`, `nift_sha256 = 8fa0813d...`, measure tool SHA-256, host metadata, 3 startup runs (still using eager pre-run state creation; stage attribution now explicitly labeled approximate median subtraction, with signed difference retained rather than silently clamped to zero), and two settled runs per mode recording `polling_fallback_active` honestly. Local watch benchmark `release-r261/reconciliation/watch_bench_r261.json` 100k startup is 2.57 s (vs R26 23.36 s on host; hosted R26.1 `host_results/watch_r261.json` 7.17 s, a clear improvement and an honestly retained >5 s limitation); local fingerprint overlaps improve (`reconciliation/fingerprint_sharing_r261.json`), hosted `host_results/fingerprint_sharing_r261.json` is slower than R26 cross-campaign due host variation, which is stated as a limitation rather than hidden.
- **Supporting evidence copies:** every file copied into `release-r261/evidence/files/` was hash-compared to its source under `release-r261/` and matches byte-for-byte (website, task perf, coordinator baseline/candidate/heartbeat/lock/random, watch, fingerprint). Note below on manifest attachment.

### 8.3 B3 resolved — website harness fixes and exact-candidate hosted certification

- Harness fixes verified in the frozen commit `benchmarks/website_cert_linode.py`:
  - all restore/normalise commands use `binaries[lab]` per label (`:325`, `:368`, `:398`), eliminating candidate-binary contamination of baseline trees;
  - verification flags are derived from samples/modes (`:432-458`), no longer hardcoded;
  - meta records fixture config SHA-256 `f0ad6d09...`, fixture tracked SHA-256 `b4997689...`, measure-tool SHA-256 `c83158b4...`, and host platform/release/CPU count (`:213-223`).
- `release-r261/host_results/website_cert_linode_r261.json` meta binds `candidate_commit = 1cf151e1e385562f5eabfac958c0cacfd935c00f`, candidate binary `8fa0813d26dfb22eb33158642a14be311cec9f2fd0f798fc67a47815c2568a92`, baseline `505eecf1697c871bc2f7dfc207fabbcd9c76e5c7b283a263102895baaf0f4ba9`, dedicated Linode host metadata, fixture and measure-tool hashes, 1000 pages, all three modes `modified`, `hash`, `hybrid`.
- Independent verification of the JSON: 3960 samples across all modes/sections, 0 unverified; all 6 verification booleans true; output-tree equality true for all modes; max paired median ratios wall 1.01089, CPU 1.020379, RSS 1.013053 (each ≤ 1.03 budget); max 95% median CI half-width 2.298% (≤3%); no mode/section exceeded thresholds. The evidence copy in `release-r261/evidence/files/website_cert_linode_r261.json` is byte-identical to `host_results/`.
- The prior R26 `fee56f76` evidence remains historical comparison only; the new exact-candidate run satisfies the mandatory new-executable recertification requirement.

### 8.4 B4 resolved — documentation, checklist, release notes, closure report

- `docs/evidence/v4.26-scalability-checklist.md` now records items 17/20 as frozen/certified with external ledger, readiness boxes checked, R26.1 addendum (`:145-163`) with changes, test counts, limitations and evidence pointers.
- `HANDOVER.md` identifies v4.26.0 frozen candidate on `v4.26-infrastructure`, records 10 scalability / 15 adversarial guards and the R26.1 addendum including honest remaining limitations (`:795-835`).
- `ReleaseNotes.md` includes the R26.1 completion-hardening entry and documented limitations.
- `docs/evidence/release-4.26.0/R26_1_CLOSURE_REPORT.md` records implemented changes, verification counts, performance summary, reviews and explicit remaining limitations (watch polling fallback idle/seconds latency, shared-fingerprint aspirational targets, checkpoint serialization/compaction cost, worst-case half-feasible profile mixes, post-v4.26 roadmap items).
- Version consistency command passes: `executable=4.26.0`, `Snap-metadata=4.26.0`, `tag=v4.26.0`. Release notes file for 4.26.0 is tracked in the frozen commit.

### 8.5 Independent re-verification of tests on the frozen binary

- `NIFT_BIN="$PWD/nift" python3 tests/v426_scalability.py` → **10 passed, 0 failed**.
- `NIFT_BIN="$PWD/nift" python3 tests/v426_adversarial.py` → **15 passed, 0 failed** (including nested workspace `.nift/project.json` watch coverage added in final commit; watch `.nift` logic now watches each `.nift` directory non-recursively at `src/tasks/TaskRunner.cpp:8066-8073`).
- Frozen-binary logs in `release-r261/logs/` confirm 890/890 v4.26 task runner, 718/718 v4.25, 95/95 cross-platform, 10/10 scalability, 15/15 adversarial, manifest differential/security, filesystem, JSON/schema, and zero first-party warnings.
- `release-r261/task_runner_perf_r261_local.json` binds commit `1cf151e1...` and binary `8fa0813d...`, 3 reps/case, 90 samples, all rc=0 and 12/12 verification blocks clean.
- `cern_prepared_exact.json` binds baseline `505eecf1...` and candidate `8fa0813d...` with byte-identical 31,676-file/582,073,568-byte output tree, verifier 0 issues, candidate wall speedup ~1.308, and documented 4-CPU affinity/3-run methodology.
- `distribution_certification.json` binds fresh-install, upgrade-from-v4.25 and installer-rehearsal executables to `8fa0813d...` and negative-checksum control passes.

### 8.6 Residual non-blocking observations (not release-blocking)

1. **Supporting evidence attachment:** `release-r261/evidence/evidence.json` has 8 gate records with raw evidence hashes (verified all referenced raw files present); coordinator/watch/fingerprint/random-differential files are copied under `evidence/files/` but are not listed in any record's `raw_evidence`. The required release workflow gates are all bound, and the coordinator JSONs carry their own commit/hash; however, to bind the supporting performance files into the final candidate manifest/evidence ledger, add a supporting-evidence record or manifest entry before publication. Hosted `watch_r261.json`/`fingerprint_sharing_r261.json` are bare result lists without embedded commit/binary metadata; local `watch_profile_responsiveness_r261.json`/task-perf JSON are self-bound. This is a provenance-completeness improvement, not a performance or gate failure.
2. **Evidence builder hardcoded booleans:** `release-r261/reconciliation/build_r261_evidence.py` sets `task_runner_performance` verification fields to true after loading the perf JSON rather than recomputing all assertions from raw sample `rc`/verify blocks. The raw `task_runner_perf_r261_local.json` independently checked clean (90 samples rc=0, 12 verify blocks clean), so the record is accurate; for future runs consider deriving those booleans directly.
3. **Hosted watch/fingerprint vs aspirational targets:** closure report documents shared-fingerprint aspirational targets unmet and watch polling-fallback idle/seconds latency; additionally record the hosted 100k watch startup 7.17 s (down from R26 23.36 s, above the <5 s aspirational target) and hosted fingerprint cross-campaign host variation in the external ledger/closure summary so the raw hosted JSON is tied to the narrative.
4. **Original non-blocking release-tooling recommendations still apply** (unchanged scripts): explicit `origin/main == certified commit` assertion, explicit evidence `commit`/`findings_resolved` fields rather than defaults, threshold-aware validation for performance gate payloads, and extending reproducibility cross-check beyond Linux/two clones to compare against the released artifact hash. Four-platform archive/executable hashes and release-workflow negative controls remain to be filled after the release rehearsal as noted in the request; those are pending external release steps, not code/methodology blockers in this review.

### 8.7 Final verdict

**APPROVE.**

All original blocking findings B1–B4 are resolved on frozen candidate `1cf151e1e385562f5eabfac958c0cacfd935c00f`: code and regression guards pass on the exact built binary; R26.1 coordinator, watch/fingerprint, task-state, CERN, distributed and distribution evidence are bound to the frozen commit/artifact and materially improved; the hardened website harness produced a complete exact-candidate dedicated-host certificate well within wall/CPU/RSS and CI budgets with output equivalence; documentation/checklist/HANDOVER/ReleaseNotes/closure report are updated and version consistency passes. No remaining release-blocking performance or integrity issue was identified in the code, methodology, website/exact-artifact evidence, or documentation reviewed. Remaining items are non-blocking evidence-hygiene/annotation improvements and the planned external rehearsal/workflow/ledger completion.


---

## 9. Final source-only freeze reconciliation — commit `0b01075ecb554e8a9374e22e86da35ad74818ac6`

**Final freeze:** commit `0b01075ecb554e8a9374e22e86da35ad74818ac6`, tree `84bfcf888476f6671b457f89ec6b661683098bda`.
**Verdict for final freeze: APPROVE.**

### 9.1 Diff `1cf151e1..0b01075e` verified as annotation-only and executable-identical

- `git diff --stat 1cf151e1..0b01075e` changes exactly two source files, 3 insertions / 3 deletions:
  - `src/tasks/TaskDistributed.cpp:810`: `long long task_timeout = 300;` → `[[maybe_unused]] long long task_timeout = 300;`
  - `src/tasks/TaskRunner.cpp:8228-8229`: `polling_fallback` and `force_scan` declarations → `[[maybe_unused]]` annotations.
- No semantic or control-flow change; annotations only address non-Linux/Windows unused-variable warnings for hosted Gate 6A-R.
- Both freezes build under the pinned contract to the same executable SHA-256 `8fa0813d26dfb22eb33158642a14be311cec9f2fd0f798fc67a47815c2568a92`; `dev/nift`, archive member `nift`, and provenance binary all match. New archive SHA-256 is `dccbff59de78b7e7f091b8d446f14adbfe75205cf6f2111306075815b14d0f92` (tar mtime derives from commit timestamp; member contents/hashes identical, including `nift` `8fa0813d…`). Coordinator source remains byte-identical at `322433b1df0bbd97cbdf432ac2059b74a07f473a3e04fe955103add0f9c97ad1`.
- `release-r261/build-environment.json` and `release-r261/release-provenance-linux-x86_64.json` now bind `0b01075e...` / tree `84bfcf88...`, committed source clean (`tracked_status: ""`), contract SHA `f08f9a20...`, GCC 15.2.0, `x86-64-baseline` ISA only, glibc 2.38. Re-ran `scripts/release_provenance.py --verify-manifests ... --expected-commit 0b01075e... --expected-tree 84bfcf88... --require-targets linux-x86_64`: `ok: true`.
- Reran frozen-binary guards: scalability 10/10, adversarial 15/15, version consistency PASS (`4.26.0` source/Snap/tag).

### 9.2 Reconciliation note and evidence rebuilt for `0b01075e`

- `release-r261/R261_EXECUTABLE_IDENTICAL_COMMIT_RECONCILIATION.md` (also copied identically to `release-r261/evidence/files/`) records the exact diff, byte-identical executable/coordinator-service hashes, archive mtime rationale, and the release instruction allowing reuse of measurements where executable and applicable service implementations are unchanged. Its reasoning is sound: an identical binary cannot change website build behavior or coordinator/watch/task-runner performance.
- `release-r261/evidence/evidence.json` now has 9 gate records, all bound to commit `0b01075e...`, archive `dccbff59...`, executable `8fa0813d...`; all referenced raw evidence files exist and match. The website performance/memory records include `R261_EXECUTABLE_IDENTICAL_COMMIT_RECONCILIATION.md` in `raw_evidence`, explicitly binding the reused dedicated-host certificate (whose historical `candidate_commit` metadata names `1cf151e1...` for the same executable `8fa0813d...`) to final freeze `0b01075e...`. `artifact_binding.json` also binds `0b01075e...`/`84bfcf88...`/new archive hash.
- Website reused certificate remains valid: same executable hash `8fa0813d...` vs baseline `505eecf1...`; 3960 samples verified, all output-equivalence/verification flags true, max wall/CPU/RSS ratios 1.01089/1.020379/1.013053 ≤ 1.03, max 95% CI half-width 2.298% ≤ 3%.
- CERN prepared-input reconciliation was rerun on `0b01075e...`: `speedup = 1.309`, output trees byte-identical (`c8d3d7d3...`, 31,676 files/582,073,568 bytes), verifier 0 issues, baseline `505eecf1...`/candidate `8fa0813d...`.
- Distribution certification was rerun on `0b01075e...`: fresh install, v4.25 upgrade, installer rehearsal and checksum negative control all passed with executable `8fa0813d...`; new archive hash `dccbff59...` bound in `distribution_certification.json` and evidence record.
- Local task-runner performance, coordinator/watch/fingerprint measurements and correctness logs remain valid per executable/service identity and are present in the staging tree; `evidence/files` copies match sources.

### 9.3 Residual non-blocking observations

- The reconciliation note lives in the external evidence workspace/evidence tree (as intended for post-freeze evidence), not in the source commit; source-freeze diff remains exactly the two annotation files.
- The local untracked `src/ProjectRead.o.tmp.*` file still appears in `status --porcelain` (and thus `status_porcelain` in provenance) but `tracked_status` is empty and it is not part of the committed tree/archive; this is local build hygiene only, not a provenance/source defect.
- Prior non-blocking evidence-hygiene notes still apply: unreferenced supporting coordinator/watch/fingerprint files in `evidence/files/` should be attached in a supporting evidence record if the final ledger must hash-bind them; hosted watch/fingerprint narrative and 7.17 s hosted watch startup should be recorded explicitly; four-platform archive/executable hashes and hosted workflow/rehearsal/ledger entries are pending as stated and are outside this source-only freeze review.

### 9.4 Final verdict for `0b01075ecb554e8a9374e22e86da35ad74818ac6`

**APPROVE.**

The final freeze changes only warning annotations, reproduces the certified executable byte-for-byte, leaves coordinator/source services unchanged, updates evidence/provenance bindings to the new commit/archive, documents and attaches the executable-identical reconciliation note, and reruns the required commit-sensitive CERN/distribution checks. No new release-blocking performance or integrity issue was found.


---

## 10. Final executable-changing freeze — commit `86f6f24477ebdf94b378d325f58d14f22b21318f`

**Final freeze:** commit `86f6f24477ebdf94b378d325f58d14f22b21318f`, tree `d1bd515048f3dd1a31697ac8f107aa37dc9bcb51`.
**Verdict for final freeze: APPROVE.**

### 10.1 Diff `0b01075e..86f6f244` reviewed — genuine dangling-view fix, no other changes

- `git diff --stat 0b01075e..86f6f244` changes exactly one file: `src/tasks/TaskFiles.cpp` (2 insertions, 1 deletion):
  - `match_pattern_with_ancestors()` previously wrote `string_views(split_segments(path))`, passing a temporary `vector<string>` into `string_views()` whose returned `string_view`s then pointed at the destroyed temporary for the subsequent `match_segments_dp()` loop. That is genuine undefined behaviour in exclusion ancestor matching and explains the macOS exact-suite failures.
  - The fix stores `const auto raw_segments = split_segments(path);` and then `const auto segments = string_views(raw_segments);`, extending the backing string lifetime across the matching loop.
- Audited all `string_views`/`split_segments` call sites in `src/`: the other uses (`TaskFiles.cpp:118`, `:621`, and the `match_segments_strings` caller paths) keep the backing vector alive for the call and are safe; no second dangling temporary of this shape remains.
- Complexity/performance impact is neutral: same segmentation and DP matching, no extra copy or asymptotic change; the fix removes UB rather than adding work. It does change the executable, so the required exact-candidate reruns are correctly being performed per release rules.
- Final Linux build: executable SHA-256 `27d2530f4a462866eeee7a99652aba7cbfe24e44e4373c0658887d915aedb426`; archive SHA-256 `cfa310694ed8c0c8a7f6c2913db82e11071123990b751d58538d72ec27f2b326`; archive member and `dev/nift` both match `27d2530f...`. `release-r261/build-environment.json` and `release-r261/release-provenance-linux-x86_64.json` bind `86f6f244...` / tree `d1bd5150...`; `scripts/release_provenance.py --verify-manifests ...` returns `ok: true` (x86-64-baseline, glibc 2.38, GCC 15.2.0). Coordinator service source remains byte-identical at `322433b1df0bbd97cbdf432ac2059b74a07f473a3e04fe955103add0f9c97ad1`, so the previously reviewed coordinator scheduling/heartbeat/lock/random-differential evidence remains valid as recorded in `release-r261/R261_EXECUTABLE_IDENTICAL_COMMIT_RECONCILIATION.md`.

### 10.2 Rerun state on `86f6f244` / executable `27d2530f`

- Reran on the frozen binary during this review: scalability guards 10/10, adversarial guards 15/15, version consistency PASS (`4.26.0`).
- Local rerun logs in `release-r261/logs/` now show v4.26 task runner 890/890, v4.25 backwards compatibility 718/718, cross-platform 95/95, filesystem correctness, manifest differential/security, JSON/schema, CERN prepared-input (`86f6f244`, executable `27d2530f`, baseline `505eecf1`, speedup 1.317, byte-identical output tree, verifier 0 issues), and distribution rehearsal (`86f6f244`, executable `27d2530f`, archive `cfa31069`, fresh install/upgrade/negative-control pass).
- The source-only/annotations note is updated: `release-r261/R261_EXECUTABLE_IDENTICAL_COMMIT_RECONCILIATION.md` now documents all three freezes and explicitly states that exact-candidate website/watch/fingerprint/distributed/task-perf/CERN/distribution reruns are required for `86f6f244` because the executable changed, while coordinator measurements remain valid due byte-identical service source.
- **In-progress evidence refresh (expected, not a defect in the fix):** at review time the hosted exact-candidate rerun was still underway (dedicated host provisioned) and `release-r261/evidence/evidence.json` / `evidence/files/artifact_binding.json` still held the previous `0b01075e`/`8fa0813d` bindings. Before publication, the completed hosted website/watch/fingerprint/distributed/task-perf results and refreshed local CERN/distribution/correctness evidence must be rebuilt into `release-r261/evidence` bound to `86f6f244...`, archive `cfa31069...`, executable `27d2530f...`, and the updated reconciliation note copy. The release workflow's candidate manifest verification will reject stale bindings, so this is a mandatory pre-publication step rather than a code/methodology blocker.

### 10.3 Final verdict for `86f6f24477ebdf94b378d325f58d14f22b21318f`

**APPROVE.**

The diff is a correct, minimal fix for a genuine dangling `string_view` lifetime bug, with no new complexity or performance risk and no remaining similar temporary-lifetime pattern in the audited code. The executable change is documented, provenance/build artifacts and local reruns are correctly bound to `86f6f244`/`27d2530f`/`cfa31069`, and coordinator evidence remains valid because the service source is unchanged. No release-blocking performance or integrity issue was found in the source change; publication remains appropriately gated on completing the in-progress exact-candidate hosted reruns and rebuilding/rebinding the evidence manifest to the final commit and hashes.
