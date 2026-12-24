# Nift v4.21.0 — Fast targeted builds for large projects

Nift v4.21.0 introduces a lightweight metadata fast path for targeted modified,
hash and hybrid builds on large projects. Rebuilding a named page or small set
of pages no longer needs to load and decode the complete project page-cache and
tracking document. Public language, template, filesystem, metadata-persistence,
Runtime 2.0 and C ABI contracts are unchanged.

## Changes since v4.20.0

- **Indexed tracked metadata (format V5).** The tracked cache now stores record
  offsets and checksums, sorted name-hash and index blocks with checksums covering
  both arrays, and a full chunked source digest of `tracked.json`. The digest is
  verified on every targeted open, including same-size edits on filesystems with
  coarse timestamps, with full-loader fallback and regeneration on mismatch.
  v4.20 V2 caches upgrade on first full open. Unreleased v3/v4 development-snapshot
  caches are rejected and regenerated from source; no released format is orphaned.
- **Lazy targeted loading and incremental metadata overlay.** The targeted loader
  materialises only requested entries, without decoding the full page-cache. A
  bounded, checksummed delta overlay (format v2, compacted at 1 MiB) records new
  build results while preserving base-cache identity and previous committed
  entries on normal append failures. Full metadata merges fold and remove the
  delta. Targeted builds use the overlay without materialising unrelated pages.
- **Faster targeted builds.** Targeted modified, hash and hybrid builds avoid the
  full metadata load and skip the stale-temporary directory sweep when taking the
  targeted write path. Index lookups validate only the covering name-hash/index
  block. Full builds, global status and fallback builds retain the existing full
  metadata checks and behavior.
- **Correctness and portability hardening.** Source digest validation, cache
  corruption fallback, delta recovery/healing, atomic replacement with unique
  `.nift-tmp-*` names, and lazy-loading locking were strengthened through two
  independent reviews and new fault-injection, mode, scaling and portability
  suites. The four `v421` suites skip only on Windows because their assertions
  inspect POSIX fast-path artifacts; Windows retains full-path correctness.

## Measured impact

Representative final-candidate measurements against v4.20.0 on the same hosted
fixtures (see `docs/evidence/v421-targeted-scaling/` for full evidence):

| Workload | v4.20.0 | v4.21.0 |
|---|---:|---:|
| 10,000,000-page project: single targeted build | 14.34 s / 2.10 GiB | **0.065 s / 11.4 MiB** |
| 10,000,000-page project: 1,000 targeted builds | 12.99 s / 2.10 GiB | **0.242 s / 12.7 MiB** |
| 10,000,000-page project: global no-op build | not measured | 5.84 s / 1.91 GiB |
| 548 MB tracked.json: single targeted build (warm) | 2.107 s / 264.6 MiB | **39.6 ms / 11.5 MiB** |
| 548 MB tracked.json: single targeted build (cold) | — | 230.4 ms / 11.4 MiB |
| NHM agent migration: single unchanged target (`075ac7d9` measurement) | 28.77 s / 1.94 GiB | 0.024 s / 9.07 MiB |
| NHM agent migration: global no-op build (`075ac7d9` measurement) | 72.92 s / 2.00 GiB | 52.08 s / 2.00 GiB |

The full source digest adds amortised validation cost on very large tracking
documents while preserving small-memory targeted builds. The V5 index and digest
increase on-disk metadata: on the 10,000,000-page fixture V2 287,777,871 B became
V5 529,027,952 B; on the Natural History Museum agent fixture V2 209,195,616 B
became V5 383,011,668 B (+24.1 B/page). This is a deliberate trade for complete
source validation and fast indexed lookups.

## Certification and compatibility

- Targeted-build mode, scaling, delta-fault, portability and upgrade tests,
  release certification, ASan/UBSan targeted runs and two independent
  correctness reviews pass. Public release remains gated on the complete
  regression run, exact-commit pre-release GitHub Actions, final NHM validation
  and website preparation.
- The v4.21 campaign modifies only local build metadata acceleration; generated
  output, CLI commands and project source compatibility are unchanged. Rollback
  to v4.20.0 requires no project changes: v4.20 rejects V5 metadata and rebuilds
  its metadata from source.
