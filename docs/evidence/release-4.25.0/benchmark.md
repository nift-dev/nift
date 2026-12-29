# v4.25.0 benchmark and workflow evidence

Raw paired ABBA samples are in `benchmark_evidence.json`; the workflow
demonstration is in `agentic_workflow_evidence.json`.

## Methodology

- Candidate: Nift v4.25.0 (binary SHA-256
  `bbd351cdfab7fbaf0b834e9ebf16a0cbb38d8d8b172133d599b812eafa8eaba3`);
  baseline: Nift v4.24.0.
- Host: one temporary Linode `g6-dedicated-2` (2 vCPU, 4 GiB, us-sea,
  Ubuntu 24.04.5, g++ 13, GNU Make, Ninja). It was deleted after evidence
  collection.
- Paired interleaved ABBA measurements: 300 blocks (600 samples per binary)
  for simple dispatch, structured task invocation, website incremental
  no-op/targeted/full builds and tool comparisons. 95% CI =
  mean +/- 1.96*sd/sqrt(n). Every paired comparison below achieved a 95% CI
  half-width under 2% (target: 3%). 1000-node dry-run timing used 30 samples.
- Website full builds reset a fresh 1000-page project copy and synchronised the
  filesystem outside the timed region; peak RSS was measured with
  `/usr/bin/time -f %M`.
- Synthetic microbenchmarks are host-specific; only paired ratios support
  regression conclusions. Cache hits measure avoided work, not faster execution
  of work that still runs.

## Existing named-task dispatch and website regression (v4.25 vs v4.24)

| Workload | v4.24 mean | v4.25 mean | v4.25/v4.24 | 95% CI half-width |
|---|---:|---:|---:|---:|
| Simple uncached task dispatch | 3.321 ms | 3.364 ms | 1.013x | 1.44% / 1.43% |
| Structured task no-change | - | 2.901 ms | - | 1.75% |
| Structured task dry-run | - | 2.779 ms | - | 1.66% |
| Website incremental no-op (1000 pages) | 20.465 ms | 20.418 ms | 0.998x | 1.64% / 1.60% |
| Website targeted single page (1000 pages) | 7.588 ms | 7.614 ms | 1.004x | 1.88% / 1.93% |
| Website full build (1000 pages) | 206.02 ms | 205.82 ms | 0.999x | 0.99% / 1.11% |
| Website full-build peak RSS | 8,952 KiB | 9,084 KiB | +133 KiB (+1.5%) | - |

The v4.25 candidate preserves v4.24 named-task dispatch and website generator
performance/memory within the established thresholds. A paired syscall audit
of an ordinary incremental website build recorded identical 82 file syscalls
and zero `.nift/task-cache`/`.nift/tasks` references for both binaries.

## Task runner functional workloads (v4.25, Linux x86_64)

| Workload | Result |
|---|---|
| 1000-node dependency chain dry-run | 87.48 ms (95% CI 1.73%) |
| 1000 independent dirty outputless tasks (`--jobs 16`) | 2.022 s total |
| 1000 independent outputless tasks, no changes | 0.041 s total |
| Outputless cache hit from shared cache | 2.9 ms vs 170 ms original execution |
| 8 MiB artifact A -> B -> A restoration | 28.4 ms restore vs 40.3 ms original execution |
| Shared cache across linked Git worktrees | first 6.5 ms; second worktree 3.3 ms `cache-hit` (`shared-local`) |
| 8 concurrent identical cacheable processes | 0.522 s wall; 1 producer execution; 7 `cache-hit` |
| 24-unit C++ compile/link/test workflow | cold 0.251 s; warm 5.7 ms; deleted-build restore 9.9 ms |

## Competing lightweight tools (same 300-block paired host)

| Scenario | Make | Ninja | Nift | `/bin/sh` |
|---|---:|---:|---:|---:|
| Simple dispatch | 2.40 ms | 3.21 ms | 3.15 ms | 0.99 ms |
| Incremental no-change target | 1.70 ms | 3.23 ms | 2.67 ms | - |

All tool CI half-widths were <=0.8%. Make/Ninja are not penalised for lacking
Nift's graph/cache capabilities; only the shared lightweight dispatch/no-change
overhead was compared. Turborepo, Nx, Just, Task and Bazel were not installed
on the host and are not claimed.

## Real-world bounded agentic / CI workflow

| Scenario | Outcome |
|---|---|
| Python tests repeated unchanged | 63.1 ms cold -> 3.2 ms `up-to-date` |
| Agent edit then test | 58.4 ms executed (passing edit) |
| Agent revert to previous source | 3.6 ms `cache-hit` (original 58 ms) |
| Git branch switch back to base | 3.5 ms `cache-hit` |
| Fresh Git worktree, shared cache | 3.3 ms `cache-hit` |
| 24-unit C++ cold build/link/test | 3.205 s |
| Single-file C++ edit | 0.378 s; only `obj07`, `link` and `test` executed |
| C++ revert to previous source | 8.8 ms restored result |
| Deleted `build/` directory | 16.7 ms restored executable; no compiler |
| Failed pipeline then fix | failure 10.9 ms; fixed run executed only `badcheck` 10.4 ms (link reused) |
| Six concurrent agents, identical slow check | 0.525 s wall; 1 execution; 5 `cache-hit` |

## Limitations disclosed

- The workflow is a bounded self-contained Python/C++ demonstration, not a full
  Hugging Face Transformers migration campaign; that larger experiment remains
  a separate post-release session per the campaign brief.
- Directory modes/timestamps and ACL/xattrs are not preserved by artifact
  restoration; regular-file mode bits, directories and symlinks are.
- `estimated_saved_ms` measures historical reused duration, not wall-clock
  speedup in a parallel workflow.
