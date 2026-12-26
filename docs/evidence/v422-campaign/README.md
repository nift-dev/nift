# v4.22 campaign evidence

Final release-candidate verification, exact-commit hosted runs, final Linode
measurements and independent reviews are consolidated in
`docs/evidence/release-4.22.0/`. The round/checkpoint records below are retained
as the engineering campaign log.

Branch `v4.22-campaign` from v4.21.0 (`adce4c27`). Experimental only; no release
or permanent replacement of existing hybrid semantics.

Latest checkpoint: `round5-status.md` and `round5/` (clean 10k-2M global
incremental scaling, first-pass overhead isolation, 7M post-mutation status,
complete NHM add/edit/delete workflows, sustained mixed sequences, and
representative migration-template VM certification).
Previous: `round4-status.md` and `linode-round4/` (batch tracking interface +
migration script integration, real NHM template Runtime 2.0 admission,
controlled 1M full-build triage, and two-Linode hybrid-exp transfer evidence).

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

---

# v4.22 campaign continuation (2026-12-26)

Branch `v4.22-campaign`, continued from `da463916`. No release or merge.

## Implemented and verified checkpoints

| Commit | Change |
|---|---|
| `135aca87` | Fix tracked-cache V5 payload checksum mismatch (streaming 4-lane hasher); add cache-inode reuse regression. Previously every full open rejected and rewrote its own cache. |
| `6d9af595` | Compact hybrid-exp dependency fingerprints (96-bit base64url): overhead 137 -> 39 B/page (1 dep) / 56 B (2 deps); legacy stamps reconcile by hash without rebuild. |
| `defe5811` | Reject mixed tracked state on concurrent source modification (source stamp stable across full and targeted validation). |
| `f9c18c24` | Whole-template compiled emission plan (literals, simple `$[path]`, `@content`) cached per thread with canonical fallback; shared value/content helpers. |
| `54d903f4` | Initial bounded random-access mmap page release (later superseded by `65f189c0`). |
| `cd5f31c5`/`3f0113ba` | Streaming compact `save_tracking`: 200k-page track mutation 1.09 s / 215 MiB -> 0.68 s / 74 MiB; tracked.json 21.6 -> 14.8 MB. |
| `d553539e` | V5 full cache loader validates source with fast full-content digest instead of bytewise streaming hash (still full-content validation). |
| `be0f3c12` | Regression test: full-open digest detects same-size timestamp-preserving source edits. |
| `65f189c0` | Replace mmap random access with bounded `pread` lookups + verified-block cache. |
| `728a984d` | Cache rejected template-plan decisions with sampled bucket key + exact source comparison. |
| `906eed93` | Register v4.22 Windows skip phrases for the certification guard. |

New/expanded tests: `tests/v422_template_emission.py` (20 checks),
`tests/v422_tracking_registry.py` (9), `tests/v422_targeted_validation.py`
(39), `tests/v422_template_plan.py`, `tests/hybrid_exp.py` (67). GCC and
Clang warning gates pass. ASan/UBSan/LSan pass new and affected suites
(template emission, tracking registry, targeted validation, hybrid-exp,
v421 targeted scaling, v410 build pipeline).

## Linode official results

Full raw JSON, harnesses and teardown record are in
`docs/evidence/v422-campaign/linode-20261226/`. Key paired results:

- 1M synthetic: single targeted 8.95 ms / 8.1 MiB vs 19.08 ms / 11.5 MiB
  (v4.21); 10 targets 11.6 vs 23.1 ms; 100 targets 37.3 vs 47.7 ms; random
  1,000 parity time with RSS 8.75 vs 52.9 MiB; status -11%; noop -16%.
- 3M synthetic: single targeted 8.88 ms / 8.0 MiB vs 36.95 ms / 11.4 MiB;
  10 targets 11.95 vs 38.56 ms; 100 targets 43.67 vs 58.33 ms; random 1,000
  warm rerun parity (262.4 vs 261.2 ms) with RSS 10.1 vs 120.5 MiB; status
  -13.6%; noop -15.2%; full build ~neutral/slightly faster.
- 50k NHM-shaped agent project: targeted single 9.62 vs 17.17 ms; genuine
  per-page JSON edit targeted 11.41 vs 17.28 ms; full build parity.
- Template plans (1,500-page full builds): static -20.5%, simple paths
  -13.3%, loop plan -6.2% vs v4.21.
- Hybrid-exp matrix (10k): compact metadata +39 B/page (1 dep); hash/hybrid
  metadata unchanged. Metadata-only refresh still rewrites full page-info
  files (7.6 MB per 10k-page touch) and remains an open write-amplification
  item.

## Rejected / corrected approaches

- Mmap + `MADV_DONTNEED` page release regressed random-target time (1M:
  335 vs 227 ms) and was replaced by bounded `pread` (parity time, -92% RSS
  at 3M).
- Re-scanning rejected templates on every page regressed NHM-shaped full
  build by 8.2%; negative plan caching restored parity.

## Remaining work and limits

- Runtime 2.0 CP24 bytecode template execution was not integrated or
  benchmarked against legacy in this session; lightweight plans are retained
  provisionally and the CP24 archive remains preserved. Legacy renderer is
  not removed.
- Hybrid-exp remains experimental metadata-based detection; no claim of
  equivalence to unconditional content hashing. Shared-dependency
  deduplication and consolidated/overlay metadata to eliminate page-info
  write amplification are not implemented.
- Reverse dependency indexing was assessed but not introduced: global
  incremental builds still validate every potentially output-affecting
  dependency (correctness-preserving), and no measured workload justified a
  new persistent index with deletion/rename/dynamic-dependency coverage.
- `tracked.json` mutations still load and rewrite the full registry and
  invalidate the full cache; targeted additions/deletions only gained the
  streaming compact serializer.
- The full local `make test` run reached the long Runtime 2 suite after 40
  minutes and was terminated by the session timeout; all executed suites were
  green after the skip-phrase fix, but this is not a completed full-suite
  certification. Cross-platform CI, independent review and release remain
  outstanding.

## Second implementation round (superseding status)

The CP24 bytecode-template prototype was integrated opt-in at `1b2bfb3a`;
see `round2-status.md` for the first three commits and Phase 2 global
validation optimisations. The historical sections above describe the
previous round only. Current limits: realistic compound `page.*` expressions
and insertion/`inject` composition remain refused conservatively; no new
Linode full-scale or complete certification run has been performed yet.

---

# Final implementation and validation round (2026-12-26)

See `round3-status.md` for the current progress register and commit list, and
`linode-round3/README.md` for isolated Linode measurements (tracking up to
10M entries, global incremental 100k/1M, hybrid-exp 10k/100k, template
renderer comparison 50k), raw JSON, harnesses and deleted-instance
infrastructure record. Headline changes: transactional tracking overlay
correctness/durability and indexed compaction, hybrid stamp-table v2 with
shared dependency dedup, lexical template insertion composition (`inject` +
`@content`) and experimental fallback mode, page-cache validation witness,
bounded header reads, lazy script-host loading and global no-op hot-path
improvements. GCC/Clang warning gates and selected ASan/UBSan suites pass;
full regression, cross-platform CI, real-corpus migration validation and
independent reviews remain outstanding. No merge, tag or release has been
performed.
