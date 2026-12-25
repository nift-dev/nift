# v4.22 engineering campaign — second implementation round (in progress)

Worktree: `/home/nick/Repositories/nift/v422-work/nift`, branch `v4.22-campaign`.
Baseline released v4.21.0 (`adce4c27`); previous evidence HEAD `e1fe3bb7`.

## Committed checkpoints

| Commit | Scope |
|---|---|
| `1b2bfb3a` | Runtime 2.0 opt-in bytecode template prototype (`NIFT_VM_TEMPLATES=1|require`), CP24 graph/admission/runtime integration, VM template tests and skip inventory. |
| `fd41f42a` | Global status/no-op hot path optimisation: fast internal dependency-cache hash, pointer alias verification, per-open `NIFT_FS_ROOT` capture, single-pass path validation, fast internal directory-cache hash, exact-output 8-byte FNV unroll. |
| `428b6d59` | Reuse observed-path status via interned-path pointer aliases while verifying content on every alias hit. |
| `04a2ac2d` | Per-record generic metadata/hook hash flag for new page-cache records; legacy FNV records remain readable and validated with the old algorithm. |
| `dec38cea` | Generic sequence fingerprint in new page-cache headers with header bit; legacy caches retain old sequence validation; append updates preserve the bit. |

## Local profiling evidence (synthetic NHM-shaped fixture)

Fixture: `/home/nick/Repositories/nift/v422-work/tmp/nhm5k` (5,000 tracked pages,
`NIFT_INFO_PACK_THRESHOLD=1000`), NHM-shaped nested output paths, shared
templates/partials, absent probes and one shared requirement. Measurements are
local shared-host observations, not Linode certification.

- Callgrind Ir, global `nift build` no-op/status: `82,182,955` baseline
  (pre-round HEAD) → `55,176,579` after pointer/path/dir-cache/observed
  optimisations → `49,786,517` after generic per-record and sequence hashing
  on a freshly rewritten page cache (`-39.4%` instructions).
- Warm wall observations (`nift status`, 27 samples after 3 warmups):
  baseline ~19.1 ms → ~10.2 ms median after generic cache rebuild; no-op
  `nift build` ~11.3 ms median (previously measured ~12.9 ms before generic
  hashing; `build --all` is forced full rebuild, not a no-op).
- Remaining local hotspots in the latest profile include
  `compact_hash_bytes_fast` (~3.68M Ir), `find_or_remember` (~2.98M),
  dependency-status lookup/path work, and whole-payload page-cache checksum
  verification (~1.8M for 1.4 MB cache payload, scaling with project size).

## Validation run for this round

Passed locally: `tests/v419_consolidated_metadata.py` (153 checks),
`tests/v421_targeted_modes.py` (57), `tests/v421_targeted_scaling.py` (61),
`tests/v422_targeted_validation.py` (39), `tests/v422_tracking_registry.py`
(9), `tests/v422_template_vm.py` (67), `tests/hybrid_exp.py` (67),
`tests/v421_portability.py` (30), `tests/runtime2/cp03_restricted.py`
(restricted policy probes). Existing legacy page-cache records and generic
records were both exercised during the transition.

Not yet certified: post-change ASan/UBSan run, Clang warning gate
(`make test-warnings` timed out at 300 s locally), complete test suite,
cross-platform CI, independent review, new Linode full-scale runs.

## Open engineering tasks

1. Reduce whole-payload cache validation and remaining dependency traversal
   cost at 3M–7.2M scale (measure on Linode before changing cache durability
   contracts); evaluate parallel checksum validation only with bounded RSS.
2. Hybrid reconciliation write amplification: metadata refresh still rewrites
   many per-page info files; implement/benchmark consolidated or overlay
   metadata without weakening recovery checks.
3. Transactional tracking add/delete: avoid full registry load/rewrite for
   single changes while preserving external `tracked.json` stamp/digest
   validation and interrupted-transaction recovery.
4. Realistic bytecode template admission: support `page.*` metadata inside
   compound expressions and observation-order-safe composition with
   `inject`/placeholders; currently these refuse conservatively. Retain
   tiny-template overhead optimisation and benchmark against legacy +
   lightweight plans.
5. Run ASan/UBSan and targeted regressions for the new VM and cache paths;
   profile cold random-target and hybrid-refresh regressions with enough
   repetitions.
6. Provision a new Linode (previous campaign instance deleted) using the
   existing harness pattern after updating its state handling; run real NHM
   7.2M and other available migrations, then update evidence before cleanup.

## Third-round initial checkpoint: tracking mutation overlay

Implemented an initial transactional-style tracked-registry overlay for large
projects with a valid V5 tracked cache:

- `track`/`untrack`/automation add/remove now record mutations; `save_tracking()`
  patches the existing `tracked.json` in place (append for additions, blanking
  spans for deletions) and writes `.nift/public/tracked-overlay.bin` instead of
  rewriting the full registry.
- Full loads read the unchanged base tracked cache and replay bounded overlay
  operations, avoiding full JSON parsing and full cache invalidation after
  add/delete mutations.
- Fallback to the existing full save remains for unsupported metadata,
  `cp`/`mv`, watch mutations, missing/invalid cache, mixed add+delete batches,
  or non-POSIX platforms.
- Manual 200k tracked-entry local check (no content files): `nift track` ~652 ms,
  `nift untrack` ~342 ms, overlay present and JSON valid. Full registry loading
  and output-path conflict scans still materialise the current tracked vector;
  deletion locates the JSON span by streaming scan; no crash WAL/compaction or
  targeted-overlay integration yet. These are the next required steps before
  claiming orders-of-magnitude additions/deletions.

## Completed transactional tracking overlay checkpoint (third-round continuation)

Replaced the initial in-place-only prototype with a bounded indexed overlay:

- Base V5 tracked cache remains immutable; `.nift/public/tracking-index.bin`
  stores checkpointed JSON object offsets (one per 64 entries) validated against
  the cache identity; no full JSON scan is needed to locate a deletion span.
- Overlay v2 stores add/remove operation sequence with JSON spans and indexed
  in-memory state; full loads replay base cache + ops, targeted loads read only
  requested base records by V5 index plus overlay maps, without materialising
  the base registry.
- Content/output path conflict checks for cacheable projects use indexed
  identity/alias lookups (`/`/`index`, trailing-slash aliases) instead of a
  global path scan; unsupported overrides fall back to the full path.
- Lightweight `track`, `untrack`/`rm`/`del`, `cp` and `mv` paths use config +
  indexed lookup/conflict/mutation without loading all tracked entries; CLI
  falls back to the full path for unsupported shapes/projects. Embedded
  automation scripts also use lightweight open for track/untrack and
  materialise full state lazily for build/status/tracked-list operations.
- Mixed add/remove batches (including move), adjacent and trailing deletions,
  and bounded overlay growth are supported. Overlay ops default cap 2048 /
  4 MiB (env-tunable for tests) trigger canonical compaction through atomic
  JSON replacement and derived-cache retirement.
- Transactions now use an exclusive/shared `.nift/tracking.lock`, a backup WAL
  (`.nift/public/tracking-wal.bin`) before JSON mutation, atomic overlay
  publication, and startup recovery that rolls back partial JSON patches or
  accepts a fully committed overlay. Crash points tested after WAL, JSON and
  overlay stages for both add and delete.

Local 200,000-entry synthetic registry (no page outputs):
- `nift track` ~2-28 ms warm; `nift untrack` ~2-20 ms warm (previous prototype
  ~652/342 ms at same scale); base tracked cache file mtime unchanged through
  overlay mutations; overlay survives subsequent status/targeted builds.
- Large-scale multi-million/real migration benchmarking, Windows native
  fast-path implementation (correctness fallback remains), and full-suite
  certification are still outstanding.

## Hybrid-exp reconciliation overlay checkpoint

Hybrid-exp metadata-only refreshes now persist compact dependency stamps to a
consolidated append-only `.nift/public/hybrid-refresh.bin` overlay instead of
rewriting every page-info file:

- Records are keyed by tracked name and bound to the current page-info file
  identity (size/mtime/ctime), so a real page rebuild or external metadata
  change invalidates stale overlay entries safely; original page-info files
  remain immutable.
- Refreshes are buffered per process and appended/flushed at stats/destruction;
  append logs compact atomically to one latest record per page name when the
  configured bound is reached (`NIFT_HYBRID_OVERLAY_MAX_BYTES`, default 4 MiB).
- Legacy non-compact stamp metadata follows the existing one-time page-info
  rewrite upgrade path; compact refreshes use the overlay.
- 10,000-page local touch-identical measurement: 10,000 metadata refreshes wrote
  1,028,890 overlay bytes (vs 7.6 MB page-info rewrite baseline, ~86.5% less);
  0 page-info files rewritten; subsequent no-op performed 0 dependency hashes and
  0 metadata refreshes. `tests/hybrid_exp.py` extended to 70 checks (immutable
  page-info files, compact bytes, overlay presence).

## Bytecode template compound metadata expressions

Added `TemplateBindingValue` and template-lowered metadata variables so
`page.name`, `page.title`, `page.path` and `page.output_path` work inside
compound expressions, `@if(...)` conditions and `@for(...)` collections while
preserving template source length/origin mapping. Whole-slot metadata bindings
remain direct output slots. Scope: compound metadata expressions; host-observing
`inject`/insertion composition ordering remains refused conservatively and is
still outstanding. `tests/v422_template_vm.py` now 72 checks; CP24 website
adapter still passes 71 process cases; template emission 20 checks.

## Local 1,000,000-entry tracking mutation check

Synthetic 1M tracked entry registry (67.8 MB JSON, 50.9 MB V5 cache, no content
files): initial status/cache build ~3.44 s; lightweight `nift track` warm
4.5-84.7 ms; `nift untrack` 3.9-5.7 ms; base tracked cache mtime unchanged and
overlay 0.3 KB after mixed operations. Full overlay status survival for that
synthetic fixture falls back when the base sidecar-cache file is absent
(status-only fixture never flushes it); real built projects with sidecar cache
preserve overlay. Linode/real-migration provenance benchmarks remain pending.
