# R3 concurrency snapshot sharing checkpoint

Status: implementation, independent-review hardening, and official same-host
concurrency comparison complete; R6 release certification remains outstanding.

## Change

Parallel tasks spawned from the same compiled VM Program each called
`snapshot_isolate_program`, cloning the full Program/constants/atom snapshot into
every task record before admission. A per-Coro `ParallelProgramSnapshot` cache now
shares the immutable Program metadata and cached transfer metadata across tasks with
the same source Program, map identity/domain and `first` range; workers still clone
their own mutable execution image and each task retains its own seed/result graphs.

The cache key includes the source Program pointer, TransferProtoMap pointer/domain and
first range. `has_program_snapshot` is assigned last on cache hits. A cached-vs-uncached
equivalence and map-domain invalidation test was added to
`tests/runtime2/cp23/snapshot_constants_unit.cpp`.

## Local development evidence (not official)

Concurrency adapter `schedule`/`nested` fresh-process-shaped local invocations:

- schedule-1000: v4.14.0 88,460 KiB / candidate 55,004 KiB; output prefix and all
  result rows matched.
- schedule-10000: v4.14.0 median wall 0.87 s / 803,308 KiB vs candidate 0.59 s /
  464,444 KiB (~42% lower max RSS; ~32% lower wall), identical output MD5
  `6f9a4bd14a482ddb6ed682481158e3db`.

These are local development measurements only; the official Linode concurrency suite
must be rerun to quantify the regression recovery under campaign protocol.

## Tests

- `make -j4 test-runtime2-cp23`: PASS (117 coroutines cases, all cp23 units).
- `make -j4 test-runtime2-cp23-sanitize`: PASS (0 failures).
- `cp23-snapshot-constants-unit`: 324 checks, 0 failures, including cached hit,
  cross-map miss/invalidation, constants and atom metadata comparisons.
- `src/rt/host/process_posix.cpp` R1 and F6 controls remain unchanged and green.

## Pending

Official same-host Linode A/B for concurrency and build-system affected workloads;
template, filesystem/aggregate and final R6 certification remain in progress.


## Final candidate and official same-host concurrency result

Final candidate commit `6d03272b` (binary SHA-256 `05fe436f...`, local g++15)
was measured against published v4.12.0 and v4.14.0 binaries on one
`g6-standard-4` EPYC 7713 host. Medians (n=2) and tree RSS:

- schedule-1000/fresh: v4.14 268.2 ms / 86.3 MiB -> candidate 34.1 ms / 12.9 MiB
- schedule-10000/fresh: 2846.0 ms / 785.3 MiB -> 543.2 ms / 31.3 MiB
- schedule-10000/persistent: 6857.6 ms / 1945.3 MiB -> 1113.2 ms / 59.6 MiB
- tiny-10000/fresh: 2817.8 ms / 785.2 MiB -> 530.8 ms / 31.7 MiB
- tiny-10000/persistent: 4715.3 ms / 1945.2 MiB -> 854.4 ms / 59.9 MiB
- nested-100/persistent: 399.6 ms / 55.2 MiB -> 56.9 ms / 14.0 MiB
- wait-1000/fresh: 333.8 ms / 93.0 MiB -> 191.3 ms / 23.4 MiB
- fan-1000/persistent: 173.2 ms / 202.0 MiB -> 20.7 ms / 13.5 MiB
- mixed-64/fresh: 141.6 ms -> 82.0 ms
- process-100/fresh: 194.1 ms -> 130.3 ms; process-1000/persistent: 1946.7 ms ->
  1506.7 ms
- queue-10000/persistent: 1584.1 ms -> 1674.2 ms (+5.7%, n=2 noise);
  mutex-8-4 small cells also noisy and mixed.

All 324 raw rows exited 0 and per-cell output SHA-256 values matched across
versions. R1 process-launch fixes account for the process cells; snapshot
sharing, conditional input release, and awaited-queue priority account for the
scheduling/memory recovery. Queue/mutex residuals are small-sample noise flags,
not confirmed regressions, but should be watched in R6.

## Hardening and final tests

- `6d03272b` charges symlink-leaf markers and canonical-parent entries before
  allocation, releases inputs in starved/swept terminal paths, clears flags in
  GC/release paths, and rejects shared/future snapshot constants before encoding
  registers state. `cp23-snapshot-constants-unit` now has 412 checks.
- `test-runtime2-cp23-sanitize` and `test-runtime2-cp23-tsan`: PASS (ownership
  728, contention 636, admission 434, reporting 280, rejected-wait 212 checks).
- `test-runtime2-cp23` subset (`snapshot-constants`, `cancellation`,
  `cp23-cp19-combined`) and `test-runtime2-host-memory` PASS after final changes.
- Raw evidence: `/home/nick/Repositories/nift/recovery-v4.15.0/final/` and
  report: `docs/performance/v4.15.0-recovery-report.md`.
