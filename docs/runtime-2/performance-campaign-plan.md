# Runtime 2.0 performance campaign plan (prepared, NOT authorized)

Status: prepared after functional and integrated acceptance. No Linode instance
is provisioned and no spend is committed by this file. Provisioning requires the
owner's explicit spending authorization.

## Candidate and baselines

- Candidate: branch `runtime-2-diff-cert`, committed functional candidate after
  independent review; record the exact commit and binary SHA-256 in every run.
- Authoritative non-regression baseline: v4.12.0, built from its frozen source
  with the same compiler, flags and library versions.
- Additional comparison: v4.13.0 where useful.
- Toolchain: Ubuntu 24.04, GCC 15.2 profile (`g++-15 15.2.0-16ubuntu1`),
  `-std=c++17 -O2 -Wall -Wextra -pedantic -pthread`, Python 3.12+, cpufreq
  performance, transparent hugepages recorded, no other load on the host.

## Proposed host

- Linode `g6-dedicated-4`: 4 dedicated vCPU (AMD EPYC), 8 GiB RAM, 160 GiB SSD.
- Primary region `us-east`; one fallback region only if capacity is unavailable,
  recorded explicitly. A separate short-lived 4-vCPU website phase may reuse the
  same instance.
- Minimum checks before measurement: MemTotal >= 7600 MiB, 40 GiB free,
  `vm.mmap_rnd_bits=28`, PTY, loopback, isolated `/dev/shm`, unprivileged
  `tester` user, no competing jobs.
- Estimated list price: about US$0.15/hour (verify at provisioning). Bounded
  campaign: 12 hours primary + 6 hours contingency, hard spending ceiling
  **US$25 total**. Stop and delete immediately at the ceiling.

## Local guidance only (not certification)

`make bench-rt-vm` at `4039e082` on the local i7-12700H host (shared machine,
not publication evidence) showed the VM far ahead of v4.12.0 on instructions
and steady kernels: loop 112 vs 2,946, add 178 vs 4,828, call 550 vs 12,662,
array index 430 vs 5,209, push 429 vs 4,397, object member 745 vs 5,074,
string append 3,114 vs 8,953; fib call 382 vs 177,251 top-level and 382 vs
13,833 in a loop. Whole-process medians: fib(22) 4.91 ms vs 848.6 ms,
1M loop 17.2 ms vs 342.0 ms, 200k calls 9.36 ms vs 195.8 ms. The one visible
local concern is short-lived startup: 4.69 ms candidate vs 2.41 ms v4.12
(legacy path 3.13 ms), so startup/compile overhead is a named Linode target.
These numbers are guidance only; the official decision uses the Linode ABBA
campaign.

## Measurement protocol

- Paired ABBA ordering per workload: baseline/candidate, candidate/baseline,
  repeating; randomized rotation across workloads. Report medians, bootstrap
  confidence intervals and per-pair ratios.
- Warmups excluded; retain every raw sample, failed run and stderr/stdout digest.
- All official wall-clock measurements are Linode-only; local timings are not
  publication evidence.
- Functional golden output must match before a timing sample is accepted.
- Reject any sample with a VM compile fallback, replay or legacy execution when
  the workload is expected on the VM.
- Ordinary website generation must not execute the compiler or VM beyond the
  established `@import` syntax-check boundary; record NIFT_VM_STATS absence.

## Acceptance criteria

- Ordinary website generation: no material regression against v4.12.0; the
  established **3%** wall-clock non-regression criterion is release-blocking.
- Sequential VM execution: within 3% of its accepted VM baseline where that
  checkpoint applies, with no loss of static fast paths.
- Scripting: compare short-lived startup, compile/inference overhead, numeric
  loops, function calls, collection operations, mutation, dynamic dispatch,
  JSON injection, filesystem/process operations and concurrency. Report
  regressions by measured cause; substantial unexplained regression blocks
  acceptance.
- Retain the established mutation instruction-count guarantees (callgrind,
  deterministic) separately from wall clock.
- Existing checkpoint budgets (cp14b sort/map/filter, launch, prompt latency,
  literal/for scaling) are measured alone and decided explicitly.

## Matrix

1. Website generation: 4-vCPU all-core and applicable single-CPU runs, 10/100/
   1000/10000-page fixtures, clean and incremental.
2. Scripting: 43-workload corpus at the official sizes, VM-require and v4.12.0
   legacy baseline; separate cold/warm startup and steady-state.
3. Shell, filesystem, task-runner, build-system, concurrency and template-engine
   suites: functional pairs plus the established timing strata, using the same
   source ports recorded in the compatibility ledger.
4. Sanitizer/Tsan and mutation gates remain separate certification lanes and are
   not interleaved with timing runs.

## Evidence and cleanup

- Preserve per-run JSONL, environment fingerprint, source/tree hashes, binary
  hashes, compiler/library versions, instance ID/type/region, billing records,
  failed samples and acceptance calculations.
- Delete the instance through the provider API immediately after evidence
  retrieval; verify absence through the API and retain the deletion response.
- Publish nothing until final owner release authorization.
