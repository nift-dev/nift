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

## Correctness checks run

`make -j4 test-rt-host test-runtime2-process-capture test-cp20-shell-spawn test-cp20-fd-leak test-process-hardening`:
PASS. Host process unit reported 1469 checks / 0 failures and managed-pgid cleanup 10002
checks / 0 failures; CP20 shell spawn and fd-leak, process capture, and process hardening
suites passed.

## Remaining work

- Run R0/R1 official same-host Linode comparisons (v4.12.0, v4.14.0, candidate; Runtime
  2.0 vs legacy where supported) for shell processes/startup/external-100, concurrency
  process cells, and tiny build actions.
- Continue R2 template, R3 concurrency memory/scheduling, R4 filesystem/aggregates, R5
  build attribution and R6 certification before any v4.15.0 release preparation.
