# Nift v4.24.0 release verification

Status: **published and verified**. Nift v4.24.0 is the current release at
<https://github.com/nift-dev/nift/releases/tag/v4.24.0>; annotated tag object
`c585f543114bb051b42a305e28f3e2734375cc4f` targets release commit
`b1c5d875d00fba06e6851f54e579c109468250ec` on `main` (published
2026-12-28T16:34:38Z). The preceding release is v4.23.0. This is a focused
portability, reliability and scaling maintenance release incorporating PR #7,
the v4.23 targeted-build regression fix, safe build cancellation/resume and
the v4.23 full-build memory regression fix.

## Candidate identity and contribution

- Public version: `Nift v4.24.0` (`src/CLI.cpp`, `snap/snapcraft.yaml`,
  `docs/guarantees/registry.json`).
- Contributor: **Mamadou Babaei ([@NuLL3rr0r](https://github.com/NuLL3rr0r))**,
  commit `af2e1e637efba08d54f0e1834124dec177f1b149`
  (`fix: support building on 32-bit architectures`, Signed-off-by retained,
  GPG signature/author preserved) merged through GitHub PR
  [#7](https://github.com/nift-dev/nift/pull/7) in merge commit
  `d7a04d09506b2789046289739887a6e9c8d02158` (state: MERGED).
- Follow-up committed work on top of the merge:
  - `e7c498c2` — avoid width-dependent shifts in Runtime 2.0 heap-destruction
    resume state (`src/rt/value.cpp`).
  - `1a022a96` — width-independent native budget test, permanent i386
    compile/smoke CI job, and `tests/rt/i386_smoke.py`.
  - `45f4569c` — v4.24.0 version metadata, README, release notes and changelog
    preparation.
  - `264c5fa0` — fix the v4.23 targeted-build full page-cache materialisation
    regression in the authoritative sidecar refresh.
  - `bc03b835` — permanent targeted-scaling regression suite.
  - Budget/memory/cancellation changes are in the final candidate commit
    recorded by the annotated tag.
- Current Linux x86_64 working-tree candidate binary SHA-256 (cancellation
  bounded-fold/deferred-compaction state):
  `1de2f2bc439097b1225755c16b4ab56e3e69d899f85b583542d1833f05ad35c9`.
  The final committed candidate is rebuilt and its hash recorded during final
  certification below.
- Final i386 binary SHA-256:
  `ca695f39c67cbc3c7a9cec9edc6fd959bd6b35dae780ff2b5fb5e84bebfb9e48`
  (clean rebuild zero warnings, 24-check i386 smoke, cancellation smoke and
  25-check memory regression pass); earlier portability-only i386 verification
  hash was `4b8b1a991304c6d2edcec0d3d0eb99511eb2efe1ea4549d3d91c93b23c22e24c`.

## Scope

This release combines four focused changes, with no new language features or
intentional template semantics changes:

1. The external 32-bit build fix and follow-up width-safety audit (PR #7).
2. A targeted-build scaling regression fix: one-page targeted builds no longer
   materialise the full page-cache by-name table when refreshing the
   authoritative sidecar.
3. Safe Ctrl-C/SIGINT/SIGTERM (and Windows Ctrl-C/Ctrl-Break) cancellation with
   resumable recovery through the normal `nift build` command, pending page
   tracking and conservative fallback for ungraceful termination.
4. The v4.23 full-build memory regression investigation and fixes, validated on
   controlled 100k/1M/5M-page fixtures with projections/limits recorded for the
   ~17.5M-page Smithsonian project.

Default incremental/VM/legacy behaviour and clean-build outputs are preserved;
the v4.23.0 benchmark/migration evidence remains the reference for unrelated
execution paths.

## Result-size limit review

`src/rt/natives/support.h` now defines:

```cpp
inline constexpr std::size_t kMaxResultBytes =
    std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 2);
```

- 64-bit: `digits=64` -> `2^62` bytes (unchanged).
- 32-bit: `digits=32` -> `2^30` bytes (1 GiB), replacing the invalid shift by 62.
- `reserve_within`/`reserve_result` reject `bytes >= kMaxResultBytes` before
  adding budget/accounting overhead, so the accepted maximum (2^30-1 on 32-bit)
  is <= libstdc++ `std::string::max_size()` (1,073,741,823) and below
  `std::vector<unsigned char>::max_size()` (2,147,483,647). On 64-bit,
  `kMaxResultBytes` (2^62) remains below `std::string::max_size()`
  (9,223,372,036,854,775,806) and vector max_size.
- `size_add()`/`size_mul()` still saturate at `SIZE_MAX`; disabled heap-budget
  mode (`Context::kNoHeapLimit`) still enforces the `kMaxResultBytes` guard;
  `BudgetedText`/`BudgetedBytes` growth, `bytes()`/`encode()`/`open_bytes()` and
  host-stream limits use the same constant and remain overflow-safe.
- The constant is an upper-bound allocation guard, not a promise that an
  allocation of that size succeeds.

## Bounded portability audit

- Reproduced the original i386 compilation failure in a genuine 32-bit Debian
  bookworm i386 environment (`getconf LONG_BIT=32`). The contributor fix built
  cleanly into an ELF 32-bit Intel i386 executable.
- Compiling the candidate for i386 with `-Wall -Wextra -pedantic` exposed a
  second width-dependent shift in `src/rt/value.cpp` (`set_resume`/`get_resume`
  shifted `std::size_t` by 32/40/48). Fixed in `e7c498c2` by assembling and
  disassembling through `std::uint64_t`; 64-bit layout/behaviour is unchanged
  and 32-bit high resume bytes are zero. Rebuild produced zero warnings.
- Audited `kMaxResultBytes`, `size_add`/`size_mul`, result allocation guards,
  `std::string`/vector limits, integer-width casts and width-dependent shifts.
  Fixed the related native-budget test's hard-coded `std::size_t(1) << 32`
  assumption and added the architecture-aware limit assertion.
- No other demonstrable production 32-bit defect was found within this bounded
  audit; full validation is limited to i386 Linux. Other 32-bit architectures
  (e.g. ARM32, big-endian) are not claimed as certified.

## Independent i386 verification

Environment and exact artifacts are in `i386/identity.md`; logs are retained
under `i386/`.

- Clean i386 build of PR #7 commit (ELF 32-bit i386), then clean rebuild after
  the heap-resume fix with zero warnings.
- Earlier portability verification covered `Nift v4.24.0` `version`/`about`,
  project init, full build, status, incremental one-page rebuild, targeted
  build, hybrid no-op and timestamp-preserving edit, Runtime 2.0
  strings/bytes/scripting, legacy and `vm`/`vm-strict` templating, bundled libffi
  FFI with a 32-bit fixture, budget overflow/disabled-budget checks (24-check
  `i386_smoke.py`, 106-check `native-budget`), plus Runtime 2.0 regressions:
  `vm_builtins.py` (79 supported, 41 errors, 22 refusals, 2 budget stops),
  `vm_int_bounds.py` (2,682 programs), and `vm_subset.py` (98 supported + 48
  refusal programs), all passing.
- The permanent CI job `32-bit i386 compile and smoke` was validated on
  intermediate commit `1a022a96` in Test integrity run
  [`52156216168`](https://github.com/nift-dev/nift/actions/runs/52156216168)
  (job `161278418653`, completed success) before the final candidate freeze.
- Final i386 rebuild, `i386_smoke.py`, cancellation smoke and memory regression
  smoke on the final candidate are recorded in the post-release closeout below.

## Targeted-build regression fix

Root cause: the v4.23 post-targeted sidecar refresh called
`ensure_info_pack_loaded()` on a partial tracked model, mmap'ing/parsing the
full page-cache and building the full by-name table just to refresh
`authoritative-fast.bin`. v4.24 adds `ProjectInfo::packed_metadata_header_identity`
and reads/validates only the packed header when the compact cache is not loaded;
the full load is removed from the partial post-hook. Instrumentation:
`NIFT_PACK_STATS=1`, `NIFT_TARGETED_STATS=1`.

- Permanent `tests/v424_targeted_scaling.py` pins deterministic stats
  (`partial=1 pack_materialized=0`), tolerant 10k-vs-100k scaling and negative
  controls; `test-v421-targeted-metadata` runs the targeted mode/delta/
  portability guards in `release_certify.py`.
- Linode large-fixture results are in `targeted/benchmark.md` and raw JSON
  `targeted/linode_targeted_results_{core,large}.json`: at 10M pages a
  targeted clean build is ~9.6 ms / ~22 MiB versus v4.23's 1729 ms / ~1.3 GiB;
  edit/restore is ~20/19 ms versus 1657/2121 ms; 10M global no-op/status remains
  ~65–67 s / ~730 MiB.

## Safe cancellation and resumable recovery

The contract and implementation details are in
`docs/handover/V424-CANCELLATION-RECOVERY.md`; benchmark evidence is in
`cancellation/benchmark.md` with raw JSON alongside it.

- First SIGINT/SIGTERM/Ctrl-C requests cooperative cancellation; completed pages
  and output metadata are committed, unfinished pages are saved as `pending` in
  `.nift/failed.json`, `.nift/.unfinished`/lock are released, and Nift exits
  130/143. Plain `nift build` resumes pending work; targeted builds preserve
  pending global work. A second signal or bounded grace fallback force-aborts
  and leaves `.unfinished` for conservative recovery; unexpected termination
  keeps the existing `--repair` fallback.
- Permanent `tests/v424_cancel_resume.py` (247 checks) and portable
  `tests/v424_cancel_smoke.py` cover pause points, authoritative placeholders,
  repeated cancellation, changed inputs, damaged lists, failed/pending
  interaction, hooks/external processes, targeted/global coordination, repair
  cancellation and incremental/hash/hybrid modes.
- Cancellation preserves targeted fast-path timing after recovery (streamed
  fold of the delta overlay), records zero unnecessary rebuilds, and bounds
  recovery memory by validating/appending the overlay in place, streaming the
  fold in two passes and using bounded fold shards. Final candidate at 100k:
  cancel 282.6 ms, resume 5.3 s, 0 unnecessary rebuilds, peaks 80,148/98,372 KiB
  (full 70,960 KiB); at 1M (50%): cancel 8,752 ms, resume 163.0 s, 0
  unnecessary rebuilds, peaks 781,764/1,007,756 KiB (full 598,408 KiB).
  Combined 1M time was 302.8 s vs 270.8 s full on the fast-cache run;
  recovery remains heavier than an uninterrupted full build and 17.5M
  cancellation/resume was not measured.

## Full-build memory regression

Root causes/fixes and controlled measurements are in
`docs/handover/V424-FULLBUILD-MEMORY.md` and `memory/benchmark.md` (raw JSON
under `memory/`):

- Unconditional per-source `DependencyStatus` map is now hybrid-only; unique
  page bodies are held per-attempt instead of in the global source cache;
  finalisation scans existing metadata files instead of walking the full mapped
  page-cache; worker read caches are released and the heap trimmed before
  metadata consolidation; recovery folds release mapped caches and use bounded
  shards.
- Linode controlled results: 100k pages 113,976 KiB (v4.23) ->
  64,480 KiB (v4.24, below v4.22's 99,476 KiB); 1M pages 837,348 KiB ->
  501,400 KiB; 5M pages 5,281,352 KiB (5.04 GiB) -> 2,940,044 KiB (2.80 GiB,
  -44.3%). The 17.5M ~7.6–10 GiB figures are projections documented as such; a
  direct 17.5M full rerun was not practical (10M prepared full took ~86 min).
- Permanent `tests/v424_memory_regression.py` (25 checks) asserts bounded cache
  accounting across modified/hash/hybrid full builds; cross-version output
  equivalence was checked on controlled fixtures.

## 64-bit and local certification

- Current host x86_64 build succeeded (`Nift v4.24.0`, binary
  `1de2f2bc439097b1225755c16b4ab56e3e69d899f85b583542d1833f05ad35c9`).
- `scripts/release_certify.py` passed **42/42** (0 failed, 0 skipped) on the
  final working tree; `release-cert-summary.json` records the exact candidate
  commit after the final candidate commit is created.
- Final changed TU (`src/ProjectInfo.cpp`) passes `-Wall -Wextra -pedantic
  -Werror` with GCC and Clang; the full GCC/Clang `make test-warnings` pass had
  passed earlier in the release campaign and the hosted exact-candidate job
  re-runs it.
- Final i386 rebuild (zero warnings), i386 smoke (24), cancellation smoke and
  memory guard (25) passed; final logs are under `i386/final7-*.log`.
- The exact final candidate must also pass the required hosted Linux/Windows/
  macOS/FreeBSD/i386 workflows and release rehearsal before tagging.

## Website preparation

- `nift-dev.github.io` source `stage` commits `87f1c71`, `fb45940` and
  `3543c61` (v4.24 changelog, installing/Homebrew/Snap version references and
  incremental-builds guidance for cancellation, recovery and the memory
  regression) and generated `public/main` commits `e47c4c8`, `2f06326` and
  `104fc23` (refined installation summary) are ready locally.
- Built with the v4.24 candidate executable (110 files). Local checks passed:
  agent readiness (101 sitemap URLs), canonical display, script-extension,
  syntax-highlight and about-example render; `public/install` matches canonical
  `packaging/install.sh` SHA-256
  `a98bdf72c2c5bd3aed0181f16e0361220b15cf02a2b96d183d98702be6d90708`.
  `check_transformation_docs.py` fails only because the sibling fixture path is
  absent in this environment.
- Published generated-before-source after the tag: `public/main` `104fc23`
  then source `stage` `3543c61`; live site verified. No homepage promotional
  panel was added.

## Hosted certification and publication

- Exact candidate commit: `b1c5d875d00fba06e6851f54e579c109468250ec`. Annotated
  tag: `v4.24.0` (tag object `c585f543114bb051b42a305e28f3e2734375cc4f`).
  Published release: <https://github.com/nift-dev/nift/releases/tag/v4.24.0>
  at 2026-12-28T16:34:38Z. Five expected assets are attached and their
  `SHA256SUMS` verified by download:
  - `nift-4.24.0-linux-x86_64.tar.gz` `704d397fd8b7c1a41c6f0eb39b211e19b94f6b0acac6b208bacb10f297f2e642`
  - `nift-4.24.0-macos-arm64.tar.gz` `17f111956f19218f47ddd0a16a71c7e8cf08e7f6b99356a24b86aca78a7fa645`
  - `nift-4.24.0-macos-x86_64.tar.gz` `8afe2982c7ea1266c6d9efe678b802eab9d6e58f097432834b61116b9f3d7bd3`
  - `nift-4.24.0-windows-x86_64.zip` `243537eaa8aed360c27de1c42b734dfa1437283f7f9a69df8546c465354c8bd5`
  - `SHA256SUMS` (390 bytes).
- Pre-release certification guard on the exact commit passed all 15 required
  workflows plus the `workflow_dispatch` Release artifacts rehearsal
  (`52253153201`). Runs: Process hardening contracts `52319019773`; Init
  targets `52253110866`; Performance regression guards `52253110963`; Hosted
  certification diagnostic `52253110862`; Gate 6B bytes value semantics
  `52253110934`; Checkpoint 10 cross-platform equivalence `52253110891`;
  Stage-1B identity native certification `52263026904`; Gate 6A-R vendored
  libffi `52253147455`; v4.4/v4.5 cross-platform `52253110941`; packaging
  matrix `52253111005`; Test integrity guards `52253110929`; FreeBSD
  `52253111019`; Homebrew `52253129998`; Snap `52253135728`; Deep guards
  `52253142501`. Local `scripts/release_certify.py` passed 42/42 on the
  candidate (and the committed summary records the candidate tree/binary
  `1de2f2bc439097b1225755c16b4ab56e3e69d899f85b583542d1833f05ad35c9`).
- Tag-triggered Release artifacts run
  [`52326557282`](https://github.com/nift-dev/nift/actions/runs/52326557282)
  completed successfully: all four archives were built, the release was
  published at 2026-12-28T16:34:38Z, and all three public-installer smokes
  passed (Linux x86_64, macOS x86_64 and macOS arm64; the last completed at
  2026-12-28T17:00:29Z after a capacity-cancelled queue retry).
- Homebrew tag formula validation run
  [`52330412042`](https://github.com/nift-dev/nift/actions/runs/52330412042)
  passed both macOS arm64 and Linux x86_64 formula jobs after retrying a
  capacity-cancelled macOS job.
- Chocolatey submission run
  [`52338473830`](https://github.com/nift-dev/nift/actions/runs/52338473830)
  pushed `nift.4.24.0.nupkg` successfully; it is **pending automated review**,
  not approved. Details and package SHA-256 are in `chocolatey-submission.md`.
- Website published generated-before-source: `public/main` commit `104fc23`
  (`2f06326`/`f108202` history) then source `stage` commit `3543c61`
  (`fb45940`/`87f1c71` history). Live `/docs/changelog` and
  `/docs/installing` show v4.24.0; live `/install` matched canonical
  `packaging/install.sh` SHA-256
  `a98bdf72c2c5bd3aed0181f16e0361220b15cf02a2b96d183d98702be6d90708`.
  Snap Store promotion remains maintainer-managed by Nick.

## Certification duration and incident review (2026-12-28)

- Hosted `Clean Linux test-all aggregate` durations on the same
  `ubuntu-26.04`/runner `2.338.2` image: v4.22.0 `8328.8 s` (2h18m49s),
  v4.23.0 `8759.5 s` (2h26m02s), and the successful v4.24.0 attempt
  `8678 s` (2h24m38s, 12:19:27–14:44:05Z). First-test/compile milestones are
  also comparable (~13 min to `rt-lint` in all three). v4.24 adds only three
  short test targets (`v4.24-cancel-resume`, `v4.24-cancel-smoke`,
  `v4.24-memory-regression`; plus targeted-scaling) to the aggregate, under a
  minute locally; no regression in workflow duration was found.
- Normal successful v4.22/v4.23 logs contain long silent periods (for example
  ~36–38 min in `build_boundary_nondestructive`, ~22 min in `async-memory`,
  ~6.7 min in value regression) and the current job's apparently short log
  was GitHub's delayed/incomplete live log streaming/UI, not process silence:
  the API log blob was fixed at 2,103,683 bytes (through 13:10:01Z) while the
  completed log is 3,414,066 bytes. Attempt 2's log also appeared to end at
  11:08Z when fetched during the run, but its completed log contains events
  through 12:18Z; that attempt was actually healthy and was cancelled while
  inside the normal long `async-memory`/later test window. The third attempt
  finished normally.
- Original failure (attempt 1, job `161588794558`): one timing failure in
  `tests/rt/host_process_unit.cpp:1430` (`orphan_zombie_at_destroy: CHECK
  failed: reaped`) after 4229 ms against the 3000 ms bound; the same test took
  1209 ms (v4.22), 1220 ms (v4.23), 1235 ms (attempt 2) and 1219 ms
  (successful attempt 3). `host-process-unit` reported 1469 checks, 1 failure;
  all other printed `FAIL` lines were intentional version-consistency/mutation/
  control self-tests. Reaper/process-unit sources are unchanged from v4.23 and
  the v4.24 cancellation checks are inactive outside `build_cancel::Scope`; the
  failure was an isolated parallel-load timing flake, not a reproducible
  v4.24 regression. Attempt 3 passed both `host-process-unit` invocations
  (1469 + 10002 checks, zero failures). No tests were skipped, weakened or
  removed.
- Other infrastructure delays were GitHub macOS arm64 runner capacity:
  cancellation annotations say "The job was not acquired by Runner of type
  hosted even after multiple attempts"; retrying failed jobs only (never
  restarting the candidate) eventually produced green results for every
  affected job. Diagnostic/progress-reporting improvements (writer-level suite
  timestamps, heartbeat/process/RSS/disk snapshots, watchdog diagnostics) are
  recommended for a separate post-release workflow change rather than
  invalidating this candidate.

## Deferred / non-core scope

- No direct ~17.5M-page full-build measurement was run in this window; the
  controlled 100k/1M/5M evidence and documented projections replace it.
- No Nift Labs benchmark refresh or migration rerun is part of this maintenance
  release; v4.23.0 remains the reference for unrelated execution paths.
- SIGKILL/OOM recovery remains conservative whole-project `--repair`; finer
  checkpointing is deliberately not claimed in v4.24.
- Snap Store promotion remains maintainer-managed by Nick; Chocolatey and
  Homebrew states will be recorded in their own post-release evidence.
