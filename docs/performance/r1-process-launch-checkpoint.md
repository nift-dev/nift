# R1 process launch checkpoint — candidate evidence

Status: local implementation and focused correctness verification complete; official
same-host Linode certification is still required before release claims.

## Finding

Runtime 2.0 `run()`/`cmd()` and simple shell launches use the Host POSIX process layer.
For ungrouped launches (`own_group=false`), `ProcessGroup` keeps `pgid == -1`. Its
destructor still ran a full Linux `/proc` scan on every completed child because it
checked `if (!absent)` without first requiring a real managed process group. The scan
allocated a `ProcInfo` for every process in `/proc`, which dominated short child-process
workloads and scaled with machine process count.

## Change

`src/rt/host/process_posix.cpp`: skip the `/proc` membership scan and
`forget_managed_pgid` path when `pgid <= 1` (ungrouped launches cannot have a managed
process group). Grouped/job-control/background paths are unchanged.

## Local development measurement (not official)

Workload: one Nift script looping 1000 times with `run("/usr/bin/true")` checking
`launched` and `exit_code`; fresh process per invocation; three runs on the same local
host (medians shown in parentheses):

- Published v4.12.0 binary: `0.74`, `0.67`, `0.69` s (0.69 s)
- Published v4.14.0 binary: `2.63`, `2.73`, `2.75` s (2.73 s)
- Candidate binary: `0.57`, `0.56`, `0.55` s (0.56 s)

This local check confirms the direction and magnitude of the identified cause; it is not
a substitute for the required controlled Linode A/B across all shell, concurrency and
build workloads.

## Official Linode same-host check

One fresh `g6-standard-4` Linode in `us-east` (instance `113785631`, verified price
`$0.072/hour` / `$48/month` before provisioning) ran 15 alternating observations (5 per
binary) of the same 1000-child `run()` script on CPU 0:

- v4.12.0: median **0.956 s** (range 0.919–0.987 s)
- v4.14.0: median **2.542 s** (range 2.340–3.027 s)
- candidate: median **0.921 s** (range 0.907–0.950 s)

The candidate removes the 2.66× slowdown and is ~0.96× of the v4.12.0 baseline on this
single controlled workload. Raw output is retained in `r1-linode-evidence.json`. The
instance was deleted and confirmed absent via API; instance duration was 0.095 h
(projected cost ~$0.01). This is a focused R1 process validation, not the full
R0/R6 suite certification.

## Correctness checks run

`make -j4 test-rt-host test-runtime2-process-capture test-cp20-shell-spawn test-cp20-fd-leak test-process-hardening`:
PASS. Host process unit reported 1469 checks / 0 failures and managed-pgid cleanup 10002
checks / 0 failures; CP20 shell spawn and fd-leak, process capture, and process hardening
suites passed.

## Independent review and permanent regression control

Focused independent review approved the production change as sound for managed group
cleanup, ungrouped ownership, cancellation, descendant handling, launch error cleanup,
job control and non-Linux behavior. It identified that the F6 mutant gate still matched
the old scan condition and that the ungrouped scan needed a deterministic control.

Added `ungrouped` to `tests/rt/host_f6_cleanup_unit.cpp` (asserts `pgid() == -1`, zero
wrapped `/proc` enumeration and unchanged managed-pgid attribution on destruction) and
retargeted the always-scan mutant in `tests/runtime2/f6_cleanup_controls.py` to the
ungrouped case. Normal cases and all five source mutants pass; the mutant fails for the
expected reason.

## Remaining work

- Run R0/R1 official same-host Linode comparisons (v4.12.0, v4.14.0, candidate; Runtime
  2.0 vs legacy where supported) for shell processes/startup/external-100, concurrency
  process cells, and tiny build actions.
- Continue R2 template, R3 concurrency memory/scheduling, R4 filesystem/aggregates, R5
  build attribution and R6 certification before any v4.15.0 release preparation.


## Final v4.15.0 recovery confirmation (same host)

On the final `g6-standard-4` EPYC 7713 host (candidate `6d03272b`, binary
SHA-256 `05fe436f...`):

- shell startup `external-100`: v4.12 129.60 ms, v4.14 350.09 ms, candidate
  129.28 ms (20 samples); command-capture 4.58 / 7.47 / 5.05 ms; file-roundtrip
  6.38 / 11.47 / 7.03 ms.
- shell selected cohort: processes-1000 v4.12 1339 ms, v4.14 5647 ms,
  candidate 1389 ms; processes-100 v4.12 133.8 ms, v4.14 339.3 ms, candidate
  124.7 ms.
- concurrency process-100/fresh 194.1 -> 130.3 ms; process-1000/persistent
  1946.7 -> 1506.7 ms; process-many-failures/fresh 177.8 -> 103.0 ms;
  process-mixed/fresh 202.8 -> 118.9 ms.
- build tiny full actions: 100 222.5 -> 143.0 ms (0.64x), 1000 1929.7 ->
  1348.8 ms (0.70x), 10000 23178 -> 17578 ms (0.76x); batch10 91.8 -> 81.1 ms.
  Noop showed a single-run variance outlier (60.5 -> 69.4 ms; earlier runs
  parity) and is not a confirmed regression.

Raw evidence is in `/home/nick/Repositories/nift/recovery-v4.15.0/final/`.
R1 is recovered across shell, concurrency, and tiny-build measurements; full
R6 cross-platform/CI certification remains outstanding.
