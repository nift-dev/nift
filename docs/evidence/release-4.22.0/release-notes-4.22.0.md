# Nift v4.22.0 — Faster tracking, metadata validation and opt-in template VM

Nift v4.22.0 improves large-project incremental builds and tracking workflows,
hardens derived-cache validation and adds an opt-in Runtime 2.0 bytecode
template renderer. Public language, template, filesystem and C ABI contracts
are unchanged. The legacy template renderer remains the default.

## Changes since v4.21.0

- **Transactional indexed tracking and batch operations.** Tracking mutations
  use an indexed metadata cache, a bounded checksummed overlay and a
  recoverable transaction log. `nift track --batch <manifest|->` accepts `add`
  (`track`) and `ensure` additions plus `remove` (`untrack`) operations with
  atomic validation of names, aliases, prerequisites and template paths, then
  rewrites the compact registry once. Interrupted mutations recover to a
  consistent committed state. Read-side and writer coordination uses a shared
  or exclusive advisory lock on the existing `.nift` directory itself, creating
  no lock file (zero-mutation status remains clean) and closing the first-access
  race on writable and read-only trees alike.
- **V6 tracked metadata cache and validation witnesses.** V6 caches use a fast
  four-lane checksum and chunked full-source digest, sorted name-hash/index
  blocks with covering block checksums, bounded `pread` lookups and a cached
  source-validation witness guarded by stamps, ctime, cache generation and a
  race window. `NIFT_TRACKED_FULL_VALIDATE=1` forces the full-digest path.
  Genuine v4.21 V5 caches are still accepted through their legacy checksum and
  digest and upgrade once to V6; v4.20 V2 upgrade remains supported.
- **Page-cache validation and delta preservation.** Page-cache validation uses
  a stat-bound `NIFTPCVAL2` witness; structural scans are skipped only when the
  witness matches. Dirty global incremental builds append a checksummed delta
  instead of rewriting the base cache, preserving the witness. Cache payloads
  are checksummed while streaming to disk instead of rereading the complete
  file. Dependency-status cache keys use a faster hash, and page minification
  configuration is resolved once per build.
- **Opt-in Runtime 2.0 template VM.** `NIFT_VM_TEMPLATES=1|require|fallback`
  enables compiled bytecode template execution with shared template caching,
  lazy `@path` and conditional `@input` resolution, full result snapshot
  restore on legacy fallback, loop-binding shadow refusal, template-variable
  rollback on failed compilation and thread-owned cache storage with no TLS
  destructor registration. Simultaneous changes/fallback contexts remain
  conservative; fallback after VM execution has begun is refused to avoid
  duplicate host effects (including for selected deferred `@input`/`@content`
  children). The VM is not enabled by default.
- **Experimental `hybrid-exp` mode.** `incremental-mode: "hybrid-exp"` stores
  compact per-dependency metadata fingerprints and reuses equal content hashes
  to reconcile metadata without rebuilding output. Existing modified, hash and
  hybrid modes are unchanged. `hybrid-exp` remains opt-in and experimental.
- **Template emission plans and metadata hot paths.** Cached loop/template
  emission plans and shared value/content helpers reduce repeat work; template
  cache lookups use string views; tracked file saves stream compact JSON;
  metadata validation distinguishes metadata-only fast paths from full digest
  checks and records when a full validation completes.

## Measured impact

Representative candidate measurements (exact final-candidate Linode results and
raw files are recorded under `docs/evidence/v422-campaign/` and
`docs/evidence/release-4.22.0/`):

| Workload (final Linode candidate) | v4.21.0 | v4.22.0 |
|---|---:|---:|
| 100k-page clean settled no-op | 230 ms | **154 ms** |
| 100k-page clean `status` | 247 ms | **154 ms** |
| 100k-page single dirty page | 382 ms | **245 ms** |
| 100k-page targeted rebuild | 14 ms | **6 ms** |
| 1M-page clean settled no-op | 2,451 ms | **1,434 ms** |
| 1M-page clean `status` | 2,443 ms | **1,586 ms** |
| 1M-page single dirty page | 4,099 ms | **3,107 ms** |
| 1M-page ten dirty pages | 4,230 ms | **2,846 ms** |
| 1M-page targeted rebuild | 50 ms | **9 ms** |
| 2M-page full build (single paired sample) | 533.6 s | 513.5 s |
| 2M-page first incremental (0 rebuilt) | 13.8 s | **10.5 s** |
| 2M-page settled no-op (after 30 s) | 5.57 s | **3.25 s** |

Earlier clean 1M-page measurements in the campaign log showed 2.09 s → 1.44 s
settled no-op and 3.18 s → 1.49 s status; the final node run above is the
release evidence. Final 1M full-build single samples were noisy (238.9 s base
vs 269.5 s candidate), while controlled round-5 runs were at parity (225.2 s vs
230.5 s); the table therefore reports incremental no-op/dirty/status results.
The 7M-page untrack result in campaign evidence was 26.4 s → 67 ms.

The opt-in VM rendered all six 50,000-page representative migration templates
(NHM, Smithsonian and Museums Victoria faithful/agent variants) byte-identically
with 100% admission. Small sites can be slower under VM compilation overhead, so
the default remains the legacy renderer.

## Compatibility and limits

- The v4.22 campaign changes local build metadata and tracking implementation,
  not generated output, project source, template syntax or C ABI. Upgrade from
  v4.21 requires no project changes: V5 caches are read through the legacy
  checksum and upgraded to V6; downgrade to v4.21 rejects V6 and rebuilds
  derived metadata from source.
- `NIFT_VM_TEMPLATES` is opt-in. `hybrid-exp` is experimental; neither replaces
  existing defaults.
- Full source-digest validation and page-cache witnesses preserve race-window
  and corruption detection. Forced full validation is available through
  `NIFT_TRACKED_FULL_VALIDATE=1`.
- Derived `.nift/public` caches and `.nift/tracked.json` remain reconstructable
  local state; `nift build --all` or `--repair` rebuilds derived metadata from
  source.
