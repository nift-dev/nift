# Nift v4.20.0 — Corrective release: directory-cache correctness and portability

Nift v4.20.0 is a corrective and stabilisation release. It incorporates the
correctness, portability and certification fixes identified after the v4.19.0
release; it is not a new performance-optimisation or language-feature release.
All large-scale consolidated-metadata, memory and incremental improvements
shipped in v4.19.0 remain in place.

## Changes since v4.19.0

- **Directory file-descriptor cache correctness.** The POSIX thread-local
  parent-directory cache is tied to a process-wide generation bumped at project
  open/reset and embedded-engine render boundaries, so worker threads cannot
  retain fds from a replaced or reopened project directory. Cached open/stat
  operations fall back to the full path when a cached fd fails; an entry is
  invalidated only when the fallback succeeds, so ordinary missing-file probes
  do not repeatedly defeat the cache. Removed/recreated parents recover through
  the fallback, and renamed/replaced parents are observed at the next project
  lifecycle boundary or after a Nift-side directory move. Unsequenced directory
  replacement during an active build stream remains outside the build snapshot
  contract, as with mid-stream source edits.
- **C++17 portability.** `TrackedInfo::ensure_extras()` uses the standard
  `shared_ptr::use_count() != 1` copy-on-write check instead of the
  C++17-deprecated `shared_ptr::unique()`, preserving ownership semantics and
  passing the macOS Clang warnings-as-errors wall.
- **Certification calibration.** CP03 pins the intentional two no-op directory
  scans (`getdents=4`) observed on both the official v4.18.0 baseline and the
  v4.19/v4.20 code, with all other filesystem syscall pins unchanged.
- **Certification harness portability.** Async-memory tests pin their
  documented 8 MiB worker-stack assumption so Ubuntu 26.04's 16 MiB default
  stack does not bypass thread-exhaustion coverage; Runtime 2.0 semantics are
  unchanged.
- **Release-process guard.** The release workflow now requires a successful
  pre-release certification matrix for the exact intended commit before
  rehearsal/publish, and the release handover procedure documents the
  pre-release/release-only/external-store distinction.

## Compatibility and scope

Public language, template, filesystem, metadata-persistence, Runtime 2.0 and
C ABI contracts are unchanged from v4.19.0. v4.19 and v4.18 projects open and
convert as before. The historical v4.19 benchmark measurements remain the
published v4.19.0 measurements and are not re-collected or re-labelled for
v4.20.0.
