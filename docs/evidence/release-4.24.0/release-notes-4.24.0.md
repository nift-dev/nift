# Nift v4.24.0 — 32-bit build portability maintenance release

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
- No multi-million-page benchmark campaign was rerun; the v4.23.0 benchmark
  and migration evidence remains the reference for those execution paths.

## Packaging, documentation and distribution

- Version metadata, release notes, README, handover guidance and the public
  website changelog/installation references are updated for v4.24.0.
- GitHub release archives and checksums, the public installer, Homebrew formula
  validation and the manual Chocolatey submission follow the standard release
  procedure. Snap Store promotion remains maintainer-managed by Nick.
- The PR #7 merge preserves Mamadou Babaei's original commit
  (`af2e1e637efba08d54f0e1834124dec177f1b149`) and authorship in history.
