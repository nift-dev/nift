# Nift v4.18.0 — Art Institute of Chicago incremental benchmark reconciliation

Official release: tag `v4.18.0`; release commit `e4c5dcf4` on `main`; Linux
binary SHA-256 `6e4b9421eda337f204544ba4cea11d361a80fed7645b82f4543cd6141855b9af`
(archive `31be19c7abc02c75f756405999b91a3b93e3df85fac0832fe08d779f91e860ad`).
Linux release certification passed 27/27; cross-platform release rehearsal
and tag workflow passed; raw evidence retained on the migration repositories
and in Nift campaign logs.

## 1. Root cause

The historical v4.16.0 Artic results (**4.1 s / 3.5 s** warm no-op) and the
v4.17.0 campaign's **54.6 s / 51.0 s** remeasurement are not a Nift regression
and are not explained by the Linode plan or Ubuntu version alone. Controlled
experiments identify three separate factors:

1. **Host metadata latency / writeback and I/O pressure.** Artic has ~166k
   distinct content, output and metadata directories. Its warm no-op performs
   roughly 1M metadata lookups. On healthy hosts these run at warm-cache
   sub-microsecond rates and complete in ~1–4 s. On a degraded or
   write-pressured instance the same syscalls take tens of microseconds and the
   same unchanged work takes 25–55 s.
   - Fresh g6-standard-4 Ubuntu 26.04: official v4.16.0 warm no-op **~2.0 s**
     faithful / **~2.9–4.8 s** agent; official v4.17.0 **~1.41 / 1.45 s**.
     The historical 3.5–4.1 s observations, including their spread (3.7, 6.0,
     4.1 s), are reproduced in this cohort; they were not a 10× gap.
   - Fresh g6-standard-4 Ubuntu 24.04: official v4.17.0 **~2.59–2.82 s**.
   - Fresh g6-dedicated-4 Ubuntu 24.04: official v4.17.0 **~2.16–2.22 s**.
     Thus the previous campaign's 27–28 s result is not a plan or OS
     characteristic.
   - On a working host, a read-only `stat` microbenchmark of 166,512 Artic
     metadata paths took **0.087 s** (4 threads); during write/IO contention the
     same paths took **5–10 s**, with `/proc/pressure/io` `some avg10` ~70% and
     kernel writeback workers active. After the uninstrumented host became idle
     and writeback drained, the same measurement returned to 0.089 s.
   - The previous v4.17 campaign host had already executed multiple 684k-page
     Fitzwilliam full builds (multi-GB writes/millions of files) before the
     Artic measurements and did not record or control writeback pressure,
     `/proc/pressure/io`, or cache residency. Its 27–28 s Artic result is
     therefore consistent with an I/O/metadata-degraded instance, not Nift.
2. **Warm-cache / writeback state and measurement order.** The first no-op
   after a full build is consistently slower (examples: 25.7 s v4.16 and
   6.6–9.0 s v4.17/v4.18 on a fresh standard host; 10–16 s on Ubuntu 24.04)
   before reaching steady state. Historical single observations and the
   previous campaign mixed post-full and steady-state samples.
3. **Benchmark edit methodology and hardlinked placeholders.** Artic's prepared
   empty content placeholders share inodes (observed link count 64,999).
   In-place edits modify the shared inode mtime and correctly invalidate every
   linked page (our initial in-place ten-edit probe rebuilt 64,999 pages).
   Atomic replacement is required to model one or ten distinct page edits.

The Nift full-build comparison also showed no regression: ABBA ordered full
builds on the fresh Ubuntu 26.04 host were v4.16.0 109.8 / 90.8 s, v4.17.0
95.5 / 84.2 s and v4.18.0 87.7 / 87.0 s (faithful/agent). Full-build wall time
varies with dirty-page writeback state on all hosts even though user/system CPU
is stable; later write-heavy states on the same host produced 124–170 s runs.

## 2. Profile: Artic versus Fitzwilliam

| Metric | Artic | Fitzwilliam |
| --- | ---: | ---: |
| Tracked pages | 166,512 | 684,443 |
| Content parent directories | 166,313 | ~12 |
| Output parent directories | 166,313 | ~12 |
| Metadata parent directories | 166,312 | ~12 |
| Warm no-op (fresh host, v4.17) | 1.41 / 1.45 s | ~3.0 s |
| Warm no-op RSS | ~149 MiB | ~272 MiB |
| Prior-campaign anomalous no-op | 27.95 / 27.07 s | 3.0–3.3 s |

Artic's compact page cache is valid for all 166,512 records (all flags 0;
zero per-page `.info.json` fallback reads in a warm run). Its open/check path
was dominated by serial `sidecar_cache_all_empty_unchanged` validation over
166k unique content parent directories (564 ms of a 754 ms open), followed by
~0.61 s of parallel dependency/output checks in the jobs loop. Fitzwilliam
uses shared parent directories and the same cache path completes ~3 s for
4.1× more pages. Shared template/requirement/absent dependencies are already
deduplicated per worker; optional-content is not used by Artic; compact cache
records are 100% used, and directory snapshots/sidecar checks are effective but
sensitive to metadata latency. An ancestor-prefix directory-fd cache experiment
was measured and gave no benefit on Artic (1.38 vs 1.41 s) and was reverted.

## 3. Nift v4.18.0 changes

1. **Parallel, allocation-light sidecar-cache validation.** Large projects
   validate unique content-parent mtimes across up to 4 hardware workers,
   interpret `string_view` keys directly into the loaded cache bytes, avoid
   per-page key allocations and eliminate redundant checked sets. Artic
   sidecar validation fell from ~564 ms to ~176 ms; open tracking 628→236 ms;
   warm no-op 1.41→0.94 s on Ubuntu 26.04, 2.6–2.8→1.7–2.0 s on Ubuntu 24.04
   standard and 2.2→1.6 s on Ubuntu 24.04 dedicated. No-op peak RSS remained
   ≤150 MiB (~149.3 MiB faithful / ~147.5 MiB agent).
2. **Compact cache checksum v2 and backward-compatible loading.** Payload
   checksums use a streaming 64-bit word hash (version 2); the loader accepts
   existing v4.17 version-1 caches using the original payload hash and append
   updates validate the old payload before extending it.
3. **Incremental directory-snapshot refresh.** A directory mtime mismatch now
   records only affected parent directories instead of rescanning all tracked
   parents. Atomic-replace single/ten-page Artic edits dropped to **~1.89 s /
   ~1.94 s** (from ~4.9–6.4 s / ~2.8–4.0 s before the fix; target <3 s met,
   <1.5 s stretch not met). Edit peak RSS was ~225 MiB, above the 150 MiB
   incremental target; reported as an open gap.
4. **Permanent directory-topology benchmark.** `benchmarks/directory_topology_benchmark.py`
   covers flat, shallow, sharded, deep, directory-heavy, Artic-like and
   Fitzwilliam-like layouts at equivalent content/template complexity, records
   full/immediate-post-full/warm no-op/status/single-edit/RSS/directory counts,
   and is wired into `test-directory-topology-smoke` and
   `test-large-site-performance`.

## 4. Directory-topology results (fresh Ubuntu 26.04 host)

Equivalent pages, tiny template/content, `NIFT_INFO_PACK_THRESHOLD=10`;
warm no-op median seconds (peak RSS MiB) [1k / 10k / 100k / 166,512 pages]:

| Topology | Content dirs at 166k | 1,000 | 10,000 | 100,000 | 166,512 |
| --- | ---: | ---: | ---: | ---: | ---: |
| flat | 1 | 0.006 (8.7) | 0.026 (11.1) | 0.203 (35.2) | 0.337 (53.1) |
| shallow | 16 | 0.019 (8.6) | 0.046 (11.3) | 0.239 (35.8) | 0.361 (54.0) |
| sharded | 1,000 | 0.007 (8.6) | 0.064 (13.6) | 0.455 (39.0) | 0.858 (57.5) |
| deep | 64 | 0.040 (8.6) | 0.055 (11.7) | 0.389 (41.3) | 0.664 (63.4) |
| directory-heavy | 166,512 | 0.007 (8.7) | 0.058 (13.3) | 0.398 (57.1) | 0.636 (90.2) |
| artic-like | 166,512 | 0.009 (8.5) | 0.068 (14.3) | 0.489 (71.5) | 0.751 (114.2) |
| fitzwilliam-like | 8 | 0.013 (8.2) | 0.031 (11.1) | 0.227 (37.9) | 0.376 (58.4) |

Directory count is the independent topology variable: at 166k pages the
one-directory-per-page Artic-like layout is ~2× slower and ~2× heavier in RSS
than the flat/Fitzwilliam-like layouts with equivalent page/template/content
work. All layouts remain sub-second under normal host metadata latency.

Exploratory 500k/1M runs on a dedicated host (g6-dedicated-4 Ubuntu 24.04,
New v4.18 candidate) produced:

| Topology | Pages | Dirs | Full build | Warm no-op | Peak RSS | Status | Single edit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| flat | 500,000 | 1 | 101.6 s | 1.83 s | 142.6 MiB | 1.75 s | 2.34 s |
| flat | 1,000,000 | 1 | 202.6 s | 3.61 s | 277.6 MiB | 3.63 s | 5.40 s |
| fitzwilliam-like | 500,000 | 8 | 73.9 s | 2.07 s | 161.2 MiB | 1.94 s | 2.17 s |
| fitzwilliam-like | 1,000,000 | 8 | 183.9 s | 3.90 s | 315.3 MiB | 3.95 s | 4.69 s |
| artic-like | 500,000 | 500,000 | 174.7 s | 51.8 s* | 325.3 MiB | 45.6 s* | 52.7 s* |
| artic-like | 1,000,000 | 1,000,000 | 403.5 s | 106.4 s* | 646.5 MiB | 105.6 s* | 103.2 s* |

*The artic-like 500k/1M cell ran after many millions of synthetic file writes
on the same host with active writeback/IO pressure; its no-op/edit times are
dominated by degraded metadata read latency (status and no-op both tens of
seconds), not normal warm-cache behavior. Flat/Fitzwilliam-like cells show
near-linear page scaling and ~2× capacity in RSS. 2M and 6.3M full builds were
not completed within the practical disk/time budget and are not reported as
measured results; do not extrapolate them as measurements.

## 5. Correctness and certification

- Linux release-certification aggregate 27/27; GCC/Clang warning walls; ASan/UBSan
  cache/tracked-cache/sidecar contracts and randomized incremental differential
  (9 seeds, 288 operations, 627 builds) passed.
- Added tests: parallel sidecar validation add/change/remove, sequential
  non-aligned append updates, v1/v2 cache validation and corruption/truncation.
- Cross-platform release rehearsal and tag release workflows cover Linux,
  macOS and Windows; details recorded in the Nift release evidence.

## 6. Natural History Museum readiness

Current measurements support a 1M-page single-host build with disciplined
cache/writeback control. The synthetic fixtures show incremental time and RSS
scale primarily with pages and distinct directories; for a rare-object museum
catalogue like NHM, minimizing unique content/output directories (sharded or
family directories) and budgeting ~3× the Artic metadata footprint per 1M
pages is advisable. 2M/6.3M full builds were not run; they require a larger
disk/inode budget and should be staged on a fresh host with `/proc/pressure/io`
and writeback monitoring, followed by warm-cache priming before any no-op
comparison. Do not treat extrapolated numbers as measured results.

## 7. Infrastructure and teardown

All three campaign hosts were deleted after evidence collection; the Linode API
returned HTTP 404 per instance and an empty instance list. Actual spend:
g6-standard-4 Ubuntu 26.04 (114282767) 4.68 h × $0.072/h = **$0.34**;
g6-standard-4 Ubuntu 24.04 (114285710) 3.97 h × $0.072/h = **$0.29**;
g6-dedicated-4 Ubuntu 24.04 (114292117) 2.55 h × $0.108/h = **$0.28**;
campaign total **$0.90**. No host remains active.

## 8. Publication status

- Nift v4.18.0 published and verified; official Linux binary SHA-256
  `6e4b9421eda337f204544ba4cea11d361a80fed7645b82f4543cd6141855b9af`.
- Updated `nift-experiments/artic`, `artic-agent`, `fitzwilliam`,
  `fitzwilliam-agent` with v4.18.0 requirements, controlled reconciliation,
  topology evidence and raw logs.
- Updated `lab.nift.dev/sites/artic/` (historical cohorts and reconciliation
  section), `lab.nift.dev/sites/fitzwilliam/` (v4.18 follow-up) and `nift.dev/`
  release/install text.
- Full competitive eight-category benchmark refresh remains outstanding and is
  not represented as complete by this campaign.
