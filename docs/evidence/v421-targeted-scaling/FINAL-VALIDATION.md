# v4.21 final validation campaign (2026-12-24)

Branch `v4.21-campaign`, final candidate commit `075ac7d9` (plus evidence
commit). Baseline v4.20.0 source `5e64ee87` and preserved v4.20 binary.

## Independent review

Two independent review passes were performed; reports are in
`INDEPENDENT-REVIEW.md` and `INDEPENDENT-REVIEW-ADDENDUM.md`.

Fixes applied after review:

- Index block checksums now cover both hash and index-entry arrays; hits and
  misses validate the covering block, preventing corrupted `index_indices` from
  resolving an existing target as missing.
- Delta append validates the full committed prefix before appending, heals
  corrupt prefixes from the last valid record, preserves the prior prefix on
  normal append failure, marks read failures unclean, and bounds growth at 1 MiB.
- Tracked-cache format bumped to v4 (old v3 caches are cleanly rejected and
  regenerated from source; v2 caches upgrade on first full open).
- Targeted loader accepts content-only entries with empty/omitted templates.
- Targeted source validation includes a source digest (full hash for <=16 MiB;
  8x8 KiB sample windows for larger tracked.json) and rejects zero-digest or
  coarse zero-nanosecond caches, with full-loader fallback on mismatch.
- Lazy materialization uses an atomic partial flag and recursive mutex; lazy
  lookup cache clears on reopen; invalid names no longer trigger full loading.
- Cache/delta temp files use PID+counter `.nift-tmp-*` names and atomic replace.
- Windows test scripts skip the POSIX-only fast-path artifact assertions;
  `test-v421-targeted-metadata` is included in release_certify.py.

Remaining documented minor risks: base page-cache payload hash is not rehashed
on targeted open (full open detects corruption; append only targets the named
page and full build repairs); partial/dependency prerequisite reasons are not
reachable under current cacheability rules; sampled source digest is not a full
hash for >16 MiB tracked.json.

## Final NHM agent migration (Linode, monolithic, final candidate binary)

- Raw archive SHA-256 verified: `d48dee82...e40db`.
- Prepare: 10m12s, 1.06 GiB RSS.
- Baseline v4.20 full build `build --all`: 35m56s, 4.68 GiB RSS.
- Candidate conversion (v2 -> v4 cache): 14.06 s.

| Workload | v4.20.0 | Final candidate |
|---|---:|---:|
| Status | 93.14 s / 2.43 GiB | 71.17 s / 2.43 GiB |
| Global no-op build | 72.92 s / 2.00 GiB | 52.08 s / 2.00 GiB |
| Target single unchanged | 28.77 s / 1.94 GiB | 0.024 s / 9.07 MiB |
| Target 10 unchanged | 13.96 s / 1.94 GiB | 0.020 s / 9.38 MiB |
| Target 100 unchanged | 15.56 s / 1.94 GiB | 0.130 s / 9.38 MiB |
| Target 1,000 unchanged | 15.72 s / 1.94 GiB | 0.939 s / 14.5 MiB |
| Homepage (`index`) | 11.50 s / 1.94 GiB | 0.016 s / 9.01 MiB |
| Random 1,000 targets | 14.87 s / 1.94 GiB | 1.251 s / 193.5 MiB |
| Genuine edit 1 / revert | 14.93 / 16.07 s | 0.014 / 0.014 s, marker+hash OK |
| Genuine edit 10 / revert | 14.87 / 14.16 s | 0.022 / 0.021 s, 10/10 markers+hashes OK |
| Genuine edit 100 / revert | not paired | 0.080 / 0.079 s, 100/100 OK |
| Genuine edit 1,000 / revert | not paired | 0.653 / 0.654 s, 1,000/1,000 OK |
| Mixed existing + missing | not paired | 0.020 s / 9.9 MiB (correct rc=1) |
| Global single-record edit | not paired | 40.35 s, marker OK |
| Global revert | not paired | 35.94 s, hash restored |
| Shared template status | not paired | 19.65 s, 7,204,791 stale detected |
| Shared template targeted 1 / revert | not paired | 0.016 / 0.010 s, marker+hash OK |

All 1,000 sampled page hashes and homepage matched after edits/reverts.

Metadata: tracked.json 547,821,326 B; page-cache 1,104,566,949 B; tracked cache
v2 209,195,616 B -> v4 383,011,668 B (+173,816,052 B = 24.1 B/page; +165.8 MiB).

## Ten-million-page synthetic project (Linode)

Simple optional-content project: 10,000,000 tracked pages, 10,000,000 generated
outputs, tracked.json 777,777,795 B, page-cache 809,103,857 B; hardware 6 vCPU /
16 GiB / 320 GiB instance, filesystem inode limit 20,775,168; build threads 4.

- Generator: 38.9 s, 12.4 MiB RSS.
- Baseline full build (`build --all`): 900.7 s (15m01s), 4.39 GiB RSS.
- Candidate conversion (v2 -> v4 cache): 15.8 s.
- Sizes: v2 cache 287,777,871 B -> v4 529,027,952 B; delta ~240 KiB.

| Workload | v4.20.0 | Candidate |
|---|---:|---:|
| Single targeted page | 19.08 s / 2.10 GiB | **0.0156 s / 8.0 MiB** |
| 10 targeted pages | 15.21 s / 2.10 GiB | **0.0097 s / 7.7 MiB** |
| 100 targeted pages | 14.59 s / 2.10 GiB | **0.0253 s / 7.9 MiB** |
| 1,000 targeted pages | 16.20 s / 2.10 GiB | **0.224 s / 12.4 MiB** |
| Random 1,000 targeted pages | 17.26 s / 2.10 GiB | 0.241 s / 257 MiB |
| Global status | not measured | 7.92 s / 2.28 GiB |
| Global no-op build | not measured | 8.01 s / 1.91 GiB |

Random-target RSS is higher because 1,000 independent binary searches fault many
index pages; single/contiguous-target RSS remains <15 MiB.

## Infrastructure

- Second Linode `114672174` (`nift-v421-cert`), `g6-standard-6`, Sydney,
  Ubuntu 24.04, created 2026-12-24T10:52:13Z and deleted ~13:38Z (~2.77 h,
  ~US$0.37). DELETE returned 200; GET confirmed 404. Other campaign instances
  were untouched.
- Combined two-instance campaign infrastructure spend ~US$0.63.

## Certification and release status

Completed: final NHM agent targeted/genuine-edit/global benchmarks, 10M
feasibility run, two independent review passes with fixes, local correctness
suites, ASan/UBSan targeted suites, test integrity audit.

Not completed (release blockers): full local `make test` / runtime2 / packaging
matrix on the final commit, required cross-platform GitHub Actions (Linux,
macOS, Windows, FreeBSD), NHM faithful rerun, other real migration reruns,
separate-machine portability run, release notes/version bump, publication,
Chocolatey/Homebrew/Snap updates, Nift Labs/nift.dev updates.

**v4.21.0 is not released. v4.20.0 remains the released version.**

## Final full-digest performance validation (Linode, 2026-12-24T15:52Z)

Instance `114691884` (`nift-v421-finalperf`), `g6-standard-6`, Sydney; deleted
after measurement (DELETE 200, GET 404). Cost ~US$0.02; campaign total ~US$0.65.

Fixture: synthetic 1,000,000-page optional-content project with `tracked.json`
padded with valid JSON whitespace to the Natural History Museum agent size
`547,821,326` bytes, forcing the final full-source digest over NHM-scale
tracking input while keeping output scale at 1M. Three binaries compared on the
same project: v4.20.0, previous high-performance candidate `075ac7d9` (V4
sampled source validation), final candidate `36613284`/`4e945fa9` (V5 full
source digest).

| Workload | v4.20.0 | Previous 075ac7d9 | Final 36613284 |
|---|---:|---:|---:|
| Baseline full build | 54.74 s / 703.5 MiB | — | — |
| Convert metadata | — | 2.03 s | 4.86 s |
| Target 1 (warm) | 2.107 s / 264.6 MiB | **8.6 ms / 8.1 MiB** | **39.6 ms / 11.5 MiB** |
| Target 10 | not measured | 8.7 ms / 7.9 MiB | 41.6 ms / 11.4 MiB |
| Target 100 | not measured | 22.7 ms / 8.1 MiB | 56.5 ms / 11.4 MiB |
| Target 1000 | not measured | 185.7 ms / 9.5 MiB | 214.4 ms / 11.8 MiB |
| Target 1 after drop-caches | — | — | 230.4 ms / 11.4 MiB |

The full source digest adds ~31 ms warm on a 548 MB tracking document (and is
amortised across batch targets: +29 ms at 1,000 targets), while peak RSS rises
only to ~11.5 MiB. Single-target latency remains ~53x faster than v4.20 warm and
~9x faster cold even with correctness-complete source validation.

Metadata sizes for this fixture: v2 cache 26,777,871 B -> v5 cache 50,902,952 B.

## Final candidate on complete 10,000,000-page synthetic project (Linode)

Instance `114693812` (`nift-v421-10m-final`), `g6-standard-6`, Sydney,
created 16:22:32Z and deleted 16:37Z; cost ~US$0.03; cumulative campaign
spend ~US$0.68. All campaign instances are deleted (GET confirmed HTTP 404).

Project: 10,000,000 tracked pages and 10,000,000 generated outputs;
`tracked.json` 777,777,795 B; page-cache 809,103,857 B; v2 cache 287,777,871 B
→ v5 cache 529,027,952 B; delta 240,101 B.

| Workload | v4.20.0 | Final v4.21 candidate |
|---|---:|---:|
| Generate project | — | 38.4 s |
| Full baseline build | 624.8 s / 4.39 GiB | not measured |
| Conversion probe (missing target) | — | 12.55 s |
| Global status | not measured | 7.20 s / 2.28 GiB |
| Global no-op build | not measured | 5.84 s / 1.91 GiB |
| Single targeted page | 14.34 s / 2.10 GiB | **0.065 s / 11.4 MiB** |
| 10 targeted pages | 13.05 s / 2.10 GiB | **0.064 s / 11.4 MiB** |
| 100 targeted pages | 13.38 s / 2.10 GiB | **0.083 s / 11.5 MiB** |
| 1,000 targeted pages | 12.99 s / 2.10 GiB | **0.242 s / 12.7 MiB** |
| 1,000 random targets | 13.93 s / 2.10 GiB | **0.278 s / 257.9 MiB** |

The final complete-digest candidate remains ~220x faster for a single target on
a 10M-page project and uses ~99.5% less peak RSS; the full digest over the
778 MB tracking document accounts for the increase from the earlier ~16 ms
(non-final) result to ~65 ms.

## Final persistent full-suite attempt

A persistent `systemd --user` background `make -j20 NIFT_DEFER_LOAD_SENSITIVE=1 test`
was run with logs/status preserved. It exposed and fixed one real inventory
failure: the four v421 Windows platform skip phrases are now registered in
`tests/runtime2/skip_phrases.tsv` (`193bf60f`).

The full `-j20` run still reported two load/concurrency-sensitive failures in
unrelated suites during heavy parallel execution: `test-large-site-performance`
(content read failures under concurrent load) and `test-rt-host` (host process
unit). Both pass when run standalone:
- `python3 tests/large_site_scaling_gate.py --nift ./nift --small 2000 --large 8000` -> PASS
- `make test-rt-host` -> PASS (1469 + 10002 checks, 0 failures)

A clean serial/high-concurrency-independent full `make test` exit-0 run was not
completed within this session and remains an explicit certification blocker.

## Investigation of full-suite failures (persistent test arrangement)

Root cause of the `test-large-site-performance` failure during the `-j20`
full-suite run was **/tmp tmpfs inode exhaustion**, not a v4.21 regression:
`/tmp` is a 31 GiB tmpfs with a 1,048,576-inode limit and had ~0.9M inodes
used by unrelated/leftover files. The gate creates ~35k files per fixture
instance. Under disk-backed `TMPDIR` (`v421-work/tmp`, ext4), four concurrent
runs of `tests/large_site_scaling_gate.py` passed for **both v4.20.0 and the
v4.21 candidate** (4/4 each). The v4.21 run also passes standalone.

`test-rt-host` failed in the second `-j20` run because a concurrent standalone
`make test-rt-host` invocation's `run_contained.sh` cleanup kills every process
tagged `NIFT_TEST_PROC_TAG=cp16-*`; it was experiment interference, not a
regression. Standalone `make test-rt-host` passes (1,469 + 10,002 checks).
The definitive full-suite run uses disk-backed `TMPDIR` and conservative
concurrency with no concurrent test invocations.

### Definitive persistent run (in progress at handover)

A disk-backed `TMPDIR` persistent `make -j8 NIFT_DEFER_LOAD_SENSITIVE=1 test`
run was started under `systemd --user` unit `nift-v421-test3`
(log `/tmp/v421-maketest3.log`, exit status `/tmp/v421-maketest3.rc`). At
handover it had passed all completed suites including the full
`test-rt-value` (~22 minutes), `test-large-site-performance` was deferred per
the CI procedure and passes standalone, and the Runtime 2.0 VM `async-memory`
mutant suite was still running. The full exit-0 result is therefore still
pending; no failing test had been reported in this run.
