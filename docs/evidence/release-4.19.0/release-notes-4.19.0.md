# Nift v4.19.0 — Consolidated incremental metadata, lower memory and hook safety

Nift v4.19.0 makes the consolidated page-state cache authoritative for large
modified-mode projects, replaces millions of per-page `.info.json` files with
an atomically published checksummed database, reduces large-build and
incremental memory, and hardens metadata conversion, corruption recovery and
optional-content/build-hook races. Public language, template, filesystem,
Runtime 2.0, and C ABI contracts remain compatible.

## Authoritative consolidated metadata

- Large modified-mode projects (20,000+ tracked pages by default) store
  eligible page metadata in `.nift/public/page-cache.bin` and mark authority
  with the database header bit and `.nift/public/authoritative-metadata`.
  Eligible pages no longer create millions of per-page `.info.json` files.
- Full builds publish a new database through a temporary file and atomic rename.
  Incremental updates append validated records while preserving the previous
  complete header until a single checked header commit; a torn or corrupt header
  is rejected and the marker forces a rebuild rather than trusting stale data.
- Complex pages (pagination, present user sidecars, dynamic path/type/listing
  observations, warnings/unknown values, strict-values projects or unsupported
  metadata) retain per-page authoritative `.info.json` files.
- Missing, truncated, corrupted, duplicate-record, structurally invalid or
  non-authoritative metadata under an authoritative marker triggers a safe
  rebuild. Conversion from old projects is explicit on full/repair builds,
  preserves complex metadata, removes obsolete eligible `.info` files only
  after success, and completes interrupted/failed conversions on recovery.
- v4.18 projects remain readable; v4.19 projects downgraded to v4.18 rebuild
  missing per-page metadata and the resulting mixed state is detected correctly
  when reopened by v4.19. Moving below the threshold or switching away from
  modified mode retires consolidated state and regenerates legacy metadata.
- The threshold can be overridden with `NIFT_INFO_PACK_THRESHOLD` for tests.

## Correctness, safety and memory

- Optional-content missing-directory caching is disabled when page or
  discovered build hooks are present. Root/content absences are recorded so
  content or sidecars appearing later invalidate affected pages; a disagreement
  observed during a build fails the build and marks succeeded pages for rebuild
  rather than claiming stale success. Filesystem permission errors are not
  treated as missing content.
- Page-cache validation streams payload hashing through a bounded buffer,
  validates duplicate record ids and timestamps, and releases processed mapping
  pages with `madvise` so large no-op checks do not fault the entire database
  into RSS.
- Large full builds use streamed shard validation, a flat tracked-name table,
  offset-based string interning and sparse error storage, removing hundreds of
  MiB of avoidable transient allocation.
- `TrackedInfo`/dependency status hot paths retain thread-local buffers through
  `nift::tls::owned` and no longer register a C++ TLS destructor, fixing the TLS
  destructor hardening gate.

## Measured results (dedicated 4-vCPU / 8 GiB Linode, Ubuntu 24.04)

Final certification measurements against the exact candidate are recorded in
the campaign evidence and Linux certification summary. Representative results:

- Museums Victoria agent (1,438,217 pages): full build 6:10 (370.5 s, 884 MiB
  peak RSS) vs v4.18.0 541.4 s; warm no-op 5.01 s vs 7.55 s; single/ten-page
  rebuild about 6.1 s vs 9.15 s; candidate full RSS reduced ~39% from the
  v4.18 campaign baseline.
- Artic faithful (166,512 pages): authoritative metadata reduces `.nift`
  metadata from ~379 MiB / 166,520 files to ~46 MiB / 6 files, full build
  132.1 s (2:12) vs 181.5 s in the comparison run, and warm no-op RSS 156 MiB
  vs 152 MiB (regression reduced from prior 8.7% to ~2.6%).
- Synthetic 1M/2M/3M and remaining final benchmark tables are completed in the
  final campaign report; previous-campaign 3M no-op/single improved ~90%/~86%
  with metadata reduced from 3,000,007 files to 8.
- Remaining memory aspirational targets for MV no-op (~394 MiB vs <350 MiB) are
  reported, not hidden; no memory-driven architecture rewrite was accepted.

## Correctness verification

Dedicated `test-v419-consolidated-metadata` covers threshold boundaries,
growth/shrink across the threshold, mixed eligible/complex pages, modified/hash/
hybrid modes, pagination, sidecars, hooks, dynamic dependencies, external paths,
missing outputs, failed/interrupted builds, conversion crashes, corruption,
duplicate records, optional-content appearance and randomized clean-build
equivalence (151+ checks). `test-v419-upgrade-compat` verifies v4.18 <-> v4.19
conversion, downgrade/reopen and mixed metadata (run against the official v4.18
binary). Linux release certification passes the required regression aggregate,
GCC/Clang warning walls, sanitizer builds and the metadata contracts.
