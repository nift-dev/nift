# Fitzwilliam v4.17 incremental-performance candidate

Status: **candidate changes, not a v4.17 release**. The work below is validated
by the focused contracts listed here; full cross-platform/sanitizer release
certification has not been run, so no release was cut from these findings.

## Evidence drivers (published v4.16.0 executable on the same dedicated 4-vCPU host)

| Workload | v4.16.0 | Candidate | Notes |
| --- | ---: | ---: | --- |
| Art Institute 166,512-page warm no-op | ~57.7 s | — | Real comparison run showed 57.7 s on the same host, not the old 3.5 s figure; the discrepancy was host/cache dependent. |
| Fitzwilliam 684,443-page warm no-op | 67.4 s | 7.4 s steady | Directory/state I/O dominated; candidate caches cut full-scan metadata reads. |
| Fitzwilliam page-info pack load | — | 714 MiB mmap | One sequential archive replaces 684k random small `.info.json` reads. |
| Fitzwilliam tracked registry open | 2.9 s | ~0.8 s | Parallel simple-entry parsing + hash-validated simple registry cache. |
| Fitzwilliam full build (16 workers) | 262.8 s | 221.1 s | Faithful project, cold pages. Agent: 327.6 s -> 243.5 s. |
| Fitzwilliam full prepare | 548 s (Python) | 99 s (Go) | Native Go extraction, parallel workers, optional empty content files; optional-content removes 684k placeholder files and content stats. |

The full build still misses the aspirational <150 s target at this scale; the
dominant remaining cost is per-page template parsing/rendering. This campaign
does not hide that gap.

## Core changes

1. **Intrinsic page members are not hierarchy consumers.** `page.name`,
   `page.title`, `page.path`, `page.url`, `page.type`, `page.metadata` and
   `page.content` are resolved without building the hierarchy index or recording
   `.nift/hierarchy.fingerprint`. Only `parent`, `children`, `ancestors`,
   `descendants` and `siblings` depend on hierarchy structure. Adding/removing
   an unrelated page no longer invalidates all pages; explicit `page(name)`
   still records the hierarchy dependency. Regression:
   `tests/v417_hierarchy_intrinsic_incremental_smoke.sh`.

2. **Large-project page-info pack.** For modified-mode projects above the
   large-project threshold (default 20k; override with
   `NIFT_INFO_PACK_THRESHOLD` for focused tests), newly written `.info.json`
   bytes are appended to per-worker shards and merged into
   `.nift/public/page-info.pack`. Full successful rebuilds replace it
   atomically; incremental builds append updated records. Change detection
   validates each page's info-file mtime before using the mapped record, and a
   corrupt/stale/missing pack always falls back to authoritative per-file
   reads.

3. **Directory snapshots and directory listings.** Output and content parent
   directory mtimes are cached in `.nift/public/dir-snapshot.bin`. Matching
   directories skip per-page output existence stats; mismatches are listed once
   per parent to detect deleted outputs, then refreshed after a successful full
   build. `.deps.json` sidecar absence is also skipped when the content parent
   snapshot matches and the info certificate says no sidecar exists.

4. **Large-project registry cache and parallel parser.** The simple
   `tracked.json` entry shape is split and parsed in parallel; a source/config
   hash-validated registry cache removes repeat JSON parsing. Sidecar discovery
   caching is also enabled for large projects with few content directories. Any
   complex/tracked metadata shape falls back to the full parser. External
   `tracked.json` edits, sidecar directory changes, and content are revalidated;
   no timestamp-only shortcut is used for registry contents.

5. **Open-at directory fd cache and write-path acceleration.** POSIX file
   reads/stats/temp writes/renames/chmods reuse a small thread-local LRU of
   hot parent directory fds, avoiding repeated full-path lookups in flat
   267k-file directories while falling back to ordinary paths for unique
   directories. A double-close bug in the first prototype was fixed and is
   covered by the full verification/browser runs.

6. **Optional content mode.** Config `"optional-content": true` allows tracked
   templates that execute `@content` to render an empty body when the content
   file is absent, without recording a content dependency. Existing content
   files remain authoritative if present. Migrations omit 684k empty
   placeholder files and their per-page stats. Default projects remain
   unchanged.

## Focused verification run

- `tests/v43_hierarchy_incremental_smoke.sh` — pass
- `tests/v43_hierarchy_smoke.sh` (NIFT_VM=0) — pass
- `tests/v43_hierarchy_pay_for_use_smoke.sh` — pass
- `tests/v417_hierarchy_intrinsic_incremental_smoke.sh` — pass
- `tests/v417_large_caches_smoke.sh` — pass (covers pack, corrupt pack
  fallback, snapshot, output deletion, tracked-cache invalidation, optional
  content, clean/incremental parity)
- `tests/large_site_scaling_gate.py --small 2000 --large 8000 --runs 1` — pass
- `tests/config_validation.sh`, `tests/comments_smoke.sh` — pass

## Release gate still required before v4.17

Full GCC/Clang warning walls, sanitizers, Windows/macOS/FreeBSD builds,
complete hash/hybrid incremental differential suites, recovery campaign,
sidecar contracts, large-site performance jobs and release packaging.
