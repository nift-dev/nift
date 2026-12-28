# Nift v4.24.0 — portability, targeted-scaling and safe-cancellation maintenance release

Nift v4.24.0 is a focused portability and maintenance release incorporating an
external contribution from **Mamadou Babaei
([@NuLL3rr0r](https://github.com/NuLL3rr0r))** via
[PR #7](https://github.com/nift-dev/nift/pull/7). It restores the ability to
build Nift on 32-bit architectures while keeping 64-bit behaviour unchanged.
There are no new language features, public template changes, performance
optimisation campaigns or changes to the legacy/VM defaults.

## Highlights

- Fixed compilation on 32-bit architectures by making the Runtime 2.0
  result-size limit architecture-aware. The existing `std::size_t{1} << 62`
  constant is valid on 64-bit (2^62 bytes) but has an invalid shift count on
  32-bit; it is now derived from `std::numeric_limits<std::size_t>::digits`,
  giving **2^62 bytes on 64-bit** and **2^30 bytes (1 GiB) on 32-bit**. The
  constant remains an upper-bound allocation guard, not a guarantee that an
  allocation succeeds. Thanks to [@NuLL3rr0r](https://github.com/NuLL3rr0r) for
  identifying the issue, providing the fix and verifying the build on i386
  ([#7](https://github.com/nift-dev/nift/pull/7)).
- Fixed a related width-dependent shift in the Runtime 2.0 heap-destruction
  resume state found during the independent portability audit. Child resume
  indexes are now assembled and disassembled through `std::uint64_t`, so
  32-bit builds no longer invoke shift counts >= 32 while 64-bit layout and
  behaviour are unchanged.
- **Fixed a v4.23 targeted-build performance regression.** The v4.23
  post-targeted sidecar refresh called `ensure_info_pack_loaded()` on a partial
  tracked model, which built the full page-cache by-name table and therefore
  performed O(total pages) work and allocated memory proportional to project
  size even for a one-page targeted build. v4.24 reads only the page-cache
  header identity needed for the sidecar and refreshes it without loading the
  page-cache database; ordinary targeted builds remain on the partial tracked
  path while the v4.23 authoritative fast path and delta/sidecar compatibility
  are preserved. Deterministic stats assertions, a tolerant 10k-vs-100k
  wall/RSS scaling guard, multi-target checks and negative controls were added
  to the permanent regression suite.
- **Added safe build cancellation and resumable recovery.** During an ordinary
  `nift build` (including `--all`, targeted builds and ordinary incremental
  builds), the first Ctrl-C/SIGINT/SIGTERM on POSIX or Ctrl-C/Ctrl-Break on
  Windows requests cooperative cancellation: Nift stops scheduling pages,
  finishes or safely abandons in-flight work, commits completed output and
  metadata, records unfinished pages as `pending` in `.nift/failed.json`,
  removes `.nift/.unfinished` and the build lock, and exits with status 130 or
  143. A plain `nift build` resumes only the remaining work; pending global
  work survives a subsequent targeted build. External commands are terminated
  and Nift sleep/template/script loops unwind promptly; a second signal or
  bounded grace fallback forces immediate termination and leaves
  `.nift/.unfinished` for conservative recovery. SIGKILL/OOM/power loss keep
  the existing conservative automatic `--repair` recovery. A permanent
  cancellation/recovery suite covers pause points before/during/after page
  output and metadata commits, sidecar boundaries, repeated cancellation,
  changed sources/templates/tracking, damaged lists, failed pages, hooks and
  external processes, targeted/global coordination and optional content.
  Controlled Linode runs recorded zero unnecessary rebuilds; at 100k pages
  cancellation exited in 283 ms and resumed in 5.3 s, and at 1M pages (50%
  point) signal-to-exit was 8.8 s with a 163 s resume. Recovery memory is
  bounded by streaming the overlay/fold and bounded fold shards (1M resume peak
  1.01 GiB vs 584 MiB for a full build; down from 1.59 GiB before the fold
  memory work); recovery remains heavier than an uninterrupted build and a
  direct 17.5M cancel/resume run was not performed.
- **Fixed the v4.23 full-build memory regression.** Controlled 100,000-page
  Linode measurements reproduced v4.23's RSS increase over v4.22
  (113,976 KiB vs 99,476 KiB); the optimized v4.24 candidate measured
  64,480 KiB, at 1,000,000 pages reduced peak RSS from 837,348 KiB to
  501,400 KiB (with merge peak 501,400 KiB after releasing worker caches), and
  at 5,000,000 pages reduced peak RSS from 5,281,352 KiB (5.04 GiB) to
  2,940,044 KiB (2.80 GiB), a 44.3% reduction.
  Root causes and fixes: an unconditional per-source DependencyStatus map in
  all incremental modes (now hybrid-only), retention of every unique page body
  in the build-wide shared source cache (now per-page), finalisation scanning
  every mapped page-cache record/unlinking non-existent `.info.json` files
  (now scans existing metadata files), and retaining worker read caches during
  metadata consolidation (now released and `malloc_trim`med before merge).
  A deterministic cache-accounting regression suite was added. Recovery/fold
  memory was subsequently tightened for cancellation resume (deferred overlay
  compaction, streaming validation and a two-pass streamed fold over the base
  and delta cache) so cancellation does not reintroduce large transient copies.
- Added a permanent GitHub Actions job, **32-bit i386 compile and smoke**, to
  the Test integrity guards workflow. It installs the i386 multilib toolchain,
  builds Nift for 32-bit, verifies the ELF class/machine, runs project
  lifecycle and incremental/targeted/hybrid builds, Runtime 2.0
  strings/bytes/scripting, legacy and VM templating, FFI, the native budget
  overflow/disabled-budget guards, and the Runtime 2.0 builtins suite.
- Made the native budget regression test width-independent (no hard-coded
  64-bit shift) and added an assertion pinning the architecture-aware result
  limit.

## Verification scope and compatibility

- The original compilation failure was reproduced on a genuine Debian i386
  (32-bit `getconf LONG_BIT=32`) rootfs. The contributor's fix and the follow-up
  width-safety change built cleanly into an ELF 32-bit Intel i386 executable.
- Independent i386 checks covered `nift version`/`about`, project init, full,
  incremental, targeted and hybrid builds, Runtime 2.0 strings/bytes/scripting,
  legacy and `vm`/`vm-strict` templating, bundled libffi FFI, the native budget
  guard (106 checks), `vm_builtins.py` (79 supported programs plus errors,
  refusals and budget stops), `vm_int_bounds.py` (2,682 programs) and
  `vm_subset.py` (98 supported + 48 refusal programs). Full logs and binary
  identity are retained in the release verification evidence.
- Existing 64-bit behaviour is unchanged: `std::size_t{1} << 62` still equals
  2^62, the heap-resume representation is unchanged on 64-bit, and the normal
  release certification/regression gates are exercised on the release
  candidate.
- **Only i386 Linux has been independently tested on 32-bit.** Other 32-bit
  architectures (for example ARM32 or big-endian targets) are not claimed as
  certified by this release; the CI job is a compile/smoke guard for the tested
  i386 multilib path.
- The affected targeted-build path was re-measured through 10,000,000 pages on
  the v4.24 Linode campaign: v4.24 restored ~9.6 ms / ~22 MiB targeted clean
  builds at 10M pages versus v4.23's 1729 ms / ~1.3 GiB, while 10M global
  no-op/status remained ~65–67 s / ~730 MiB. The broad v4.23.0 full-build
  benchmark/migration evidence remains the reference for unrelated execution
  paths. See `docs/evidence/release-4.24.0/targeted/benchmark.md` for raw
  measurements.

## Packaging, documentation and distribution

- Version metadata, release notes, README, handover guidance and the public
  website changelog/installation references are updated for v4.24.0.
- GitHub release archives and checksums, the public installer, Homebrew formula
  validation and the manual Chocolatey submission follow the standard release
  procedure. Snap Store promotion remains maintainer-managed by Nick.
- The PR #7 merge preserves Mamadou Babaei's original commit
  (`af2e1e637efba08d54f0e1834124dec177f1b149`) and authorship in history.
