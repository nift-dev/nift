# R3 concurrency snapshot sharing checkpoint

Status: local implementation and unit/sanitizer gate complete; official Linode
concurrency-suite certification is still outstanding.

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
