# Nift v4.26 — Website generation regression certification

## Scope and revision

- Baseline: certified v4.25.0 tag `v4.25.0` = `a1e63417ec7346b7bb0caa17d5210bd1f6d9a147`; Linux x86_64 release binary from `v425-work/release-4.25.0/nift-4.25.0-linux-x86_64.tar.gz`.
- Candidate: branch `v4.26-infrastructure`, implementation commits `f95cba0e`, `5250a872`, `a3ec1787`, `5e410afc` (website docs sync is a separate uncommitted working-tree change in `nift-dev.github.io`; no release/tag/publication performed).
- Environment: shared Linux x86_64 development host, 20 hardware threads; not dedicated Linode hardware. This limits statistical precision for sub-25 ms website invocations; see Performance gate status.
- Raw evidence: `website_modes_correctness.json`, `website_regression_200.json`, `website_regression_1000.json`, `task_runner_v425_baseline_compare.json`.

## Architectural isolation

Ordinary `nift build` / `nift build --all` / targeted builds do not call workspace expansion, toolchain probes, remote cache clients, resource scheduling, profiling or task cache initialisation. Task-related config sections are parsed purely (no filesystem discovery or network). A website configured with tasks, a workspace adapter, an unreachable strict remote cache URL and an invalid task command builds successfully and creates no `.nift/task-cache` or `.nift/tasks` directories (`tests/v426_task_runner.py::test_website_isolation`, 4 checks). `nift cache status --json` works without contacting the remote.

The `nift-dev.github.io` source site built successfully with the candidate binary (`131 files built successfully`, 0.085 s) with generated task documentation pages.

## Correctness and output equivalence

Tested on a 200-page site in `modified`, `hash` and `hybrid` modes:

- Candidate full build, settled no-change build, single-content-edit incremental build and timestamp-only build all return 0.
- Settled no-change and timestamp-only builds remain zero-rebuild (`up to date`).
- Candidate and v4.25 produce byte-identical public trees for full builds and identical edited trees (SHA-256 equality) in all three modes.
- v4.25 website state is reused by v4.26 (`up to date`) and v4.26 state is reused by v4.25 (`up to date`), demonstrating state compatibility without destructive migration.

Competitor/website modes raw report: `website_modes_correctness.json`.

Extreme-scale targeted builds were not re-run on million-page fixtures in this session. The website build code paths were not modified; candidate targeted single-page timing on the 1,000-page fixture was statistically indistinguishable from v4.25 (candidate 16.759 ms vs baseline 16.796 ms, ratio 0.9978, 95% CI ±0.80%).

## Performance and resource results (shared host, paired ABBA)

1,000-page fixture (`website_regression_1000.json`):

| Scenario | Candidate / baseline mean | 95% CI half-width | Result |
|---|---:|---:|---|
| Targeted single page | 0.9978 | 0.80% | PASS / precise |
| Settled no-change | 1.0445 | 16.2% | Unresolved within-host noise; no confirmed regression |
| Single-edit incremental | 1.0629 | 13.7% | Unresolved within-host noise; no confirmed regression |
| Full build | 1.1784 | 20.4% | Unresolved within-host noise; no confirmed regression |
| Full build peak RSS | 9,864 KiB vs 9,992 KiB | — | PASS (improved) |
| Output tree equality | byte-identical | — | PASS |

Additional diagnostics: syscall counts for settled builds were identical (2,321 vs 2,323 total traced syscalls; same filesystem operations), `/usr/bin/time` CPU user+sys was ~0.01 s for both, and repeated median no-op/startup ratios were ~1.026–1.03. The paired wall-clock confidence intervals on the shared host did not meet the 3% precision target for 14–50 ms workloads, so no claim of <3% equivalence is made for no-op/incremental/full-build wall time. A dedicated Linode paired run remains a release gate before publication.

## Runtime 2.0 and existing website guards

The candidate did not modify template/runtime/website build sources. Existing task/cross-platform guard suites passed (`718` v4.25 POSIX checks, `95` portable cross-platform checks, `356` v4.26 checks), along with `commands_smoke.sh`, `config_validation.sh` and version consistency. Full hosted Runtime 2.0 certification matrices were not re-run in this session.

## Gate summary

| Area | Status |
|---|---|
| Website build isolation from task/workspace/remote initialisation | PASS |
| Website output correctness / byte equivalence | PASS |
| modified/hash/hybrid incremental behaviour and state compatibility | PASS |
| Targeted single-page performance (<3%) | PASS (0.80% CI) |
| Settled no-change / single-edit / full-build performance (<3% precision) | UNRESOLVED — shared-host noise; requires dedicated Linode run |
| Peak RSS (<=5%) | PASS |
| Runtime 2.0 full certification suite | NOT RE-RUN (no shared-code changes; local guards pass) |
| Multi-million-page targeted/hosted corpus certification | NOT RUN in this session |
| Windows/macOS/FreeBSD packaging and website certification | NOT RUN in this session |
| Two independent website reviews | NOT PERFORMED |

No v4.26 release candidate should be published until the unresolved hosted performance precision, cross-platform certification and independent reviews are completed.
