# Nift v4.26 continuation 2 — Linode certification, distributed hardening and website regression check

## Delivered since commit cf284e48

- **Resource-aware distributed scheduling**: client submits task `resources.cpu`/`memoryMb`; coordinator filters pending jobs against worker CPU/memory; workers report physical memory on Linux. Existing platform matching retained.
- **Coordinator restart recovery**: coordinator persists jobs/workers to `coordinator-state.json` (0600, atomic replace); on restart running jobs are requeued to pending and completed/pending job records survive.
- **Remote packed restore optimisation**: client pack chunk size raised to 10,000 objects (server limit) and server buffers pack output (1 MiB flush). Local 20,000-object remote restore improved from ~3.47 s to ~2.79 s; still slower than ~0.7 s synthetic regeneration and documented as an integrity/population trade-off.
- **Linux event-driven watch**: inotify watches on project directories (with cache/VCS/node_modules exclusions, bounded at 4096 watches), poll timeout fallback, event draining; non-Linux keeps polling fallback.
- **Task code size/memory optimisation**: GCC-only `#pragma GCC optimize("Os")` on task translation units (except TaskModel parser to preserve graph speed), plus Linux `-ffunction-sections -fdata-sections -Wl,--gc-sections`; release strip retained. This brought executable text from 11.73 MB to 10.66 MB (baseline v4.25 10.63 MB) while keeping website hot paths at -O2. Local 50k graph listing 477 ms / dry-run 197 ms; 100k listing ~1.04 s / dry ~0.39 s; 500k listing ~4.92 s / dry ~2.12 s (measured before final pragma, same order).
- **Linode access**: loaded token from `/home/nick/.bashrc` without printing/committing it; verified read-only account access. Provisioned four isolated dedicated-CPU Linodes (see below).

## Dedicated Linode website certification (1000-page fixture)

Linode `nift-v426-r8-a` (g6-dedicated-4, us-sea, AMD EPYC 7713, 4 vCPU/8 GB, Debian 12), candidate built on host with final Makefile (task -Os pragma + GC + strip), baseline v4.25 built on same host/compiler/flags:

- Output tree equality: **true**.
- Final regression run (`website_regression_1000_linode_final.json`): full build candidate 113.98 ms vs baseline 113.98 ms (ratio 1.0001, CI 0.03%); targeted 15.64 vs 15.62 ms (ratio 1.037, CI 6.68% — raw medians effectively equal); single edit 31.77 vs 31.78 ms (1.012, CI 2.75%); noop raw medians 31.74 vs 31.68 ms (paired mean ratio 1.106, CI 8.4% — host time-slice quantisation; a separate 40-pair run measured 15.53 vs 15.50 ms, ratio 1.002). Single-sample RSS in regression: candidate 8,640 KiB vs baseline 8,976 KiB (-3.7%); a separate 8-pair series measured 8,624 vs 8,292 KiB (+4.0%) — RSS is within measurement noise around the v4.25 baseline but should be re-certified with ≥30 pairs in the final campaign.
- Earlier unstripped -O2 candidate on the same host showed +12.6% RSS and +16.8% noop in one series; task-code size reduction + GC removed the mapped-text growth while preserving noop/full/targeted performance.

## Cross-machine distributed certification (partial)

Three hosts active during this session: a (coordinator/client), c and d (workers). Tested:
- Coordinator scoped tokens (`clienttok`/`workertok`, project `demo`), workers on independent Linode hosts, 4 s tasks with 2 s lease (lease heartbeat renewal), output restore to client, verified outputs `a`, `b`, `hello-cross`.
- Result: all tasks `executed`, `source: distributed-worker`, worker `localhost-worker-24213`; output files correct (`distributed_crossmachine_r8.json`).
- Earlier coordinator security tests remain passing (project scoping, token-bound worker ids, stale/duplicate completion, secret-local, unsafe cwd/output rejection, inventory token-hash removal/scoping).
- Not yet completed: four-host scaling, mid-job worker kill/failure recovery, coordinator restart during active jobs, network interruption, source revision/workspace isolation certification.

## Test status

- v4.26 task runner: **608 checks, 0 failures** (after final changes).
- v4.25 task runner: **718 checks, 0 failures**.
- Portable cross-platform on Linux: **95 checks, 0 failures**.
- JSON smoke/adversarial, commands smoke, config validation, version consistency: pass.
- Website output equality on dedicated Linode: pass.

## Provisioned infrastructure (left running for continuation; no cleanup yet)

| Linode ID | Label | Type | Region | IPv4 | Purpose |
|---:|---|---|---|---|---|
| 115396770 | nift-v426-r8-a | g6-dedicated-4 | us-sea | 172.232.172.8 | coordinator/client, website benchmark |
| 115396774 | nift-v426-r8-b | g6-dedicated-4 | us-sea | 172.238.33.10 | worker (SSH intermittently reset) |
| 115396777 | nift-v426-r8-c | g6-dedicated-4 | us-sea | 172.239.171.235 | worker |
| 115396781 | nift-v426-r8-d | g6-dedicated-4 | us-sea | 172.238.35.233 | worker |

All tagged `nift-v426-r8`. No other campaign resources touched. Token not printed or committed.

## Remaining campaign work

1. CERN route-context/prepared-HTML publication profiling and optimisations (not yet implemented); filesystem publication and fresh-output contract; full CERN fixture reproduction.
2. Broader lockfile slices (pnpm/Yarn/Bun/Cargo/Python/Go/.NET/Maven/Gradle), pruned-workspace actual builds, source-level boundary checks.
3. Custom adapter script discovery/caching, real-world adapter validation.
4. Cross-platform observed/audit, Merkle/incremental fingerprint acceleration, large external-input benchmarks.
5. Full distributed certification: four hosts, failure/restart/network tests, isolated per-job source/workspaces, critical-path/priority scheduling, persistent HTTP pool.
6. Framework discovery/JUnit/JSON result aggregation and duration-aware test scheduling.
7. Watch-persistent services/restart policies and Windows services.
8. Full website corpus campaign (10k/100k/1M/multi-million, CERN/OpenUSD/etc), Runtime 2.0 hosted matrix, cross-platform CI, competitive Turborepo/Nx benchmarks, independent reviews, final docs/release readiness.
