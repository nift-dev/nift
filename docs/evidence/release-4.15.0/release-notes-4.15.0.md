# Nift v4.15.0 — Performance recovery

Nift v4.15.0 is the performance-recovery release on the Runtime 2.0
foundation. It recovers the major concurrency memory and scheduling
regressions, restores process-launch and filesystem-traversal performance,
and improves build-system action orchestration without changing the public
language, template, process or filesystem contracts.

## Highlights

### Concurrency memory and scheduling

Parallel tasks compiled from the same source Program now share one immutable
Program snapshot and transfer metadata while keeping independent mutable
execution images and per-task seed/result graphs. Task inputs are released as
soon as a record can no longer execute, and awaited queued tasks are promoted
without starving unrelated queued work in ordinary cases.

Controlled same-host EPYC 7713 measurements against published v4.14.0:

- `schedule-10000` fresh: **2846.0 -> 543.2 ms (5.24x faster)** and peak tree
  RSS **785.3 -> 31.3 MiB (-96.0%)**.
- `schedule-10000` persistent: **6857.6 -> 1113.2 ms (6.16x faster)** and peak
  tree RSS **1945.3 -> 59.6 MiB (-96.9%)**.
- `tiny-10000` fresh/persistent: **5.31x / 5.52x faster**, with about **96%**
  lower peak tree RSS.
- `nested-100` persistent: **7.02x faster**; `fan-1000` persistent:
  **8.37x faster**; `schedule-1000` fresh: **7.87x faster**.
- `mixed-64` fresh and `wait-1000` fresh also improve (1.73x and 1.74x).

All output hashes matched across participants in the controlled cohorts, and
the full candidate concurrency inventory completed with 10,290 measured
observations across 608 supported cells and a passing independent audit.
Small queue/atomic/mutex cells remain sensitive to host timing and are
reported transparently; repeated queue-10000/mutex/no-op measurements did not
confirm the earlier small-sample outliers.

### Process execution, shell and filesystem traversal

The process-launch correction restores external-command and shell process
performance to v4.12.0 levels:

- `external-100`: **350.09 ms (v4.14.0) -> 129.28 ms**, matching v4.12.0
  (129.60 ms).
- `processes-1000`: **5647 ms -> 1389 ms**, matching v4.12.0 (1339 ms).
- `traverse-100000`: **2964.9 -> 1228.5 ms (2.41x faster)**, with RSS parity.
- `copy-10000` repeat: candidate within 0.6% of v4.14.0, removing the earlier
  single-sample outlier; startup command-capture/file-roundtrip recover most
  of the excess over v4.12.0.
- `external-100` in repeated residual checks: **93.19 ms candidate vs 93.21 ms
  v4.12.0 vs 238.90 ms v4.14.0**.

### Build-system action dispatch

Tiny build-action orchestration follows the process-launch recovery:
`tiny/100/full` is **0.64x**, `tiny/1000/full` **0.70x**,
`tiny/10000/full` **0.76x**, and `batch10` **0.88x** of v4.14.0. Repeated
no-op measurements were within 2.6% (57.6 vs 56.1 ms); the earlier +15%
single-run outlier is not confirmed.

### Template engines and scripting

All 43 applicable Nift template cells were measured three-way against
same-host source-built v4.12.0, v4.14.0 and the candidate: 31/43 are faster
than v4.12.0, all source-reuse cells are at or faster than v4.12.0, and the
remaining fresh-process deltas are sub-millisecond startup variation. The
historical template RSS anomaly was a harness parent-RSS accounting artifact,
not an engine regression.

Bounded scripting profiling of frequency-count, map-set and function-calls
showed no broad regression: Callgrind instruction counts are 436.9M vs v4.13
429.5M and v4.14 449.4M (frequency-count), 168.2M vs 167.5M / 169.9M
(map-set), and 51.77M vs 51.24M / 51.77M (function-calls). The remaining
map-set safety-guard cost is small and bounded; function-calls matched or
outperformed baseline in the repeated controlled run, and frequency-count
remains within low-single-digit noise of the v4.13 reference.

## Compatibility and safety

- C ABI remains 1.4; no language, template, process or filesystem contract
  changes are introduced.
- Snapshot constants containing shared/future state are rejected before
  encoding can register state; GC/release paths clear snapshot flags
  consistently.
- Glob results preserve exact ordering, deduplication, symlink and dot
  semantics while charging leaves, parent caches and path storage to the
  memory budget before allocation.
- Independent final review of code candidate `6d03272b` returned APPROVE with
  no correctness, ownership, safety, budget or semantics blockers.

## Qualification

Performance evidence: `docs/performance/v4.15.0-recovery-report.md` and
`/home/nick/Repositories/nift/recovery-v4.15.0/`. Correctness gates include
the release-cert aggregate (26/26), CP23 sanitizer/TSan units, host memory
budget tests, glob parity/order tests, and the maintained GitHub Actions
matrix. R6 full-suite build orchestration and some long suite runs remain
explicitly listed in the recovery report where they were not completed within
this pass; they are not claimed green.
