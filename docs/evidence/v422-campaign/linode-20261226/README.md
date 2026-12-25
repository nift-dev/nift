# v4.22 Linode benchmark and teardown evidence (2026-12-26)

Infrastructure: Linode instance `114792587` (`nift-v422-campaign-12251556`),
`g6-standard-6` (6 vCPU / 16 GiB), Sydney `ap-southeast`, Ubuntu 24.04,
315 GiB disk / 20,775,168 inodes. Created 2026-12-26, deleted after evidence
extraction; DELETE confirmed by HTTP 404. Duration 0.62 h (~US$0.09). Other
campaign instances (`114772796`, `114776590`, `114776650`, `114780115`)
were not touched. See `infrastructure.json`.

Harness: `bench_remote.py` (synthetic optional-content projects, template
workloads, hybrid-exp matrix), `nhm_remote.py` + `gen_nhm.py` (NHM-shaped
agent templates with per-page JSON context dependencies), and `driver.py`
(provisioning/transport/teardown; token read from the local environment and
never stored in evidence). External wall time is `time.perf_counter` around
the complete child process; peak RSS is `/usr/bin/time -f %M`. Pairs use
interleaved ABBA/paired orders where repeated; single-process workloads
(full builds, 1,000 random targets) are reported with raw observations.

## Synthetic optional-content project, 1,000,000 pages

`results-syn2.json`: tracked.json 74,777,794 B, tracked-cache 50,902,952 B,
page-cache 79,889,144 B. Build threads 4. Baseline is the released v4.21.0
binary; candidate is branch `v4.22-campaign`.

| Workload | v4.21.0 | v4.22 candidate |
|---|---:|---:|
| Full build (`--all`) | 61,304 ms / 471 MiB | 62,915 ms / 471 MiB |
| Targeted single (median of 7) | 19.08 ms / 11.5 MiB | **8.95 ms / 8.1 MiB** |
| Targeted 10 (median of 5) | 23.09 ms / 11.6 MiB | **11.57 ms / 8.1 MiB** |
| Targeted 100 (median of 3) | 47.71 ms / 11.5 MiB | **37.31 ms / 8.3 MiB** |
| Targeted 1,000 random (cold run) | 287.5 ms / 52.9 MiB | 291.7 ms / 8.75 MiB |
| Status | 911.6 ms / 241.5 MiB | **811.4 ms / 242.1 MiB** |
| Global no-op build | 768.6 ms / 199.0 MiB | **645.0 ms / 199.3 MiB** |
| Genuine tracked.json edit + target (5 edits/reverts) | 5,448.7 ms median | 5,533.9 ms median |

Full build is neutral within variance (observed in both directions across
repeated runs). Status/no-op improve 11-16%. The genuine tracked edit path
invalidates the whole tracking source and remains a slow reconciliation
path (~100x a warm targeted build); it is reported separately, not as a
targeted latency.

## Synthetic optional-content project, 3,000,000 pages

`results_3m.json`: tracked.json 228,777,794 B, tracked-cache 157,152,952 B,
page-cache 241,889,144 B.

| Workload | v4.21.0 | v4.22 candidate |
|---|---:|---:|
| Full build (`--all`) | 209,086 ms / 1,262 MiB | 205,004 ms / 1,262 MiB |
| Targeted single (median of 7) | 36.95 ms / 11.4 MiB | **8.88 ms / 8.0 MiB** |
| Targeted 10 (median of 5) | 38.56 ms / 11.4 MiB | **11.95 ms / 8.0 MiB** |
| Targeted 100 (median of 3) | 58.33 ms / 11.3 MiB | **43.67 ms / 8.0 MiB** |
| Targeted 1,000 random (first cold run) | 914.8 ms / 111.3 MiB | 1,437.7 ms / 8.75 MiB |
| Targeted 1,000 random (warm ABBA rerun, 7 each) | 258.8, 251.4, 264.5, 258.8, 263.5, 271.6, 261.2 ms (median 261.2) | 265.2, 259.5, 259.3, 251.2, 290.1, 307.0, 262.4 ms (median 262.4) |
| Targeted 1,000 random (warm RSS check) | 310.9 ms / 120.5 MiB | **282.7 ms / 10.1 MiB** |
| Status | 2,700.8 ms / 707.0 MiB | **2,333.6 ms / 707.4 MiB** |
| Global no-op build | 2,291.2 ms / 590.1 MiB | **1,943.6 ms / 590.5 MiB** |

The initial cold random-target observation favoured baseline (read-ahead
warmed more adjacent pages); the interleaved warm rerun is parity. Bounded
`pread` lookup keeps random-target RSS ~12x lower (10 MiB vs 120 MiB) with
equivalent warm time. Single targeted latency is 8.88 ms and RSS 8 MiB at
3M pages.

## NHM-shaped agent migration, 50,000 pages

`nhm_results2.json`: NHM agent templates/partials with per-page injected JSON
context files (`generated/data/routes/.../record/<id>.json`) and optional
content. Full build: baseline 9,888 ms / 71.8 MiB; candidate 9,754 ms /
67.5 MiB (after caching rejected template plans; see rejected intermediates
below). Baseline status 143.1 ms, noop build 139.3 ms; candidate 137.2 ms
and 129.0 ms.

| Workload | v4.21.0 | v4.22 candidate |
|---|---:|---:|
| Targeted single (median 5) | 17.17 ms / 14.4 MiB | **9.62 ms / 8.4 MiB** |
| Targeted 10 (median 5) | 23.64 ms / 14.4 MiB | **17.25 ms / 8.5 MiB** |
| Targeted 100 (median 3) | 92.36 ms / 14.8 MiB | **84.71 ms / 8.75 MiB** |
| Targeted 200 random | 210.1 ms / 15.1 MiB | 218.2 ms / 9.0 MiB |
| Genuine per-page JSON context edit + targeted build | 17.28 ms median | **11.41 ms median** |
| Genuine JSON edit through global build (1 page rebuilt each) | 218.5 ms median | 279.8 ms median* |
| Shared partial touch (identical bytes) global build | 193.6 ms median | **131.3 ms median** |

*The global-edit candidate samples were 213.4/279.8/310.8 ms; every run
reported exactly `1 file rebuilt successfully`. The high variance is retained
as observed and needs a larger sample before claiming a change.

## Template plan comparison

`results_hbtpl.json` (1,500-page fresh full builds, 10 paired observations):

| Template | v4.21.0 median | v4.22 candidate median | Change |
|---|---:|---:|---:|
| Static + 40 `$[page.title]` blocks | 194.3 ms | 154.5 ms | **-20.5%** |
| 60 `$[title]|$[page.name]` paths | 223.6 ms | 194.0 ms | **-13.3%** |
| `@for` loop plan (12 elements) | 240.9 ms | 226.0 ms | **-6.2%** |

## Hybrid-exp experiment matrix (10,000 pages)

`results_hbtpl.json`. Metadata threshold disabled (20000) so per-page
`.info.json` remains authoritative for the comparison.

| Mode | Candidate info size | Touch identical template | Subsequent no-op |
|---|---:|---:|---:|
| hash | 722 B | 147.9 ms | 138.4 ms |
| hybrid (v4.21.0) | 722 B | 828.2 ms | 144.1 ms |
| hybrid-exp (candidate) | **761 B (+39 B/page, 1 shared dep)** | 1,177.3 ms (10,000 metadata refreshes, 7,605,560 B written) | **118.9 ms** |

The earlier decimal hybrid-exp metadata was +137 B/page with two deps; the
compact fingerprint form is +39 B for one dependency and +56 B for two deps.
Hybrid-exp still rewrites the complete page-info file for a metadata-only
refresh (7.6 MB for 10k pages); reducing that write amplification remains
open work.

## Rejected / superseded intermediate results

- `nhm_results.json` is the run before negative template-plan caching. Full
  build was 11,283 ms vs 10,424 ms baseline (+8.2%) because rejected templates
  were rescanned on every page. The cache now stores rejected decisions with a
  cheap key plus exact source comparison; `nhm_results2.json` is the accepted
  result.
- Mmap plus `MADV_RANDOM`/`MADV_DONTNEED` page release was measured locally
  and on Linode and reduced RSS, but regressed random-target wall time
  (1M: 335 ms vs 227 ms) for modest RSS savings. It was replaced by bounded
  `pread` lookup (`65f189c0`), which gives parity time and 92% lower RSS at
  3M pages.
- Metadata-fast-path validation was deliberately not applied to global/full
  cache loads; those retain full-content source digest validation.

## Scope notes

- All candidate runs used the same development host and Linux kernel; no
  cross-platform certification was completed in this campaign.
- Synthetic workloads use optional absent content and simple templates;
  the 50k NHM-shaped project adds real template complexity and per-page JSON
  dependencies but is not the 7.2M real Natural History Museum corpus.
- v4.22 has not been released or merged into main.
