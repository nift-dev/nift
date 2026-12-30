# Nift v4.25.0 release notes

Nift v4.25.0 expands Nift into a dependency-aware, cache-aware general-purpose
task runner while protecting the v4.24 website generator.

## Highlights

- **Structured tasks and dependency graphs:** command or native-script tasks,
  validation of unknown dependencies and cycles, shared-prerequisite
  deduplication, multiple roots (`nift run --roots ...`), parallel scheduling,
  worker limits, fail-fast/keep-going and CPU/memory scheduling estimates.
- **Deterministic incremental execution and content-addressed caching:**
  declared inputs/outputs, content fingerprints, fast local up-to-date skips,
  opt-in result caching, verified artifact manifests and content-addressed
  objects, executable mode/symlink/directory restoration, stale output removal,
  outputless task caching, corruption detection and safe fallback.
- **Multi-agent and CI foundations:** shared local caches across Git worktrees,
  repository/root-derived namespace isolation, explicit cross-project
  namespaces, per-key in-flight deduplication, failure propagation, cancellation
  while waiting and maintenance locks coordinating `cache status`, `verify`,
  `prune` and `clean`.
- **Observability and ergonomics:** parameterised tasks, JSON reports, stable
  status/reason codes, `--dry-run`, `--explain`, `nift tasks [--graph]`,
  task-only projects via `nift init --tasks`, and opt-in cache log retention.
- **Isolation from website builds:** ordinary `nift build`/incremental/targeted
  builds do not initialise task scheduling/cache infrastructure, inspect task
  caches or perform task-specific filesystem work (confirmed by paired syscall
  audit: identical 82 file syscalls, zero task-cache/state references).
- **Regression protection:** `make test-v425-task-runner` runs the 718-check
  Linux task suite plus a 95-check portable cross-platform suite on Linux,
  macOS, Windows and FreeBSD CI; existing v4.24 cancellation, recovery, memory,
  targeted, pagination, incremental, template VM and large-site scaling suites
  are also exercised. Independent review findings (input-change races,
  directory/mode fingerprints, toolchain capture overflow, strict manifests,
  prune scope/cancellation, concurrent symlink restore, cancellation during
  snapshot/restore, legacy signal escalation, multi-root CLI compatibility and
  automatic-prune semantics) were reproduced, fixed and covered by regression
  tests.

## Explicitly deferred / limitations

- Remote/distributed caching and distributed execution are deferred. The local
  cache store is versioned (`v1/`) for a future backend.
- CPU/memory resource declarations are scheduling estimates only; no OS memory
  limit enforcement or cross-invocation coordination.
- Task watch mode, JSON-generated dynamic graphs and critical-path scheduling
  are not implemented; use native scripts and `nift build --auto`.
- Formal binary/benchmark evidence covers Linux x86_64 and Linux i386 (32-bit
  build, 24-check website smoke, 718-check task suite and 95-check portable
  cross-platform suite). Native CI additionally builds and runs the portable
  task suite on Linux, macOS, Windows (MSYS2/MinGW) and FreeBSD, and runs the
  website/process/init checkpoint cross-platform matrix.
- Independent architecture, cache-security and website-regression reviews were
  completed on the checkpoint candidate; confirmed defects were fixed and
  regression-covered. Final release approval and publication remain a human
  release-manager action.

See [benchmark.md](benchmark.md) for methodology and evidence summaries and
[docs/TASKS.md](../../../TASKS.md) for user documentation.
