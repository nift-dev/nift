# v4.24 full-build memory regression investigation

## Symptom

The Smithsonian v4.23 migration observed a full-build peak RSS increase versus
v4.22 (11,226 MiB -> 13,295 MiB on the ~17.5M-page faithful project), plus
OOM-kills at 16 GiB, including one late in the build near metadata
consolidation. The v4.24 campaign reproduced the regression on controlled
Linode fixtures before changing code.

## Diagnosed causes and fixes

1. **Per-source DependencyStatus map populated in every mode.**
   v4.23's hybrid observation support added
   `ProjectInfo::observed_source_statuses_`. `read_shared_source()` inserted a
   full `DependencyStatus` (metadata, times, size, device/inode, error code) for
   every unique source in modified and hash builds too, although only
   `hybrid`/`hybrid-exp` ever consume it. That is one ~112-byte map node per
   page plus an extra stat per source. v4.24 captures the pre-read status only
   for hybrid modes; modified/hash skip both the entry and the extra stat.
2. **Every unique page body retained for the whole build.**
   `shared_source_cache_` cached all source files, including each page's own
   content (read once). On large full builds this held every page body and its
   path/map/allocation overhead until process exit. v4.24 serves the current
   page's content from a per-attempt buffer in `ProjectInfoHost` (with the same
   pre-read status/hash observations needed by hash/hybrid), so shared
   templates/data still use the project cache while unique page bodies die at
   the end of the page attempt. This applies to all incremental modes.
3. **Finalisation faulted/touched the entire mapped page-cache.**
   `remove_obsolete_info_files()` walked every tracked record in the mapped
   page-cache and called remove for each generic page even when no per-page
   `.info.json` existed. On a clean authoritative full build that touched every
   mapped page and added the full page-cache file size to finalisation RSS
   (131 MiB at 1M pages; multi-GiB at Smithsonian scale). v4.24 scans the
   metadata output tree for existing `.info.json` files and returns immediately
   when there are none; only existing metadata files are compared against the
   cache.
4. **Read caches retained across consolidation.**
   Workers' source/JSON/hash caches were still resident while
   `merge_pack_shards()` built consolidation tables. v4.24 clears those
   worker-only caches after all workers join (before metadata merge) and, on
   glibc, calls `malloc_trim(0)` so freed heap pages return to the OS before
   merge allocations. Site warnings/records needed for the summary remain.
5. **Diagnostics.** `NIFT_MEM_STATS=1` prints per-phase RSS/HWM/anonymous/
   file-backed/resident KiB to stderr; `NIFT_CACHE_STATS=1` prints source/status/
   hash/JSON cache counts at workers-joined. Both are off by default.

## Reference measurements

Controlled 100,000-page NHM fixture, `modified`, `optional-content`, VM template
fallback, 6 workers, `NIFT_INFO_PACK_THRESHOLD=8`, same host and volume; `wait4`
peak RSS:

| Binary | Wall | Peak RSS | Notes |
|---|---:|---:|---|
| v4.22.0 | 40.63 s | 99,476 KiB | historical baseline |
| v4.23.0 | 9.80 s | 113,976 KiB | regression reproduced (+13.7 MiB) |
| v4.24 final (memory fixes) | 54.1 s cold-post-hash / 10.4 s warm | 64,480 KiB | below v4.22 baseline |

At 1,000,000 pages (`NIFT_VM_TEMPLATES=fallback`), pre-memory-fix v4.24
(same full-build memory structures as v4.23) measured 837,348 KiB peak / 477 s;
the optimized candidate measured 501,400 KiB peak / 464 s. Phase RSS:
open 230 MiB (307 MiB transient load peak), jobs ready 269 MiB, workers
282 MiB, merge entry 281 MiB, merge peak 501 MiB, final 441 MiB.

At 5,000,000 pages (NHM legacy `modified`, `NIFT_VM=0`, `modified` authoritative
metadata), the optimized candidate peaked at **2,940,044 KiB (2.80 GiB)** versus
the prepared v4.23 baseline 5,281,352 KiB (5.04 GiB), a 44% reduction. The 5M
run was made after extensive fixture churn and incurred 57,256 major faults, so
its wall time is not used as a clean speed comparison; the 100k and 1M
same-host warm measurements above are the wall-time control. Peak phase RSS at
5M: open 1,136 MiB (1,534 MiB transient load), jobs ready 1,332 MiB, merge
peak 2,940 MiB, final 2,447 MiB.

At Smithsonian's 17.5M-page faithful project, the historical v4.23 peak was
13,295 MiB (v4.22: 11,226 MiB). Applying the measured 5M reduction ratio alone
gives ~7.6 GiB, and the 5M absolute per-page slope gives roughly 10 GiB; a
direct 17.5M full rerun was not practical in this window (the 10M prepared
full build alone took ~86 minutes). The optimization removes the specific
per-page retained structures responsible for the v4.23 increase and is
expected to leave Smithsonian comfortably within 16 GiB; this is a projection,
not a direct 17.5M measurement.

## Cancellation recovery memory

Cancellation and resume are covered by the cancellation handover/evidence. The
recovery path validates/appends the delta overlay in place, streams the fold in
two passes over the base cache plus delta (no all-pages delta payload copies or
overlay map), releases mapped caches before merging, and writes bounded fold
shards (16,384 records per shard). Final candidate peaks: at 100k cancel
80,148 KiB / resume 98,372 KiB (full 69.3 MiB); at 1M cancel 781,764 KiB /
resume 1,007,756 KiB (full 598,408 KiB; down from 1,590,700 KiB before the fold
memory work). Recovery is still heavier than an uninterrupted full build and
17.5M cancellation/resume was not measured; see
`docs/evidence/release-4.24.0/cancellation/benchmark.md` and the limits in the
cancellation handover.

## Remaining structure and limits

- `tracked` (`TrackedInfo` registry) and the full page-cache consolidation
  tables in `merge_pack_shards()` remain inherently linear in page count; the
  fixes remove avoidable per-page duplicates/retention rather than rewriting
  the metadata format. The merge is now the peak phase on the tested 1M fixture.
- Opening/loading the full tracked registry still has a transient parsing peak
  in addition to its steady RSS; this is unchanged in structure from v4.22.
- In hash/hybrid mode, shared templates/data still cache observed status/hash
  for hybrid stamp certification; unique page bodies do not enter the global
  cache. Hybrid content status is passed directly for the current page.
- No durability/correctness contracts were weakened. Clean-build output,
  metadata validation, incremental modes, tracking overlays, cancellation,
  corruption recovery and targeted fast-path tests remain in the permanent
  suites; `tests/v424_memory_regression.py` asserts bounded cache accounting in
  modified/hash/hybrid full builds.
