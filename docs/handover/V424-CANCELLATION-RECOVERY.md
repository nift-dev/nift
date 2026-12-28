# v4.24 safe build cancellation and resumable recovery

## Why

An interrupted full build on a Smithsonian-scale project (~17.5 million pages)
previously left `.nift/.unfinished`; the next targeted build then automatically
ran a whole-project repair and could repeat nearly 80 minutes of work. v4.24
adds a focused reliability improvement for Ctrl-C/SIGINT/SIGTERM (and Windows
Ctrl-C/Ctrl-Break): ordinary `nift build` can resume outstanding work without a
special command, while truly unexpected termination keeps the conservative
full-repair fallback.

## Existing mechanisms extended

- `ProjectOwnership` (`.nift/.unfinished` + OS lock): still acquired before the
  first derived mutation and removed only after Nift confirms consistent state.
  Graceful cancellation exits through the normal epoch finish after committing
  completed pages and saving pending entries. Repair cancellation keeps the
  marker conservatively.
- `.nift/failed.json` (D-020): extended with an optional `"pending"` array.
  Existing `{"failed": [...]}` files remain valid. Failed pages and pending
  pages are merged, pruned on untrack/rm/mv, and rebuild with distinct reasons
  (`previous build of this page failed` vs `previous build was interrupted
  before this page completed`). Targeted builds merge disk state and therefore
  preserve unrelated pending global work.
- Atomic output/page-metadata writes: completed pages keep their normal metadata
  commit path; cancelled in-flight pages do not certify metadata. Scripted pages
  restore last-good backups; new pagination pages from an abandoned attempt are
  removed. Active page-cache shards for completed pages are merged at epoch end.
- Initial authoritative builds: when no `page-cache.bin` base exists, a partial
  cancellation commits a valid base with completed records and `kComplex`
  placeholders for unfinished pages; those pages have no `.info.json`, so the
  next build treats exactly them as needing rebuild. Subsequent cancellations
  append normal delta records.
- Recovery completion folds a recovered delta overlay back into the base
  page-cache (once pending work is empty and the next metadata finalisation
  succeeds). Cancellation marks `authoritative-metadata` pending; ordinary
  mixed/missing targeted commands do not trigger this marker, so normal delta
  overlays are preserved. This keeps metadata bounded and preserves the
  millisecond-scale targeted fast path and clean global fast validation after
  recovery; ordinary incremental builds without a recovery do not trigger this
  fold.
- Recovery memory bounds: cancellation and a pending-recovery merge append
  validated records to the delta overlay in place (streaming validation, no
  all-pages payload reload) rather than building a large delta-compaction map;
  the fold rewrites the base immediately afterward. The fold loads only the
  base compact cache, streams the delta twice (validate/latest offsets, then
  copy winning raw records), releases mapped caches/trims the heap before
  merging, writes bounded shards (16,384 records per shard), and removes the
  overlay after the base is rewritten. On the final candidate the 1M resume
  peak is 1,007,756 KiB versus 598,408 KiB for an uninterrupted full build
  (pre-fold-reset recovery was 1,590,700 KiB); 100k resume peak is 98,372 KiB
  versus 70,960 KiB full. Recovery still carries the tracked registry, mapped
  inputs and fresh consolidation tables, so it is not claimed to equal a full
  build's RSS; no direct 17.5M cancellation/resume measurement exists. See
  `docs/evidence/release-4.24.0/cancellation/benchmark.md`.
- Authoritative fast validation rejects a non-empty pending/failed list, so a
  partial result can never be accepted as globally up to date.
- Existing Nift sleep built-in/template loops and legacy/external process
  handling gained cooperative cancellation checks. Host-layer managed commands
  (`run()` in build hooks) are cancelled with SIGTERM/SIGKILL through the
  existing CP16 process lifecycle.

## User-visible contract

- First SIGINT/SIGTERM/Ctrl-C requests safe cancellation; exit `130` (SIGINT or
  Windows Ctrl-C/Break) or `143` (SIGTERM). Nift prints completed/remaining
  counts, commits completed pages, writes pending entries, releases the lock and
  removes `.nift/.unfinished`.
- Plain `nift build` resumes. `--all` / forced-clean unfinished pages are
  pending and rebuilt; ordinary incremental dirty pages remain dirty through
  their existing reasons. Targeted builds record unfinished targets and do not
  erase pending global work.
- A second interruption force-terminates immediately with `.unfinished` left in
  place. A bounded grace fallback (default 5 s; `NIFT_CANCEL_GRACE_MS` test/hook
  override) force-aborts an uncooperative in-flight native call and also leaves
  `.unfinished`. External commands are terminated; cooperative Nift hooks/loops
  stop promptly.
- `nift build --auto` retains its existing watcher contract: a signal stops the
  watcher cleanly after the current pass (exit 0). For ordinary builds the new
  cancellation path applies.
- Unexpected termination (SIGKILL, OOM kill, agent/terminal crash, OS crash,
  power loss) cannot run the handler. It leaves `.unfinished`; the next
  `nift build` runs the existing conservative full automatic repair (same as
  `nift build --repair`). `nift build --repair` remains explicit. Finer
  SIGKILL checkpointing (periodic cross-worker metadata checkpointing) is not
  implemented in v4.24 and is documented as a limitation rather than claimed.
  `build --repair` interrupted by graceful cancellation keeps the marker so the
  next build re-runs conservative repair.
- Arbitrary byte corruption of an already-present output remains outside
  modified-mode detection (Nift detects missing output and corrupt/missing page
  metadata); source/dependency/template changes between cancel and resume are
  detected normally.

## Implementation

- `src/BuildCancel.h`: header-only async-signal-safe first-signal state; second
  signal `_exit(128+sig)` (POSIX) or `TerminateProcess` (Windows); Windows
  `SetConsoleCtrlHandler`; RAII scope installed by the CLI around `build`.
- `src/ProjectInfo.cpp` / `.h`: pending set in `.nift/failed.json`, cancellation
  checks in planning/workers/page phases, worker timeout fallback, metadata
  commit with authoritative placeholders, cancellation summary, bounded fold
  shards and deferred delta compaction, test pause seam
  (`NIFT_TEST_PAUSE_AT`/`NIFT_TEST_PAUSE_READY`/`NIFT_TEST_PAUSE_MS`).
- `src/ParserExpression.cpp`, `src/ParserTemplate.cpp`: interruptible `sleep`
  and template/script loop polls.
- `src/Process.cpp`, `src/ParserHost.cpp`, `src/rt/host/process_common.cpp`,
  `src/rt/host/process_posix_lifecycle.cpp`: cancel external pipelines and
  reject new spawns while cancelling; Host process-loop cancellation with tree
  cleanup.
- `tests/v424_cancel_resume.py` (247 checks): SIGINT/SIGTERM, pause points
  before output/after output/before metadata/late epoch/before sidecar,
  authoritative initial placeholders and forced authoritative delta, repeated
  cancellation, changed source/template/tracking, missing output/corrupt
  metadata/damaged lists, failed+pending, hook sleep/busy/external process,
  targeted/global coordination, concurrent lock refusal, optional content,
  cancellation during repair, and incremental/hash/hybrid/hybrid-exp modes.
- `tests/v424_cancel_smoke.py`: portable Linux/macOS/FreeBSD/Windows smoke used
  by the cross-platform workflows; also passes against the independently built
  i386 binary in the Debian i386 rootfs.

## Verification and limits

- Local focused suites (build recovery 996 checks + randomized, targeted
  scaling/portability, authoritative fast, tracking registry/overlay,
  zero-mutation, repair campaign) pass alongside the new suite. Final
  candidate `scripts/release_certify.py` passed 42/42 (including 247-check
  cancellation/resume, portable cancellation smoke and 25-check memory guard).
- Full Linux/Windows/macOS/FreeBSD/i386 certification, exact-commit CI and
  Linode performance results are recorded in `docs/evidence/release-4.24.0/`.
- SIGKILL crash recovery remains whole-project conservative repair; graceful
  cancellation is the resumable path. `--auto` pass behavior and repair-cancel
  conservatism are deliberate v4.24 limits.
