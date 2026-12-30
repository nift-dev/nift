# v4.25.0 benchmark and workflow evidence

Raw data:

- `benchmark_evidence.json` — final 300-block v4.25.0 vs v4.24.0 paired run.
- `agentic_workflow_evidence.json` — bounded real-world workflow demonstration.
- `competitive_runners_evidence.json` — clean 100-block tool dispatch, scaling
  and workflow comparison (merged from the two clean dispatch/scale files).
- `website_regression_10k.json`, `website_regression_100k.json`,
  `website_regression_100k_single_edit_focused.json` and
  `website_single_edit_diagnostics_100k.json` — large-site website comparisons
  and cause diagnostics against v4.24.0 (with syscall summaries in
  `website_100k_syscall_*.txt`).

## Methodology

- Candidate: Nift v4.25.0, Linux x86_64 binary SHA-256
  `505eecf1697c871bc2f7dfc207fabbcd9c76e5c7b283a263102895baaf0f4ba9`.
  Baseline: Nift v4.24.0 binary SHA-256
  `1de2f2bc439097b1225755c16b4ab56e3e69d899f85b583542d1833f05ad35c9`.
  i386 candidate binary: `0077073fb405ad5f2a14c9345bf5df3447da64c2760c923462aa61968b8a09a7`.
- Hosts: the formal 300-block run, competitive run and original 100k-page run
  used one temporary dedicated `g6-dedicated-2` Linode (2 vCPU, 4 GiB, us-sea,
  Ubuntu 24.04; g++ 13, GNU Make, Ninja, Bun 1.5.0, Just 1.43.0, Task 3.44.1,
  Turbo 2.5.6, Nx 20.8.2, Bazel 9.4.0). The final 10,000-page precision rerun
  and 100,000-page cause diagnostics used a temporary dedicated
  `g6-dedicated-4` Linode (4 vCPU, 8 GiB, same image/region). Both instances
  were deleted after evidence collection; no background Nx/Bazel/Node daemons
  were left runnable during clean runs. Absolute milliseconds differ across the
  two hosts; only paired ratios within a run are used for regression conclusions.
- Paired interleaved ABBA measurements: **300 blocks** (600 samples per binary)
  for simple dispatch, structured task invocation, 1000-page website
  incremental no-op/targeted/full-build, and lightweight tool comparisons.
  95% CI = mean +/- 1.96*sd/sqrt(n); paired ratios use per-block paired ratios.
  All reported final 300-block categories achieved a CI half-width <=3%
  (most <2%). Functional checks use end-to-end runs as documented.
- Clean competitive dispatch used 100 blocks and Nx daemon enabled for dispatch
  only (stopped immediately afterward); scaling/workflows used Nx daemon
  disabled and Bazel shutdown between builds. The competitive suite uses a
  different child-output setup and fixtures from the formal 300-block suite, so
  absolute milliseconds are comparable only within each suite; paired ratios
  are the regression/comparison signal.
- Website full builds use fresh copies and synchronised filesystems outside the
  timed region; peak RSS is measured with `/usr/bin/time -f %M`.
- Synthetic microbenchmarks are host-specific; cache hits measure avoided work,
  not faster execution of work that still runs.

## Formal named-task and website regression (v4.25 vs v4.24, 300 blocks)

| Workload | v4.24 mean | v4.25 mean | v4.25/v4.24 | 95% CI half-width |
|---|---:|---:|---:|---:|
| Simple uncached task dispatch | 3.851 ms | 3.912 ms | 1.016x | 0.34% paired |
| Structured task no-change | - | 3.338 ms | - | 0.12% |
| Structured task dry-run | - | 3.259 ms | - | 0.18% |
| Website incremental no-op (1000 pages) | 23.514 ms | 23.489 ms | 0.999x | 0.45% paired |
| Website targeted single page (1000 pages) | 8.864 ms | 8.869 ms | 1.001x | 0.42% paired |
| Website full build (1000 pages) | 218.03 ms | 219.43 ms | 1.006x | 0.97% |
| Website full-build peak RSS | 8,944 KiB | 9,072 KiB | +128 KiB (+1.4%) | - |

The v4.25 candidate preserves v4.24 website correctness, output bytes,
performance and memory within the established thresholds. A paired syscall
audit of an ordinary incremental website build recorded identical 82 file
syscalls and zero `.nift/task-cache`/`.nift/tasks` references for both binaries
(`website-isolation.md`).

## Large-site website regression (v4.25 vs v4.24)

| Fixture / workload (4-core final 10k run; 2-core 100k run) | v4.24 mean | v4.25 mean | v4.25/v4.24 | 95% CI half-width |
|---|---:|---:|---:|---:|
| 10,000 pages, incremental no-op (120 blocks) | 125.176 ms | 125.182 ms | 1.000x | 2.38% paired |
| 10,000 pages, targeted page (20 blocks) | 63.940 ms | 63.940 ms | 1.000x | 0.06% paired |
| 10,000 pages, single edit (60 blocks) | 165.533 ms | 164.714 ms | 0.995x | 0.68% paired |
| 10,000 pages, full build (5 blocks) | 1.171 s | 1.172 s | 1.001x | 0.16% |
| 100,000 pages, incremental no-op (20 blocks) | 271.93 ms | 275.83 ms | 1.014x | 1.77% paired |
| 100,000 pages, targeted page (10 blocks) | 7.639 ms | 7.639 ms | 1.000x | 0.20% paired |
| 100,000 pages, full build (3 blocks) | 21.524 s | 21.563 s | 1.002x | 2.15% paired (max 2.33%) |
| 100,000 pages, single edit (80-block focused rerun) | 412.67 ms | 422.36 ms | 1.024x | 1.38% paired |

- Output trees were byte-identical: 10,000 pages (SHA-256
  `9a0a756a...78b3f291`) and 100,000 pages (`a4500467...f33c4160ff`).
- Peak RSS: 10,000 pages 12,888 vs 13,172 KiB (+284 KiB, +2.2% on a small
  absolute footprint); 100,000 pages 74,080 vs 73,976 KiB (unchanged).
- **10,000-page precision gap closed:** the earlier 12-block single-edit
  estimate had a 4.1% CI; the final 60-block rerun gives a 0.68% CI and a
  0.995x ratio (median block ratio 1.0001), with every category <=3% CI.
- **100,000-page single-edit cause analysis:** the old 2-core focused run
  measured +2.35% (CI 1.38%, median +0.8%). On the 4-core final host, an
  80-block paired diagnostic measured +1.50% wall ratio (+1.81% paired,
  CI 1.58%, median block +0.2%) unpinned and +2.27% wall ratio when pinned to
  one CPU (+2.39% paired, CI 0.87%, median +1.2%). User CPU was unchanged/lower
  and system CPU ~2% higher, leaving total CPU nearly equal. A paired
  `strace -f -c` profile of the same single-edit workflow recorded identical
  filesystem call counts (100,554 vs 100,539 `newfstatat`; identical `openat`
  155, `getdents64` 103, `read` 28, `mprotect` 1470 and other calls; 102,832 vs
  102,819 total), and `--version` startup walls were identical (3.414 vs
  3.421 ms, CI 0.42%). Config parsing, task-runner initialization and
  task-cache/filesystem activity therefore add no calls or startup cost; the
  residual sub-3% wall variance is host/filesystem scheduling variation or
  binary layout/cache effects, not an algorithmic regression. Output bytes
  remain identical and the difference is within the release threshold.

## Task runner functional workloads (v4.25, Linux x86_64)

| Workload | Result |
|---|---|
| 1000-node dependency chain dry-run | 97.25 ms (95% CI 1.48%) |
| 1000 independent dirty outputless tasks (`--jobs 16`) | 17.2 ms total |
| 1000 independent outputless tasks, no changes | 12.1 ms total |
| Outputless cache hit from shared cache | 4.2 ms vs 177 ms original execution |
| 8 MiB artifact A -> B -> A restoration | 32.2 ms restore vs 51.3 ms original execution |
| Shared cache across linked Git worktrees | first 7.9 ms; second worktree 4.1 ms `cache-hit` (`shared-local`) |
| 8 concurrent identical cacheable processes | 0.530 s wall; 1 producer execution; 7 `cache-hit` |
| 24-unit C++ compile/link/test workflow | cold 0.407 s; warm 6.8 ms; deleted-build restore 11.1 ms |

## Competing lightweight tools (100-block clean dispatch)

Ratios are Nift/tool means; <1 means Nift is faster.

| Tool | Nift mean | Tool mean | Nift/tool | Paired CI half-width |
|---|---:|---:|---:|---:|
| Make | 7.663 ms | 3.622 ms | 2.116x | 0.10% |
| Ninja | 7.149 ms | 7.034 ms | 1.016x | 2.48% |
| Just | 7.577 ms | 3.679 ms | 2.059x | 2.01% |
| Task | 7.686 ms | 33.100 ms | 0.232x | 1.92% |
| Turbo | 7.826 ms | 229.10 ms | 0.034x | 1.43% |
| Nx (daemon enabled) | 7.875 ms | 705.79 ms | 0.011x | 1.35% |
| Bazel | 7.747 ms | 391.11 ms | 0.020x | 2.55% |
| `/bin/sh -c 'printf hi'` | 7.7 ms (reference) | 1.49 ms | - | - |

Nift is slower than Make/Just for a trivial uncached command because those
tools have almost no declaration/config/planning layer; Nift is comparable to
Ninja and substantially faster than Task, Turbo, Nx and Bazel on this
equivalent dispatch fixture. Make/Ninja are not penalised for lacking Nift's
graph/cache capabilities; these are shared-dispatch overhead comparisons only.

Clean scaling and workflow evidence (`competitive_runners_evidence.json`) shows:

| Scale cold / unchanged | Nift | Make | Ninja | Task | Nx | Turbo | Bazel |
|---|---:|---:|---:|---:|---:|---:|---:|
| 100 tasks cold | 0.309 s | 0.124 s | 0.153 s | 0.757 s | 2.422 s | 1.428 s | 2.611 s |
| 100 tasks unchanged | 26.8 ms | 32.0 ms | 5.0 ms | 315.6 ms | 1963 ms | 615.8 ms | 701.5 ms |
| 1000 tasks cold | 3.027 s | 1.245 s | 1.498 s | 6.742 s | 12.368 s | 11.916 s | not run |
| 1000 tasks unchanged | 114.6 ms | 214.5 ms | 15.9 ms | 2658 ms | 7059 ms | 3825.7 ms | not run |
| 10000 tasks cold | 37.41 s | 13.16 s | 15.05 s | 71.80 s | not run | not run | not run |
| 10000 tasks unchanged | 1468 ms | 2773 ms | 114 ms | 29761 ms | not run | not run | not run |

All scaled runs produced correct updated outputs (`output_updated=true` in raw
evidence) and the workflow scenarios (basic rebuild/revert, deleted-output
recovery, failure recovery, branch/worktree, concurrent identical tasks,
8 MiB artifact restore, outputless tasks) completed with correct outputs and
zero unexpected execution counts. Turbo/Nx/Bazel warmups and results are
recorded verbatim in the JSON; Nx scaling was deliberately daemon-disabled, so
its CLI startup dominates at these tiny task durations. Nx/Bazel/Turbo are not
claimed at scales marked `not_applicable` in the evidence.

## Real-world bounded agentic / CI workflow

From the earlier bounded demonstration (`agentic_workflow_evidence.json`):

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
- Large-site measurements use generated website fixtures (10k/100k pages) for
  incremental/full build regression; the bounded agentic workflow remains the
  real-world end-to-end demonstration.
