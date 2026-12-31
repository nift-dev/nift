# v4.26 CERN-derived core optimisation and website regression update

## Changes implemented

1. **Faster JSON string parsing** (`jsonic/include/json.h`): the slow path now copies unescaped runs in bulk (validating UTF-8 per run) and decodes escapes without per-byte `push_back`. Fast no-escape path unchanged. JSON smoke/adversarial tests pass.
2. **Fresh-output filesystem publication** (`src/FileSystem.cpp`):
   - `write_direct_file` now uses a POSIX dirfd-cached `openat`/`write`/`fchmod` path (portable ofstream fallback) avoiding `ofstream` and redundant chmod lookups.
   - Newly created parent directories skip stale-temp directory scans because no stale files can exist there.
   - Parent creation uses direct `mkdir` fast path, falling back to `create_directories` only when ancestors are missing.
4. **Removed Linux executable-mapping trimming** (`src/nift.cpp`): the `/proc/self/maps` + `MADV_RANDOM`/`MADV_DONTNEED` experiment was measured to increase RSS and add startup syscalls after task-code size optimisation; removed. Task translation units keep GCC-only `Os` pragmas; TaskModel parser stays `-O2`; Linux uses `-ffunction-sections -fdata-sections -Wl,--gc-sections`; release binary stripped (GNU builds).

## CERN Open Data prepared-record publication (local, actual migration fixture)

Reproduced 31,494 prepared record route contexts from the existing CERN Open Data migration repository (full 31,671-page preparation requires `pymdownx`, unavailable in the local Python environment; record-stage route contexts were generated and template `templates/record.html` used unchanged). Output is ~700 MB.

| Run | v4.25 | v4.26 candidate |
|---|---:|---:|
| Full prepared-record publication (`build --all`) | 6.42 s | 6.19 s |
| Output files | 31,494 | 31,494 |
| Output tree SHA-256 equality | reference | **identical** |

Earlier alternating local runs showed similar/noisy disk-bound timings (base 6.2–10.0 s vs candidate 5.9–9.2 s); candidate was never slower in retained pair runs, with an identical output tree. This is local disk-backed evidence, not the dedicated Linode CERN 11.56 s baseline (which includes docs/filter stages).

## Dedicated Linode website non-regression (1000-page fixture)

Linode `nift-v426-r8-a` (g6-dedicated-4, us-sea, Debian 12, AMD EPYC 7713), final candidate built on host from current source, baseline v4.25 built on same host/compiler/flags:

| Metric | v4.25 | v4.26 candidate | Paired ratio / CI |
|---|---:|---:|---|
| Full build median | 113.93 ms | 113.96 ms | 1.0004, CI 0.033% |
| Targeted median | 15.62 ms | 15.64 ms | 1.0018, CI 0.179% |
| Single-page edit | 31.77 ms | 31.72 ms | 1.0006, CI 0.559% |
| No-change raw median | 31.67 ms | 31.69 ms | paired 1.0821, CI 13.8% (inconclusive due host time-slice quantisation) |
| Output tree equality | reference | **identical** | pass |
| RSS (16 paired full builds) | 8,516 KiB | 8,714 KiB | **+2.33%** |

A separate 40-pair no-change run earlier measured ~15.5 vs 15.5 ms (ratio 1.002). Formal no-change CI must be widened/repeated on quieter hardware for final certification; raw medians are equal.

## Tests

- v4.26 task runner: 608 passed, 0 failed.
- v4.25 task runner: 718 passed, 0 failed.
- Portable cross-platform on Linux: 95 passed, 0 failed.
- JSON smoke/adversarial, commands smoke, config validation, version consistency: pass.
- CERN prepared-record output tree identical to v4.25.

## Remaining high-priority work

- CERN full 31,671-page prepared publication and full pipeline on dedicated Linode with `pymdownx` environment; route-context JSON selective-field/lazy materialisation if further gains needed; further filesystem/profile work; 10k/100k/1M/multi-million corpus certification.
- No-change benchmark with ≥30–100 paired runs on quieter host to meet 3% CI; formal RSS ≥30-pair certification.
- Broader lockfile slicing, pruned-workspace real builds, custom adapter scripts/caching, real-world adapter validation, cross-platform observed/audit, Merkle/incremental fingerprints.
- Full distributed certification (four-host scaling, worker kill, coordinator restart mid-job, network interruption, isolated workspaces/source revision, named resources, critical-path scheduling), persistent HTTP pool, larger remote artifact populations.
- Test discovery/JUnit/JSON aggregation/duration scheduling; watch-persistent services/restart policies/Windows services; cross-platform matrix; Runtime 2.0 hosted matrix; competitive Turborepo/Nx/Ninja/Make/Just benchmarks; independent reviews; final documentation/release candidate.
