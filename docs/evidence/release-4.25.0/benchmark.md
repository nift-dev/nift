# v4.25.0 benchmark and workflow evidence

Raw paired ABBA samples are in `benchmark_evidence.json` (and the raw shared-host
run in the campaign evidence directory). The workflow demonstration is in
`agentic_workflow_evidence.json`.

## Methodology

- Candidate: Nift v4.25.0; baseline: Nift v4.24.0 (unchanged release binary).
- Paired interleaved ABBA ordering, 100 blocks (200 samples per binary) for
  simple dispatch, structured task invocations, website incremental no-op and
  full builds unless noted. Targeted builds used 50 blocks (100 samples per
  binary). 95% CI = mean +/- 1.96*sd/sqrt(n); precision target was 3% half-width.
- Overhead/functional/tool comparisons ran on a temporary Linode
  `g6-standard-2` (2 vCPU, 4 GiB, us-sea, Ubuntu 24.04.5). Website comparisons
  were rerun on a temporary dedicated `g6-dedicated-2` because the shared host
  occasionally produced multi-second host stalls. Both temporary Linodes were
  deleted after evidence collection.
- Website full-build runs reset a fresh 1000-page project copy, synchronised the
  filesystem outside the timed region, and used `/usr/bin/time -f %M` for peak
  RSS. Warm fixtures were built with the baseline binary before paired copies
  were made.
- Synthetic microbenchmark times are not claims of compile/test acceleration;
  cache-hit figures measure avoided work.

## Existing named-task dispatch and website regression (v4.25 vs v4.24)

| Workload | v4.24 mean | v4.25 mean | v4.25/v4.24 | 95% CI half-width |
|---|---:|---:|---:|---:|
| Simple uncached task dispatch | 5.837 ms | 5.901 ms | 1.011x | 1.68% / 1.67% |
| Structured task no-change | - | 5.262 ms | - | 1.55% |
| Structured task dry-run | - | 5.156 ms | - | 2.13% |
| Website incremental no-op (1000 pages) | 19.471 ms | 19.405 ms | 0.997x | 1.08% / 0.87% |
| Website targeted single page (1000 pages) | 7.142 ms | 7.213 ms | 1.010x | 1.49% / 1.43% |
| Website full build (1000 pages) | 200.93 ms | 199.84 ms | 0.995x | 0.87% / 0.39% |
| Website full-build peak RSS | 8,978 KiB | 9,098 KiB | +120 KiB (+1.3%) | - |

The v4.24 binary remains within the 3% threshold on existing named-task
dispatch and website generator workloads. File-syscall profiling of an ordinary
incremental website build recorded an identical 82 file syscalls and zero
references to `.nift/task-cache` or `.nift/tasks` for both binaries.

## Task runner functional workloads (v4.25, Linux x86_64)

| Workload | Result |
|---|---|
| 1000-node dependency chain dry-run | 128.85 ms (95% CI 2.52%) |
| 1000 independent dirty outputless tasks (`--jobs 16`) | 2.307 s total |
| 1000 independent outputless tasks, no changes | 0.070 s total |
| Outputless cache hit from shared cache | 5.8 ms vs 185 ms original execution |
| 8 MiB artifact A -> B -> A restoration | 45.7 ms restore vs 63.6 ms original execution |
| Shared cache across linked Git worktrees | first 11.3 ms; second worktree 6.5 ms `cache-hit` (`shared-local`) |
| 8 concurrent identical cacheable processes | 0.534 s wall; 1 producer execution; 7 `cache-hit` |
| 24-unit C++ compile/link/test workflow | cold 0.378 s; warm 8.3 ms; deleted-build restore 14.0 ms |

## Competing lightweight tools (same Linode, 200 samples each, 95% CI <=1.84%)

| Scenario | Make | Ninja | Nift | `/bin/sh` |
|---|---:|---:|---:|---:|
| Simple dispatch | 4.17 ms | 5.77 ms | 5.70 ms | 1.52 ms |
| Incremental no-change target | 2.66 ms | 5.98 ms | 5.31 ms | - |

These tools are not penalised for lacking Nift's graph/cache capabilities;
the comparison only covers the lightweight dispatch/no-change overhead they
share. Turborepo, Nx, Just, Task and Bazel were not installed on the benchmark
host and are not claimed.

## Real-world bounded agentic / CI workflow

| Scenario | Outcome |
|---|---|
| Python tests repeated unchanged | 62.1 ms cold -> 2.9 ms `up-to-date` |
| Agent edit then test | 58.1 ms executed (passing edit) |
| Agent revert to previous source | 3.4 ms `cache-hit` (original 57 ms) |
| Git branch switch back to base | 3.6 ms `cache-hit` |
| Fresh Git worktree, shared cache | 3.4 ms `cache-hit` |
| 24-unit C++ cold build/link/test | 3.223 s |
| Single-file C++ edit | 0.378 s; only `obj07`, `link` and `test` executed |
| C++ revert to previous source | 8.2 ms restored result |
| Deleted `build/` directory | 16.2 ms restored executable; no compiler |
| Failed pipeline then fix | failure 9.6 ms; fixed run executed only `badcheck` 10.3 ms (link reused) |
| Six concurrent agents, identical slow check | 0.522 s wall; 1 execution; 5 `cache-hit` |

## Limitations disclosed

- Microbenchmark absolute times are host-specific; only paired ratios are used
  for regression conclusions.
- The earlier shared-plan Linode run exhibited rare multi-second host stalls;
  its raw samples are retained in the campaign evidence but the website table
  above uses the dedicated-instance run with no outliers. The shared host run's
  means were distorted by a 3.6 s baseline stall; medians agreed closely.
- `estimated_saved_ms` and historical durations measure avoided execution, not
  faster execution of work that still runs.
- Cache hit timing still hashes declared inputs; larger input trees shift the
  balance toward avoiding expensive command work rather than raw startup cost.
