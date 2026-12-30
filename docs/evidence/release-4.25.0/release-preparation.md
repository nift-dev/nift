# v4.25.0 release preparation and readiness

**Recommendation: GO for release-candidate publication preparation.** The
certified product/test basis is `c6cfa63d`; release-preparation docs are
product-neutral, with one final Windows-only compile-warning fix required by
Gate 6A-R (`(void)spec;` under `#ifdef _WIN32` in `TaskRunner.cpp`). **Tagging/publication is
NO-GO until the release manager (1) explicitly authorizes release, (2) freezes
the exact final candidate commit including docs, (3) satisfies the fail-closed
`release.yml` guard (all 15 maintained pre-release workflows plus a
non-publishing Release artifacts rehearsal on that exact commit).** No merge,
tag, package publication, or website deployment was performed.

## Phase 1 — final release candidate audit

- Local and remote `v4.25-task-runner` matched at audit start:
  `3cfeb758640bdb61a6464f6b430f762f4ac20a7f`.
- Certified product/test revision: `c6cfa63dbdcd9fafe38135232e19cfc0120d1e87`.
- `origin/main` = `bde95d34bac6848a52438d6a4f167cbda991f853`; merge-base with
  candidate is the same commit, so merging introduces only candidate history.
- `git diff --name-status c6cfa63d..47cde248` contains only docs/evidence and
  `benchmarks/website_regression_v425.py`; the final candidate adds the sole
  product change: `(void)spec;` under `#ifdef _WIN32` in
  `src/tasks/TaskRunner.cpp` to satisfy Gate 6A-R's Windows `-Werror` wall.
  `tests/` tree remains `6be19a77…7c9ce`; no `Makefile`, `.github/`, `scripts/`,
  `snap/`, `packaging/` or bindings changes. Linux/i386 compiled code is
  unchanged; Linux binary hash remains `505eecf…f0f4ba9`.
- Website benchmark script diff adds only optional `--sections` filtering and
  metadata; default full-run math/path is unchanged and committed 10k/100k JSON
  records its section selection.
- Linux x86_64 candidate `505eecf…f0f4ba9`; i386 `0077073…8b8a09a7`; version
  4.25.0. Fresh clean build RC=0 in 136 s; one pre-existing glibc fortify
  warning in `FileSystem.cpp`. Gate 6A-R later exposed one Windows-only unused
  parameter under `-Werror`; fixed with `(void)spec;` in the final candidate
  (Linux binary hash unchanged). All required exact-commit workflows/rehearsal
  must be green on the final candidate; results are in the external ledger.
- Full identity details and green-run links:
  `release-candidate-verification.md`.

## Phase 2 — performance evidence gaps closed

- **10,000-page single edit:** reran on a temporary dedicated 4-vCPU
  `g6-dedicated-4` Linode with 60 paired blocks (and 120 no-op, 20 targeted,
  5 full-build blocks). Every section achieved CI <=3%: no-op 1.000x (CI
  2.38%), targeted 1.000x (0.06%), single edit **0.995x (CI 0.68%, median
  1.0001)**, full build 1.001x (0.16%). Output remains byte-identical.
- **100,000-page single edit cause analysis:** focused 80-block diagnostics on
  the same 4-core host measured +1.50% wall (CI 1.58%, median +0.2%) unpinned
  and +2.27% pinned (CI 0.87%, median +1.2%); the earlier 2-core focused run
  measured +2.35% (CI 1.38%). User CPU is equal/lower, system CPU ~2% higher,
  total CPU nearly equal. `--version` startup is identical (3.414 vs 3.421 ms;
  CI 0.42%). Paired `strace -f -c` single-edit profiles have identical file
  syscall counts (`newfstatat` 100,554 vs 100,539; `openat` 155/155,
  `getdents64` 103/103, `read` 28/28, `mprotect` 1470/1470; totals 102,832 vs
  102,819). Configuration parsing, task initialisation and task-cache/filesystem
  work therefore add no calls; the residual is below the 3% release threshold
  and consistent with host/filesystem scheduling variation (plus minor CPU
  accounting/cache effects), not a reproducible algorithmic regression.
- Both temporary Linodes were deleted and confirmed absent via the Linode API
  (last instance `115258569`, tag `nift-v425-bench`; no remaining tagged
  instances). Evidence is in `benchmark.md`, `website_regression_10k.json`,
  `website_single_edit_diagnostics_100k.json` and `website_100k_syscall_*.txt`.

## Phase 3 — evidence audit

- Verified summary tables against JSON: final 300-block benchmark, 1000-page
  website, 100k focused, final 10k precision rerun, competitive dispatch/scaling
  and agentic workflow; final vs superseded measurements are explicitly marked.
- Replaced stale 557-check references with 718 POSIX + 95 portable checks;
  fixed duplicate limitation text; retained raw logs including i386 718/95,
  full `test-rt-value` and final clean build.
- Eight final CI workflows on `c6cfa63d` are linked to green runs in
  `certification.md` and `release-candidate-verification.md`; earlier duplicate
  runs with unassigned macOS runner cancellations are documented as superseded,
  never as passes.
- Independent review findings now have an explicit fix/test traceability table
  in `independent-review.md`.
- Competitive report distinguishes equivalent dispatch/scaling workloads and
  unfavourable results (Make/Just faster at trivial dispatch; Ninja faster at
  large unchanged graphs); Nx/Turbo/Bazel unmeasured scales are marked not run.
- No substantive unresolved review issue was found; no new full independent
  review campaign was opened.

## Phase 4 — task-runner documentation

- `docs/TASKS.md` covers schema, compatibility, graphs, parallel/roots,
  resource estimates, inputs/outputs/fingerprints, caching/restoration, A→B→A,
  worktree shared caches, deduplication, namespaces/trust, cache maintenance,
  failure/cancellation, dry-run/explain/JSON, migration and explicit deferrals.
- Added six verified worked examples (Python, C++, TypeScript, multi-worktree
  agentic workflow, CI cache reuse, website generator+tasks) and migration
  guidance. All documented config fields and CLI flags/commands were exercised
  against the certified binary; results are in `docs-examples-verification.txt`.
- Prepared nift.dev Tasks source: added `docs/tasks/examples.html`, fixed
  multi-root command examples to `nift run --roots …`, updated sidebar,
  sitemap, tracked registry, llms/agents links, docs landing page and
  reference limitations. Built nift.dev with candidate binary (126 files),
  incremental build clean; agent-readiness 117 sitemap URLs, canonical display,
  script-extension and syntax-highlight checks passed (the unrelated
  `check_transformation_docs` sibling-checkout MIGRATION fixture mismatch is
  pre-existing).
- Explicitly documented as not implemented: remote/distributed caching,
  distributed execution, dynamic task graphs, task watch mode, critical-path
  scheduling and OS-enforced resource limits; CPU/memory values are scheduling
  estimates.

## Phase 5 — Nift Labs report

- Prepared local Lab report route: `benchmarks/task-runner-v425/` in the `lab`
  repository (`content/benchmarks/task-runner-v425/index.html`, dedicated
  template and namespaced dark/no-blue CSS asset under
  `public/benchmarks/task-runner-v425/assets/style.css`), added to tracked
  registry and benchmark catalogue. Covers competitive dispatch, graph scaling,
  agentic workflows, website isolation, byte-identical outputs, methodology,
  hardware/tool versions, qualifications and raw-evidence links; presents
  Ninja/Make advantages transparently.
- Built with candidate binary (28 tracked files); our report generates and
  links correctly. Lab validator reports only pre-existing unrelated
  `lefttosolve` source palette/metadata errors outside this change; no errors
  reference `task-runner-v425`. Not committed or published.

## Phase 6 — release preparation

- `make test-installer` passed on the candidate; `make test-warnings`
  (GCC + Clang first-party `-Werror` syntax pass) passed and is recorded in
  campaign evidence `evidence/final-warnings.log`.
- Version references verified: `src/CLI.cpp` `Nift v4.25.0`,
  `snap/snapcraft.yaml` `4.25.0`, `docs/guarantees/registry.json` `4.25.0`,
  packaging templates intentionally use `__VERSION__` placeholders.
- **GitHub release notes:** reviewed
  `docs/evidence/release-4.25.0/release-notes-4.25.0.md` (verified by
  `release.yml` as the release body), including highlights, explicit deferrals,
  install/upgrade and verification summary.
- **Artifacts:** prepared local Linux archive
  `release-4.25.0/nift-4.25.0-linux-x86_64.tar.gz` (contains `nift`, README,
  LICENSE, THIRD_PARTY_NOTICES), SHA-256
  `039b1b527e10f5b3c77ff11557fde560d43ed294b2f2dc12734bbd698d88de6e`;
  extracted-archive `version/init/build/status` smoke passed. macOS/Windows
  archives are built and smoke-tested by the non-publishing release rehearsal /
  tag workflow; build-only packaging matrix `52695451149` compiled and smoke-
  tested all five native targets plus language packages from the certified
  source (artifacts retained in Actions: `nift-package-linux-x86_64`,
  `nift-package-linux-arm64`, `nift-package-macos-arm64`,
  `nift-package-macos-x86_64`, `nift-package-windows-x86_64`,
  `nift-language-packages`; sizes 16–125 MB). The matrix artifacts are
  build-only bundles, not the final versioned GitHub archives; no artifact
  bytes were altered or published.
- **Homebrew:** `packaging/homebrew/nift.rb.in` remains version-derived; the
  manual `Homebrew` workflow supports candidate validation via
  `version=4.25.0` + `source_commit=<final SHA>` and publishes only a formula
  validation artifact. Run it on the frozen exact commit before tagging
  (release-guard requirement).
- **Chocolatey:** templates intentionally keep `__VERSION__`/`__CHECKSUM64__`;
  after publication, dispatch `.github/workflows/chocolatey.yml` with
  `version=4.25.0` (it downloads the published Windows zip, verifies executable
  version, computes checksum, packs and submits only when the API key is
  configured). Preparation notes only; not submitted.
- **Snap:** `snap/snapcraft.yaml` is 4.25.0; non-publishing `snap.yml` build and
  pinned Snapcraft preflight should run on the final exact commit; promotion
  remains manual per `PACKAGING.md`/`snap_release.py` after connected edge builds
  exist. No Store mutation.
- **Website:** updated prepared nift.dev `docs/installing.html` and
  `docs/changelog.html` for v4.25.0, leaving `/install` unchanged (matches
  canonical installer); all local nift.dev/Lab changes remain uncommitted and
  unpublished.
- **Canonical docs:** updated root `HANDOVER.md`, `README.md`,
  `docs/handover/RELEASES.md`, `docs/handover/PENDING-WEBSITE.md`, and added
  this release record; no stale 557/not-certified claims remain in v4.25
  release docs.

## Phase 7 — cleanup

- Removed campaign-only compiler/mutation objects: `dev/.build` (including
  mutation-test and saturated-slot objects), `v425-work/tmp/*` working fixtures
  (tars retained under `/tmp/opencode/v425-fixtures` only during measurement and
  removed from remote with the instance), and `i386-src/.build`; freed space so
  the filesystem has room for release preparation.
- Deleted temporary Linode `115258569` and verified no `nift-v425-bench`
  instances remain; no benchmark/daemon processes remain. Existing unrelated
  Linodes/campaign directories (Disney, Open Library, Zernio, Imagineering,
  etc.) were not touched.
- Evidence/source/release materials preserved under
  `docs/evidence/release-4.25.0/`, `v425-work/evidence/` and
  `v425-work/release-4.25.0/`. Website source/generated changes remain local for
  review (not committed/published).

## Remaining release-manager actions (approval-gated)

1. Review/commit the prepared website and Lab source changes when authorized.
2. Freeze the exact final candidate commit (including docs) and run the exact-
   commit `release.yml` guard set (all 15 maintained pre-release workflows) plus
   a non-publishing Release artifacts rehearsal; the eight green campaign runs
   cover the certified product/test revision but predate the final docs commit.
3. Review generated macOS/Windows release archives and checksums from the
   rehearsal, run Homebrew candidate validation and Snap non-publishing
   preflight on that frozen commit.
4. Obtain explicit publication authorization, create the annotated `v4.25.0`
   tag, let `release.yml` publish the four archives + SHA256SUMS and run public
   installer smokes, then publish the website/Lab changes in the established
   generated-before-source order and run distribution verification (Homebrew,
   Chocolatey after release, Snap manual promotion).
