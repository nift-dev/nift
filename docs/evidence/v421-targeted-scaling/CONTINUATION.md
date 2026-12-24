# v4.21 targeted-build campaign — continuation (2026-12-24)

Branch `v4.21-campaign`, based on released v4.20.0 source commit `5e64ee87`
(verified against the release summary).

## Changes since the initial candidate

- Targeted-build scaling investigation found two project-size-proportional costs:
  1. `remove_stale_temporaries()` enumerated the whole output parent directory
     on every targeted build (`getdents64` 978 calls at 1M flat outputs). Targeted
     writes now suppress that scan; full repair epochs still sweep stale temps.
  2. A `@path()` miss validated the complete tracked-cache index (86 MiB at 7.2M
     pages), faulting it into RSS. The v3 index now has per-64-entry block
     checksums; misses validate only probed blocks (~12 KiB), while hits still
     verify the resolved record name/checksum.
- Extended the lightweight path to `hash` and `hybrid` modes (and mode switches):
  explicit targeted builds load only requested tracking and write per-page
  `.info.json` metadata; `--strict`, watched directories, pagination/non-cacheable
  metadata and invalid/unsupported state fall back to the full loader.
- Page-cache delta v2: 56-byte header with base page-cache identity, committed
  valid size and entry count; O(1) append (existing delta is not re-read per
  build), torn-tail truncation, 1 MiB bounded compaction to the newest record per
  page, and base-identity invalidation on downgrade/rewrite.
- Hardened v3 tracked-cache arithmetic and bounds; large-file offset/length
  checks in both full and targeted loaders.
- Fixed shared absent-path caching in `observed_path_exists` (trailing-slash
  `content/` was bypassing the dependency status cache and issuing one stat per
  page). Also lazy normalised-root creation, empty failed/append-map fast checks.
- Added `tests/v421_targeted_modes.py`, `tests/v421_delta_stress.py`,
  `tests/v421_portability.py`, Makefile target `test-v421-targeted-metadata`.

## Linode infrastructure

- Instance `114656501`, label `nift-v421-bench`, `g6-standard-6` (6 vCPU,
  16 GiB RAM, 320 GiB disk, 20.7M inodes), Sydney `ap-southeast`, Ubuntu 24.04.
- Created 2026-12-24T06:54:12Z; deleted ~2026-12-24T08:50Z (~1.93 h, ~$0.26).
- API DELETE returned HTTP 200 and GET confirmed HTTP 404.
- No other instance touched (an unrelated `nift-openai-docs-cert` instance was
  left running untouched).
- NHM raw archive SHA-256 verified both locally and on the instance:
  `d48dee823f2a58874751fe8c3e4a29f18207ff6544b9419479df384ef86e40db`.

## Linode synthetic scaling (simple 7.2M-style tracking; threshold=8)

Full baseline build + candidate conversion; one warm targeted invocation:

| Pages | Baseline target 1 | Candidate target 1 | Candidate RSS |
|---:|---:|---:|---:|
| 100 | 11.2 ms | 5.6 ms | 8.1 MiB |
| 1,000 | 9.9 ms | 5.9 ms | 8.0 MiB |
| 10,000 | 24.4 ms | 6.3 ms | 8.0 MiB |
| 100,000 | 224.5 ms | 32.6 ms (cold outlier) | 8.0 MiB |
| 200,000 | 313.0 ms | 8.8 ms | 8.0 MiB |

Candidate target latency is now roughly flat (startup/render bound) with no
remaining project-size-proportional directory scan or index fault.

## Linode delta stress

10,000 consecutive targeted builds (mixed repeated + distributed pages):

- total 51.37 s; average 5.14 ms; first 10% 4.74 ms; last 10% 5.09 ms
- bounded delta 149,814 bytes after compaction
- all correctness/fault checks passed
- local Makefile stress (1,000 builds) passes in ~3.2 s with delta 119,176 bytes.

## Real Natural History Museum London agent migration (Linode, monolithic)

Prepared 7,204,807 tracked pages from the verified r2 raw archive.

- Prepare: 12m08s, 1.11 GiB peak RSS.
- Baseline v4.20.0 full build (`build --all`): 44m23s, 4.68 GiB peak RSS.
- Candidate conversion (full open + v3 cache write): 14.7 s.
- Output SHA-256 samples unchanged across baseline/candidate/targeted builds.

| Workload | v4.20.0 | Candidate | Change |
|---|---:|---:|---:|
| Single targeted page | 31.66 s first / 15.2–17.0 s warm, 1.99 GiB | **0.0108 s, 8.5 MiB** | >1,400× warm, 99.6% less RSS |
| 10 targeted pages | 16.99 s, 1.99 GiB | **0.0166 s, 9.0 MiB** | ~1,020× |
| 100 targeted pages | 16.12 s, 1.99 GiB | **0.0801 s, 9.1 MiB** | ~200× |
| 1,000 targeted pages | 15.19 s, 1.99 GiB | **0.669 s, 14.0 MiB** | ~23× |
| Homepage (`index`) target | not paired | 0.0089 s, 8.5 MiB | — |
| Mixed existing + missing target | not paired | 0.0097 s, 8.5 MiB | — |
| Global status | 77.89 s, 2.49 GiB | 66.78 s first / 82.00 s recheck | variable, no reliable gain |
| Global no-op build | 73.19 s, 2.05 GiB | 45.98 s, 2.05 GiB | ~37% faster (single run; synthetic local consistent) |
| Target after directory rename (portability) | 64.60 s, 2.21 GiB | 0.272 s, 90 MiB (old index build) | path-independent output |

Candidate target after index block-checksum hardening: 8.5 MiB single /
14.0 MiB at 1,000 targets; old full-index hash was the source of the 90 MiB
measurement.

Metadata footprint on this agent migration:

- `tracked.json` 547,821,326 bytes; page-cache 1,103,309,672 bytes.
- v2 tracked cache 209,195,616 bytes → v3 383,011,668 bytes
  (+173,816,052 bytes = 24.1 bytes/page; ~165.8 MiB, +9.3% of this project's
  metadata files). Delta overlay ~0.9 MiB after stress.

## Local verification

- `make test-v421-targeted-metadata`: 46 + 57 + 22 + 30 checks, all PASS
  (including 1,000-build stress).
- `v419_consolidated_metadata`: 153 checks PASS.
- `build_recovery`: 996 checks PASS (modified/hash/hybrid).
- `randomized_incremental_differential`, pagination equivalence, dependency
  status/path identity, incremental state transitions, ownership/lock tests PASS.
- ASan/UBSan rebuild and v421 scaling/delta/portability tests PASS.
- Test integrity check: 768 files, 0 findings.

## Remaining before release

- Independent review and full cross-platform GitHub Actions certification.
- Real migrations other than NHM agent (faithful NHM, ACL, Fitzwilliam,
  Museums Victoria, Art Institute, smaller docs sites) and 10M feasibility run.
- Fair paired global status/no-op re-measurement; the NHM status runs varied.
- Confirm the 24 bytes/page metadata trade-off is accepted.
- Release/publication not started; v4.20.0 remains the released version.
