# Fitzwilliam v4.17 performance work

Status: **v4.17.0 candidate** (branch `perf/fitzwilliam-v417`). The changes
below are validated by the focused contracts, ASan/UBSan hardening and the
27-suite Linux release-certification aggregate. Cross-platform release
rehearsal, official artefact benchmarking and four-migration publication are
tracked separately in the campaign evidence.

## Measured results (dedicated 4-vCPU / 8 GiB Linode, 684,443 pages)

| Workload | v4.16.0 baseline* | Previous candidate | Current candidate |
| --- | ---: | ---: | ---: |
| Preparation (Go full) | 548 / 585 s (Python) | 104.7 / 104.2 s | **96.9 / 106.1 s** |
| Nift full build | 262.8 / 327.6 s | 221.1 / 243.5 s | **246.8 / 272.7 s** |
| Search index | — | — | **2.9 / 1.9 s** |
| Complete full pipeline | 819.8 / 921.6 s | 328.1 / 349.4 s | **~347 / ~381 s** |
| Warm no-op (median) | 67.4 / 66.2 s | 7.4 / 7.4 s | **3.26 / 2.98 s** |
| Warm no-op peak RSS | — | ~1.18 GiB | **272 / 270 MiB** |
| Single-record edit complete pipeline | — | 9.5 / 14.4 s | **6.47 / 7.15 s** |
| Add route complete pipeline | — | 12.8 / 11.2 s | **10.03 s** (faithful) |
| Delete route complete pipeline | — | 11.7 / 11.6 s | **10.22 s** (faithful) |
| Derived metadata caches | — | 762 MiB (714 + 48) | **139 MiB** (105 + 34) |

Values are faithful / agent-oriented unless noted. *The v4.16 baseline and
previous-candidate numbers are from the prior same-plan campaign; the current
candidate was measured on a fresh dedicated instance of the same Linode plan
(AMD EPYC 7713, 4 vCPU, 8 GiB). Host/cache variance affects full-build timing.

The current candidate meets the derived-metadata stretch target (<150 MiB) and
the incremental memory stretch target (<350 MiB), and meets the warm no-op
initial target (<4 s). It misses the <2 s no-op stretch target, the <6 s
complete edit target slightly, the add/delete <6 s target, and the full
build/pipeline aspirational targets. Remaining full-build cost is dominated by
per-page template parsing/rendering and filesystem work; no target gap is
hidden.

## Core changes

1. **Intrinsic page members are not hierarchy consumers.** `page.name`,
   `page.title`, `page.path`, `page.output_path`, `page.url`, `page.type`,
   `page.metadata` and `page.content` are resolved without building the
   hierarchy index or recording `.nift/hierarchy.fingerprint`. Only
   `parent`, `children`, `ancestors`, `descendants` and `siblings` depend on
   hierarchy structure. Regression:
   `tests/v417_hierarchy_intrinsic_incremental_smoke.sh`.

2. **Checksummed compact page-state cache.** For modified-mode projects above
   the large-project threshold (default 20k; override with
   `NIFT_INFO_PACK_THRESHOLD` for focused tests), build workers emit compact
   records into shards. Full successful rebuilds merge them atomically into
   `.nift/public/page-cache.bin`: a 176-byte checksummed header, fixed 64-byte
   records, interned shared strings, dependency-id lists and deduplicated
   req/absent lists. Incremental builds append raw records to a validated append
   log. Change detection checks the authoritative info-file mtime plus a tracked
   metadata hash and hook signature before trusting a compact record; any
   mismatch, complex page shape, corruption or hash failure falls back to the
   per-file `.info.json` path. The cache detects random corruption with both
   header and payload hashes.

3. **Compact tracked metadata.** `TrackedInfo` keeps `name`, `title`,
   `template_path` and `order` inline (120 bytes) and stores rare fields
   (`content_ext`, `output_ext`, minify, pagination, type, frontmatter, hooks
   and build pipeline) in a copy-on-write `TrackedExtras` allocation. Simple
   projects allocate no extras. The large-project tracked registry cache stores
   shared template paths once, includes a payload checksum, and is loaded
   lazily for the name index.

4. **Directory snapshots and directory listings.** Output and content parent
   directory mtimes are cached in `.nift/public/dir-snapshot.bin`. Matching
   directories skip per-page output existence stats; mismatches are listed once
   per parent. Absent content parents in optional-content projects are cached as
   absent (zero mtime), avoiding per-page sidecar probes.

5. **Large-project registry cache and parallel parser.** Simple `tracked.json`
   entries are split and parsed in parallel on cache miss; a checksummed
   registry cache avoids repeat JSON parsing. When tracked order changes
   (add/delete), an open-addressed record table finds compact records without a
   large node-based map. Any complex metadata shape falls back to the full
   parser; no timestamp-only shortcut is used for registry contents.

6. **Open-at directory fd cache and optional-content mode.** POSIX
   reads/stats/writes reuse a thread-local LRU of hot parent directory fds.
   Config `"optional-content": true` lets tracked templates that execute
   `@content` render an empty body when the content file is absent without
   recording a content dependency; existing content files remain authoritative.

## Verification and hardening

- `tests/v417_large_caches_smoke.sh` — pass (compact cache, corrupt fallback,
  directory snapshot, output deletion, tracked-cache invalidation, optional
  content, clean/incremental parity).
- `tests/v417_compact_cache_hardening.py` — pass (truncations, 120 random page
  cache mutations, 80 random tracked-cache mutations, append-log corruption,
  add/delete non-aligned lookup, clean parity); also pass under ASan/UBSan.
- `tests/v417_hierarchy_intrinsic_incremental_smoke.sh`,
  `tests/v43_hierarchy_incremental_smoke.sh`,
  `tests/v43_hierarchy_smoke.sh` (`NIFT_VM=0`) — pass.
- `tests/large_site_scaling_gate.py --small 2000 --large 8000` — pass.
- `tests/config_validation.sh`, `tests/comments_smoke.sh`,
  `tests/sidecar_cache_contracts.py`, `tests/v410_build_pipeline.py`,
  `tests/pagination_smoke.sh`, `tests/pagination_ordering_smoke.sh`,
  `tests/v44_hooks_smoke.sh`, crash-recovery and incremental
  state-transition adversarial suites — pass.
- GCC and Clang warning walls — pass; Linux release-certification aggregate —
  **27/27 passed** (`docs/performance/v4.17.0-linux-cert-summary.json`).
