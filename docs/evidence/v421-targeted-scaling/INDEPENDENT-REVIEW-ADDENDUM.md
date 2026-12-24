# Independent review addendum — Nift v4.21 follow-up

Repository: `/home/nick/Repositories/nift/v421-work/nift`
Branch: `v4.21-campaign`, reviewed commit `01dc823e` (parent of prior review report).
Previous report: `/home/nick/Repositories/nift/v421-work/independent-review.md`.

Tests run against the worktree binary:

- `tests/v421_targeted_scaling.py` — PASS (55 checks)
- `tests/v421_targeted_modes.py` — PASS (57 checks)
- `tests/v421_portability.py` — PASS (30 checks)
- `tests/v421_delta_stress.py --builds 200` — PASS (24 checks)

## Status of previous findings

### 1. Corrupted `index_indices` resolving existing target as missing — RESOLVED

`tracked_index_block_checksum()` now covers both the hash and index arrays
(`src/ProjectRead.cpp:722`), the v3 writer uses it (`:930`), and the targeted
loader verifies the covering block before reading any candidate record and
during `verify_index_absent()` (`:1899-1924`, `:1930-1957`). The previous
reproducer (corrupted index-indices) now falls back to the full loader and
builds the target correctly; the new regression test passes.

The full loader does not validate per-block checksums, but it validates the
whole payload checksum (`:1061-1065`) which covers hashes, block checksums and
indices; writer/targeted block format is consistent.

### 2. Delta append committed-prefix validation / healing / failure preservation — MOSTLY RESOLVED

- The full committed record prefix is now checksum-validated before append via
  `read_pack_delta_entries()` (`src/ProjectInfo.cpp:575-582`). Corrupt middle
  entries force a rewrite of the valid prefix + new records instead of silently
  appending behind a corrupt entry; the new mid-corruption test passes.
- Header-write failure now attempts to truncate back to `old_size` and restore
  `old_header` (`:625-646`), so a normal append failure preserves the old
  prefix rather than deleting the delta.
- Two residual gaps remain (see below): a corrupt *header* still discards all
  prior delta entries, and a read error on an existing delta is treated as a
  clean empty prefix.

### 3. Empty/omitted template path accepted by targeted loader — RESOLVED (partial scope)

`read_record()` now rejects only non-empty non-simple template paths
(`src/ProjectRead.cpp:1882`). Content-only entries omit/empty `template` and
now use the targeted delta path; the new content-only test passes.

Residual from the original finding: non-empty template paths that need lexical
normalisation (e.g. `./templates/x.html`, `a/../b`) are still rejected by the
targeted loader and force full fallback (correctness preserved, fast path lost).

### 4. Targeted source validation digest + coarse timestamp guard — RESOLVED IN PART

`source_sample_hash()` is written to header offset 120 and verified on targeted
open (`src/ProjectRead.cpp:935`, `:968`, `:1798-1811`). The loader also rejects
caches where both `mtime_nanoseconds` and `ctime_nanoseconds` are zero
(`:1804-1805`). Small/medium `tracked.json` files (<=16 MiB) are fully hashed,
so same-size edits preserving mtime are caught even without ctime change.

Residual risk assessment:

- Files >16 MiB are sampled at only 8×8 KiB windows (`:663-697`). A same-size
  edit outside those windows on a coarse-timestamp filesystem where mtime/ctime
  tick granularity still produces the same stored stamp can be accepted.
- The coarse guard only triggers when *both* nanosecond fields are exactly 0.
  Filesystems exposing coarse but non-zero timestamps still rely on the digest.
- If the stored digest field is 0 (e.g. hashing failure at cache write time, or
  a malformed header) the digest check is skipped entirely (`:1808`), leaving
  only stat metadata.
- `write_tracked_cache()` re-reads the current `tracked.json` for the digest
  (`:935`); a same-stamp same-size modification between parsing and cache write
  could store a digest of the new content against parsed old entries. This is a
  narrow race combined with coarse/restored timestamps.

### 5. Partial modified mode authoritative metadata without loaded pack — NOT ADDRESSED

`open_impl()` still sets `authoritative_metadata_ = modified_mode` without
loading the pack (`src/ProjectInfo.cpp:1556`), and `build_many()` still skips
`ensure_info_pack_loaded()` while partial (`:4624`). `authoritative_page_reasons()`
therefore still reports `"consolidated page build metadata is missing or corrupt"`
when `compact_cache_` is null (`:2944-2946`), causing prerequisite rebuilds and
misleading diagnostics in targeted builds with `depends`.

### 6. Base page-cache identity validated only by header — NOT ADDRESSED

`pack_delta_base_identity()` (`src/ProjectInfo.cpp:401-433`) and
`packed_metadata_header_for_targets()` (`:761-806`) still validate only the
header hash/fields, not the base payload against `payload_hash`. A corrupted
payload with intact header is still accepted by targeted open/append until the
full loader later detects it. Correctness falls back eventually, but the
targeted path should not treat an unverified base as authoritative.

### 7. Windows test skips and release certification inclusion — RESOLVED

All four `tests/v421_*.py` scripts skip on `sys.platform == "win32"` with exit 0
before asserting POSIX-only artifacts. `scripts/release_certify.py:25` now
includes `test-v421-targeted-metadata`, matching the `Makefile` target.

### 8. Temp-file uniqueness / atomic replace / portability — MOSTLY RESOLVED

- Temp names now include PID + atomic counter and contain `.nift-tmp-`, matching
  the stale-temporary owner-PID convention (`src/ProjectRead.cpp:729-735`,
  `:941`; `src/ProjectInfo.cpp:500-508`), and both writers use
  `filesystem::replace_file_atomic()` (`src/ProjectRead.cpp:1036`,
  `src/ProjectInfo.cpp:540`).
- Residual minor issues: narrow `.string()` paths remain for `fopen`/temp on
  Windows, and `long` `fseek`/`ftell` limits remain for >2 GiB caches. Stale
  `.nift-tmp-*` files in `.nift/public` are only reclaimed if a recovery sweep
  reaches that parent.

### 9. Lazy materialization locking / atomic partial flag — RESOLVED

`partial_tracked_` is now `std::atomic<bool>`, lookups/materialization take
`materialize_mutex_` (now `std::recursive_mutex`), and `lazy_lookup_cache_` is
cleared under its mutex on `open_impl()` (`src/ProjectInfo.h:373-378`,
`src/ProjectInfo.cpp:1522-1527`, `:1595-1611`, `:1822-1885`). Retired tracked
storage still preserves in-flight pointers. No new deadlock or unlocked
`find`/`lookup_tracked_no_materialize` path found in the intended single-open
usage.

### 10. Lazy lookup cache nit — MOSTLY RESOLVED

Cache is now cleared on reopen (`src/ProjectInfo.cpp:1525-1527`), and
invalid/non-simple requested names no longer force full materialization because
the targeted loader skips them rather than returning false (`src/ProjectRead.cpp:1947`).
Per-open negative caching remains by design.

## New / remaining findings from this follow-up

### A. Low/Compatibility: v3 cache format changed in place without a version bump

Files/lines:
- `src/ProjectRead.cpp:578` (`kTrackedCacheVersionV3` unchanged at 3)
- `src/ProjectRead.cpp:935`, `:968` (header offset 120 changed from
  `index_checksum` to `source_digest`)
- `src/ProjectRead.cpp:722` (block checksum formula changed to include indices)
- `src/ProjectRead.cpp:1056-1065` (full loader still accepts any v3 payload by
  full-payload checksum and never validates block checksums or offset 120)
- `src/ProjectRead.cpp:1416-1417` (upgrade rewrite only happens for v2;

A v3 cache written by an earlier v4.21 snapshot (old index block checksum
formula and header offset 120 = `index_checksum`) is still accepted by the full
loader, but the targeted loader rejects it on the digest/block checksum and
`load_tracking()` never rewrites an already-v3 cache. Such caches will
permanently fall back to the full loader until `tracked.json` changes or the
cache file is removed. Correctness is preserved; this is a migration/performance
regression for pre-existing v3 caches. (v2 caches from v4.20 upgrade correctly
to the new v3 writer.)

### B. Minor: Delta append treats a read failure as a clean empty prefix

Files/lines:
- `src/ProjectInfo.cpp:442-443` — `read_pack_delta_entries()` returns early on
  `read_file_checked()` failure without setting `*clean = false`.
- `src/ProjectInfo.cpp:575-590` — `append_pack_delta_entries()` then sees
  `exists && clean` and appends in place to the existing file, writing a header
  with `entry_count = existing.size() + added` (only the new entries) while old
  bytes remain between the header and the appended records.

On a transient read failure (or any case where `fs::exists()` succeeds but
`read_file_checked()` fails), the resulting delta is structurally malformed and
the appended records may be unreadable until a later corruption-heal rewrite.
The old implementation always rewrote atomically when it could not parse the
existing file. The function should mark unclean on read failure or rewrite.

Related residual from finding #2: a corrupt delta *header* still returns early
from `read_pack_delta_entries()` with no payloads (`src/ProjectInfo.cpp:444-454`),
so the next append discards all previously valid committed records rather than
salvaging them. This can cause conservative rebuilds/full fallback but not
incorrect output.

### C. Minor: Delta append failure restore is best-effort on disk errors

The restore path (`src/ProjectInfo.cpp:625-646`) truncates and rewrites the old
header non-atomically; if `fopen`/`resize_file`/header restore fails, it can
still leave a malformed delta or remove the file. This is an improvement over
unconditionally deleting the prefix, but not crash/error atomic.

## Summary

- Previously major issues #1, #2 (record-prefix/healing/failure preservation),
  #3 (empty template), and #4 (digest + coarse guard) are substantially fixed;
  #1/#3 are fully resolved for their stated cases, #2 has header-corruption and
  read-error residuals, #4 has sampled-hash/coarse-filesystem residual risk.
- Windows skips (#7), temp naming/atomic replace (#8), lazy locking (#9), and
  reopen cache clearing (#10) are addressed, with only minor residual
  portability/large-file issues.
- Still outstanding from the prior report: #5 (partial authoritative metadata
  reason behavior) and #6 (base payload hash not verified on targeted open).
- One new meaningful regression: v3 cache layout/checksum change without a
  version bump   leaves old v3 caches unrepaired/permanently on full fallback; and
  one new delta-append edge regression on read failure treating the file as a
  clean empty prefix.

## Final verdict — commit `36613284` (v4.21 candidate)

**Residual concerns 1 (full source digest) and 2 (base page-cache payload
corruption) are ACCEPTED/CLOSED for correctness. No blocking correctness issue
remains.**

Evidence:

1. **Full source digest — CLOSED for deterministic stale-metadata prevention.**
   `source_digest_from_bytes()` (`src/ProjectRead.cpp:632-641`) and
   `source_digest_from_file()` (`:643-701`) hash every 1 MiB chunk with the same
   `tracked_fast_hash()` (`:728-744`) and combine in index order, so parse-path
   writer (`:1264`, `:1776-1781`) and targeted loader (`:1838-1842`) are
   deterministic and byte-identical; the v2 upgrade recomputes via the same
   file helper (`:1442-1446`). No sampled-hash logic remains in source.
   Targeted validation requires nonzero stored/actual digest (`:1838-1841`) and
   still checks stamps (`:1833-1835`); any same-size/same-timestamp edit
   anywhere in tracked.json changes the full digest, so targeted falls back to
   the full loader, which validates the full `source_hash` (`:1080-1089`) and
   rewrites V5 (`:1776-1781`). V5 rejects old V3/V4 (`:1080-1088`, `:1822`);
   deletion/corruption of the cache demonstrably recreates V5. Verified with
   `tests/v421_targeted_scaling.py` (58 checks), `v421_targeted_modes.py` (57),
   `v421_portability.py` (30), `v421_delta_stress.py --builds 200` (24), plus a
   manual V4->V5 migration check. Non-blocking residuals: the v2-upgrade path
   re-reads the file between stamp checks (`:1442-1446`), and targeted does not
   re-stat after its digest read (`:1838-1842`), leaving only a narrow
   concurrent-edit race; a corrupted V5 header digest (offset 120) is ignored
   by the full loader (`:1075-1089`) and rejected by targeted, causing
   permanent full-loader fallback (correct, repair-limited) until source/cache
   changes.

2. **Corrupt page-cache payload with intact header — CLOSED.**
   Full open validates the payload hash before mapping/loading metadata
   (`src/ProjectInfo.cpp:900-926`), so corrupt payload leaves `compact_cache_`
   null. In a targeted open, `packed_metadata_header_for_targets()` still checks
   only header fields (`:761-806`), but no page records are trusted:
   `authoritative_page_reasons()` immediately returns "missing or corrupt" when
   `compact_cache_` is null (`:2944-2946`), forcing rebuilds of requested pages
   and prerequisites. Manual sentinel-output reproduction confirmed targeted
   build replaces stale output, appends delta, `status` reports 12/12 corrupt,
   and full build repairs cache and removes delta (`:1401` winning path /
   `:1161` incremental path). Delta base identity remains header-only
   (`:401-430`), but delta is only loaded after base payload validation
   (`:1013`, `:1121`) or after merging validates old payload (`:1116`), so
   corrupt metadata cannot be resurrected; full repair discards the delta. The
   new test at `tests/v421_targeted_scaling.py:239-253` checks correct
   output/status but not rebuild-vs-skip (unchanged expected output); manual
   sentinel test covered that gap, so the test is weak but behavior is correct.

3. **Delta prefix/read-failure and index-block checks.** Read failure now marks
   dirty (`src/ProjectInfo.cpp:443`) and triggers a full rewrite from the valid
   prefix + new payloads (`:578-582`), fixing the prior append-behind-corrupt
   regression; mid-corruption/header corruption only drops entries
   conservatively (rebuild fallback, not wrong output). Restore on write failure
   remains best-effort (`:627-643`). Index block checksum covers hashes+indices
   (`src/ProjectRead.cpp:746-750`) consistently in writer (`:954`) and targeted
   verification (`:1931-1953`); binary-search blocks and found slots are
   verified (`:1969-1978`), and full payload checksum covers index blocks, with
   no newly introduced edge bug found.
