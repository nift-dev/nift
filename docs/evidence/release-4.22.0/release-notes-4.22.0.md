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
  consistent committed state. Read-side validation shares an existing lock
  read-only and creates it only when absent and writable, closing the
  first-access race while remaining usable on read-only trees.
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
  duplicate host effects. The VM is not enabled by default.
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

| Workload | v4.21.0 | v4.22.0 |
|---|---:|---:|
| 100k-page clean settled no-op | 221 ms | **181 ms** |
| 1M-page clean settled no-op | 2,094 ms | **1,438 ms** |
| 2M-page clean settled no-op | 4,403 ms | **2,989 ms** |
| 1M-page clean `status` | 3,179 ms | **1,494 ms** |
| 2M-page clean one dirty page | 7,211 ms | **5,587 ms** |
| 100k-page targeted rebuild median | 13.4 ms | **5.8 ms** |
| 2M-page targeted rebuild (sample) | 66 ms | **7 ms** |
| 7M-page untrack | 26.4 s | **67 ms** |
| 50k-page migration template matrix (VM vs legacy) | 6.5–10.4 s | **4.2–7.6 s** |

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
