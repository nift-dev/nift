# v4.22 campaign evidence (in progress)

Branch `v4.22-campaign` from v4.21.0 (`adce4c27`). Experimental only; no release
or permanent replacement of existing hybrid semantics.

## Work completed

1. **CP24 preservation**: `cp24-archive.md`; durable branch/tag created.
2. **Experimental hybrid-exp mode** (`incremental-mode: "hybrid-exp"`):
   - per-dependency metadata stamps (mtime/ctime/size/device/inode) stored in a
     separate `hybrid-stamps` page-info field aligned with `dependencies`;
   - metadata match skips hashing;
   - metadata mismatch reconciles with content hash; equal hash refreshes
     metadata in place without regenerating output; different hash rebuilds;
   - existing modified/hash/hybrid modes and their metadata remain unchanged;
   - racy-window/metadata change handling documented in code; tests in
     `tests/hybrid_exp.py` (61 checks).
3. **Targeted tracking validation fast path**:
   - tracked-cache V5 header stores cache generation timestamp (reserved header
     bytes 76/92); source metadata fast path skips full tracked.json digest only
     when source stamp matches and the source is settled beyond a 2 s race
     window or a validated witness records a completed full-digest check;
   - any source metadata change (including timestamp-preserving content edits
     through ctime), unknown generation, witness mismatch, corrupt cache/index or
     forced `NIFT_TRACKED_FULL_VALIDATE=1` takes the full-digest path;
   - full-digest hash replaced with 4-lane 64-bit hash; pread buffers retained
     for low RSS;
   - targeted cache generation/witness is atomic/unique-temp; stale witness
     cannot authorise changed source; tests in `tests/v422_targeted_validation.py`
     (28 checks).
4. **Linode benchmarks**:
   - `hybrid-local.json`, `hybrid-remote.json` (Linode A/B, 10,000-page project,
     four modes; local and cross-machine preserved/new timestamps);
   - `targeted-results.txt` (Linode A, 100k and 1M-page projects with 543/578 MB
     tracked.json).

## Key measurements

- 1M-page targeted single: baseline ~40 ms / 11.6 MiB; candidate <10 ms
  (internal ~2.6-3.0 ms) / 7.5 MiB; full build unchanged (~59-61 s).
- Hybrid-exp local no-op on 10k pages: ~161 ms internal vs modified ~153 ms,
  hash ~381 ms, current hybrid ~385 ms.
- Cross-machine 10k relocation: hybrid-exp hashed 10,001 dependencies and
  refreshed 10,000 metadata files (~9.1 MB written) without rebuilding any page;
  subsequent no-op ~150 ms with 0 hashes/refreshes. Current hybrid with new
  timestamps rebuilt all 10,000 pages (~1.58 s initial); hash/hybrid no-op stayed
  ~0.4 s because they hash every dependency.
- Hybrid-exp metadata overhead measured ~137 bytes/page on 10k pages (16% over
  hybrid page-info); must be compacted/consolidated before acceptance.
- Existing hybrid is materially slower than hash in no-op (same hashing cost plus
  timestamp checks) and rebuilds on timestamp-only changes; no meaningful
  advantage over hash was measured locally.

## Pending

- Template lightweight-plan/CP24 performance comparison (Phase 4-6) not yet
  implemented; CP24 prototype preserved for a later bounded comparison.
- Global build_reasons_all / reverse dependency index / targeted add/delete /
  random-target RSS / reconciliation-class optimisation not yet implemented;
  findings and design constraints in the engineering report.
- Cross-platform certification, full regression suite, independent review and
  Linode teardown.

## Template lightweight plan increment (added after commit 09d149cc)

- Added a bounded thread-local cache for P0 syntax-only `@for` loop emission
  plans (`LoopEmissionPlan` operations), keyed by immutable body text; plans
  contain no page values, source views, bindings or observations.
- Local 1,000-page loop-template parity check against official v4.21.0:
  byte-identical output, 54.6 ms baseline vs 40.3 ms candidate (~26% faster on
  that local diagnostic; not an official Linode measurement).
- Test: `tests/v422_template_plan.py`.
- Full lightweight template AST plan and CP24 VM template comparison remain
  pending; this is an incremental proof of concept, not the completed template
  architecture.
