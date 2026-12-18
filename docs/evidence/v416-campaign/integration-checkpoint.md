# v4.16.0 integration and final certification checkpoint

Status: in progress. No release, tag or publication has been performed.

## Integrated source

- Canonical repository: `/home/nick/Repositories/nift/nift`
- Integration worktree: `/home/nick/Repositories/nift/nift-v416-integrated`
- Base: `origin/main` `4464867a` (post-v4.15.0 publication record)
- Integrated merge: `e6c314f1` (`v4.16.0-dev` `d090a80b` merged; reviewed code `2972c4db`)
- Source equivalence: `git diff 2972c4db e6c314f1 -- src tests benchmarks .github Makefile` is empty.
- Candidate source HEAD: `caf440c1` (tree `1361b6c6100da4406bba9577377fcd05b9439e33`).
- Candidate binary: `nift` SHA-256 `0262bae6a7eff3ed95fdf22341ec4cfb204e94cd585efbbb78d8ede68eb41dbc`
  (Linux x86_64, Ubuntu 26.04 g++ 15.2.0, `-O2`).
- Integration-only changes after `2972c4db`: routine large-site gate wiring, N2 temp-root
  isolation, CP01 file-count update for sidecar cache, CP03 small-project no-cache
  threshold, generated legacy-name table refresh, load-sensitive CI deferral, and
  Windows-safe sidecar cache contract.

## Completed

- Fetched canonical `origin/main` and confirmed v4.15.0 ancestry.
- Created integration worktree from `origin/main` and merged `v4.16.0-dev` preserving campaign commits.
- Verified integrated source matches reviewed `2972c4db` implementation.
- Local `make -j20 test`: 51/51 Runtime VM suites and full ordinary regression surface passed on `f038dec2`
  (after fixing N2 parallel temp-root race, CP01 derived-file count, CP03 small-project syscall budget,
  rt-diff derived cache diff, and legacy-name table).
- Local `make test-release-cert`: 27/27 passed on `caf440c1` (includes fast large-site gate).
- Local `test-sidecar-cache`, `test-large-site-performance`, `test-load-sensitive`, randomized incremental
  differential, hierarchy suites, modified-race, and sanitizer/deep/lifetime/TSan cohorts passed
  (lifetime shallow corpus with `NIFT_VM=0`; its legacy import test is not VM-default compatible).
- Independent integrated review of `caf440c1`: READY (no blockers/majors).

## Final Linode certification (in progress)

- `perf416a` (ID 114032111, 45.79.131.43): predecessor binary 736205 exploratory compute run completed
  through 500k + worker scaling; retained for 500k scaling investigation.
- `perf416b` (ID 114032112, 104.237.148.62): final binary 0262 migration certification (artic and
  artic-agent) completed; follow-up clean-state full-build equivalence running.
- `perf416c` (ID 114040586, 69.164.211.22): final binary 0262 compute certification (historical,
  broad 8-category, dirty gate, large scaling) in progress.
- All hosts: Linode g6-standard-4, 4 vCPU AMD EPYC 7713, 8 GiB RAM, Ubuntu 26.04.1, us-east.
- All temporary instances still running at this checkpoint; teardown and cost accounting pending.

## Key findings so far

- 500k steady-state warm no-op is ~6.35 s; cold-cache no-op ~37.6 s and immediate post-full no-op ~20.8 s.
  Full 500k build user/system time shows system time growing ~11x from 100k to 500k, indicating
  filesystem/page-cache/writeback pressure rather than hierarchy/algorithmic complexity.
- Final migration run: artic warm no-op ~3.03 s, status ~3.03 s, single update ~3.13 s,
  full build ~83.5 s vs v4.15 ~93.5 s; artic-agent warm no-op ~2.93 s, single update ~2.98 s,
  full build ~81.2 s vs v4.15 ~66.5 s (clean-state controlled comparison pending).
- Migration preparation is Python dataset processing (~130 s); search index ~4-5 s; complete pipeline
  ~338-347 s.

## Next

- Finish `perf416c` final compute certification; finish clean migration full comparison.
- Fetch all evidence, update report/release notes/Labs drafts, run final independent evidence review.
- Push certified main to `nift-dev/nift`, monitor all GitHub Actions and manual workflows.
- Teardown all Linode instances, verify empty list/404, final report.
