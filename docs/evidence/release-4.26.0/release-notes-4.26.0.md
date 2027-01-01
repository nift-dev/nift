# Nift v4.26.0 release notes

Nift v4.26.0 extends the v4.25 task runner into shared engineering
infrastructure for teams, polyglot monorepos, CI and concurrent coding agents,
while preserving website generation correctness, Runtime 2.0 and backwards
compatibility.

## Highlights

- Task-runner scalability and execution work: O(N) dependency deduplication and
  priority scheduling, large-graph planning/caching improvements, process launch
  fast path with fork-compatible failure semantics, streaming JSON/list
  operations and bounded filesystem/process overhead.
- Website generation filesystem correctness and performance: atomic output
  writes, stale-directory-safe directory-descriptor reads/stats under rename,
  replacement, deletion and races, JSON parsing/publication optimisations, and
  CERN-derived prepared-data verification with byte-identical output.
- Dependency intelligence: richer lockfile slices, workspace pruning, source
  boundary checks, script-based adapters, persistent file hashes and external
  manifests, observed/audit/strict dependency modes and cached toolchain probes.
- Distributed execution and remote caching: coordinator scheduling with
  capabilities/resources/priorities/critical paths/retries, isolated worker
  source workspaces, lease fencing/restart recovery, persistent HTTP/1.1
  connections and packed remote cache transfers.
- Developer workflows: `nift watch` with persistent services/restart policies
  and dynamic Linux inotify reconciliation, test discovery/splitting/JUnit and
  JSON aggregation, duration-aware sharding, `nift projects`/`graph`/`explain`,
  and an optional MCP stdio server.
- Release engineering: immutable release artifacts with pinned baseline build
  contracts, CPU ISA compatibility gates, exact-artifact black-box
  certification, candidate-bound evidence and independent-review eligibility
  checks, deterministic archives, fail-closed negative controls, and
  platform-specific ELF/PE/Mach-O provenance validation.

## Compatibility and limits

- Linux x86-64 release executables target baseline `x86-64` (glibc 2.38+).
- macOS x86-64/arm64 release targets require macOS 13.3 or newer.
- Windows x86-64 release executables are self-contained MinGW builds requiring
  Windows 10 or newer.
- Linux ARM64, FreeBSD and 32-bit platforms remain source-build compatibility
  gates; no release archives are distributed for them.
- Persistent services on Windows retain an explicit unsupported diagnostic
  boundary. Filesystem dependency auditing via `strace` is Linux-only; other
  platforms report the documented unsupported boundary.
- Package-channel provenance boundaries: Chocolatey embeds the certified
  Windows release archive; Homebrew is a patched source build and is not
  byte-identical to GitHub release binaries; Snap rebuilds from source.

Final exact-candidate checksums, workflow links, performance evidence,
independent reviews and outstanding infrastructure limitations are recorded in
the separate certified evidence location for this release, not modified into
the frozen release source tree after build.
