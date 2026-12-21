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

`build-threads: 4`; Linode `g6-dedicated-4`, Ubuntu 24.04, ext4. Peak RSS is
the kernel process high-water mark from `/usr/bin/time -v` (not aggregate
process-tree memory). Large-workload claims refer to the exact candidate source
commit `9ed6a21848f80e3063ed624b396aee2b555eeea1` and Linux binary SHA-256
`5d3a50d27df92b9b3799cb822b88e4697f49922d4ec932d93f5af16e7f22e4b0`.

### Museums Victoria agent (1,438,217 pages)

| Metric | v4.18.0 | v4.19.0 final | Change |
| --- | ---: | ---: | ---: |
| Full build | 541.37 s | **373.13 s** | -31.1% |
| Full-build peak RSS | 1,441,164 kB (~1407 MiB) | **885,608 kB (~865 MiB)** | -38.6% |
| Warm no-op (3-run median) | 7.55 s | **4.89 s** | -35.2% |
| No-op peak RSS | 490,184 kB (~479 MiB) | **403,172 kB (~394 MiB)** | -17.8% |
| Single-page rebuild (median) | 9.15 s | **5.95 s** | -35.0% |
| Ten-page rebuild (median) | — | **5.92 s** | — |
| Single/ten rebuild peak RSS | ~598 MB single | **512 MB** | -14.4% single |
| Derived `.nift` metadata | ~5.9 GiB / ~1.44M files | **396.6 MB / 8 files** | -93% bytes |
| Output tree | 5,202,829,331 B | 5,202,829,331 B | unchanged |

Additional final scenarios (Museums Victoria agent): template change full
rebuild 367.82 s / 1,159,540 kB; partial dirty rebuilds (mtime-touched context
dependencies) 0.1% 6.41 s, 1% 10.10 s, 10% 47.98 s, 50% 192.13 s, 100% 381.66 s
(peak RSS 512/517/566/855/1326 MB); add page with content root already present
18.66 s (build only; `nift track` separate), delete page 10.76 s. Adding a page
to a project whose optional content root was absent caused the conservative
content-root appearance transition to rebuild all pages once (395.15 s); this is
reported as a known one-time cost and safety choice.

Against the previous campaign's aspirational targets: full-build RSS target
<1100 MiB and stretch <900 MiB are met; full-build time <300 s and no-op
<3 s/<1 s are not met (warm no-op 4.89 s); MV no-op RSS target <350 MiB is not
met (394 MiB), stretch <250 MiB not met. Single update <5 s target was missed by
about 0.95 s.

### Art Institute of Chicago faithful (166,512 pages)

| Metric | v4.18.0 | v4.19.0 final | Change |
| --- | ---: | ---: | ---: |
| Full build | 177.51 s | **148.94 s** | -16.1% |
| Full-build peak RSS | 464,412 kB (~454 MiB) | **312,892 kB (~306 MiB)** | -32.6% |
| Warm no-op (3-run median) | 1.93 s | **1.63 s** | -15.5% |
| No-op peak RSS | 152,612 kB (~149 MiB) | **156,312 kB (~153 MiB)** | **+2.4%** |
| Single-page atomic edit (median) | 2.80 s | **2.76 s** | -1.4% |
| Ten-page atomic edit (median) | 2.64 s | **2.56 s** | -3.0% |
| Single/ten RSS | 236,172/236,304 kB | **224,920/224,844 kB** | -4.8% |
| Derived `.nift` metadata | 505,249,398 B / 166,520 files | **108,607,086 B / 9 files** | -78.5% bytes |
| Public output | 2,979,048,537 B | 2,979,048,537 B | unchanged (before later edit scenarios) |

Artic candidate partial dirty builds: 0.1% 2.73 s, 1% 3.66 s, 10% 14.25 s,
50% 66.80 s, 100% 141.85 s; peak RSS 225/226/237/326/476 MB. Interrupted-build
recovery (SIGKILL at `page-info` then plain `nift build`): crash signalled at
5.66 s (exit signal 9), automatic recovery completed in 132.13 s / 483,716 kB
RSS and rebuilt all pages. The prior campaign's 8.7% Artic no-op RSS regression
is reduced to **+2.4%**; single/ten RSS is now lower than v4.18.0.

### Synthetic website generation (exact final Linux binary)

| Scale | Metric | v4.18.0 | v4.19.0 final | Change |
| --- | --- | ---: | ---: | ---: |
| 1M | Full build | 266.34 s | **157.23 s** | -41.0% |
| 1M | Full-build peak RSS | 886,532 kB (~866 MiB) | **537,808 kB (~525 MiB)** | -39.3% |
| 1M | Warm no-op (median) | 4.90 s | **3.03 s** | -38.2% |
| 1M | No-op RSS | 309,816 kB (~303 MiB) | **249,756 kB (~244 MiB)** | -19.4% |
| 1M | Single rebuild (median) | 6.27 s | **4.17 s** | -33.5% |
| 1M | Single RSS | 382,796 kB | **320,800 kB** | -16.2% |
| 2M | Full build | 569.77 s | **361.66 s** | -36.5% |
| 2M | Full-build peak RSS | 1,760,684 kB (~1719 MiB) | **1,065,784 kB (~1041 MiB)** | -39.5% |
| 2M | Warm no-op (median) | 11.43 s | **6.10 s** | -46.6% |
| 2M | No-op RSS | 611,208 kB (~597 MiB) | **490,724 kB (~479 MiB)** | -19.7% |
| 2M | Single rebuild (median) | 12.82 s | **8.23 s** | -35.8% |
| 2M | Single RSS | 707,148 kB | **586,572 kB** | -17.1% |
| 3M | Full build | 875.43 s | **550.20 s** | -37.1% |
| 3M | Full-build peak RSS | 2,642,356 kB (~2580 MiB) | **1,602,572 kB (~1565 MiB)** | -39.4% |
| 3M | Warm no-op (median) | 60.17 s | **9.47 s** | -84.3% |
| 3M | No-op RSS | 912,728 kB (~891 MiB) | **730,756 kB (~714 MiB)** | -19.9% |
| 3M | Single rebuild (median) | 68.60 s | **12.92 s** | -81.2% |
| 3M | Single RSS | 1,055,524 kB (~1031 MiB) | **874,044 kB (~853 MiB)** | -17.2% |

Synthetic 2M full-build time missed the aspirational <360 s target by 1.66 s
(0.5%) but met the RSS <1400 MiB and <1050 MiB stretch targets. 1M met its
<180 s full-build time target; 1M full RSS <700 MiB target was met and <500 MiB
stretch missed by ~25 MiB. 3M full build fell 37.1% in time and 39.4% in RSS;
no-op and single rebuilds fell 84.3% and 81.2% respectively. The 3M metadata
directory was 687,001,251 B in 8 files (baseline 2,793,000,741 B in 3,000,007
files) with 3,000,000 public output files on both binaries. In a separate
3M warm no-op under a cgroup v2 scope, `memory.peak` was 1,113,182,208 B
including page cache; the per-process `/usr/bin/time -v` RSS above is the
headline memory figure and aggregate/page-cache memory is not interchangeable.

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
