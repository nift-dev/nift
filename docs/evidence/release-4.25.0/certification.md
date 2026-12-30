# v4.25.0 candidate verification record

Status: **candidate verification complete; release approval/publication is a
separate human decision**. Independent reviewer contexts are documented in
`independent-review.md`; self-verification by the implementing session is not
described as independent sign-off.

## Candidate identity

- Branch: `v4.25-task-runner`; baseline `bde95d34` (v4.24.0 + one commit).
- Certified product/test basis: `c6cfa63d` (product freeze; `src/` unchanged
  since `e03bc979`). The final candidate includes the release-preparation docs
  and one Windows-only warning fix (`(void)spec;` under `#ifdef _WIN32` in
  `src/tasks/TaskRunner.cpp`) required by Gate 6A-R; tests, build configuration,
  CI and packaging are unchanged. Exact final revision/tree identities are
  recorded in `release-candidate-verification.md` and the external campaign
  manifest/ledger.
- Certified source trees: `src/` tree `bb76dd0172224b38d42193167e893581776b9afd`
  (basis; final candidate with Windows-warning fix
  `59855d7c4465d26d831b8aa2c56cff51108994d0`), `tests/` tree
  `6be19a77fab3f7c6f59661385106bb3b09e7c9ce`; `c6cfa63d` full tree
  `f8b3b746e36a59cfa3855cadc91a62cb23f8c5a6`.
- Version: executable and Snap metadata `4.25.0`.
- Linux x86_64 clean build:
  `505eecf1697c871bc2f7dfc207fabbcd9c76e5c7b283a263102895baaf0f4ba9`.
  Fresh `make clean && make -j8 nift` succeeded in 136 s with one pre-existing
  glibc fortify warning in `FileSystem.cpp`; no new warnings; log
  `final-clean-build.txt`.
- Linux i386 build:
  `0077073fb405ad5f2a14c9345bf5df3447da64c2760c923462aa61968b8a09a7`;
  compiled with 0 warnings via bwrap/rootfs (logs `i386-build.txt`,
  `i386-smoke.txt`, `i386-task-tests.txt`, `i386-xplat-tests.txt`).

## Verified in this candidate

- Task-runner POSIX suite `tests/v425_task_runner.py`: **718 checks, 0
  failures** on Linux x86_64 (final candidate) and Linux i386
  (`task_runner_718_checks.txt`, `i386-task-tests.txt`).
- Portable cross-platform suite `tests/v425_task_runner_crossplatform.py`:
  **95 checks, 0 failures** on Linux i386 and in native CI on Linux, macOS and
  Windows; FreeBSD CI success (`task_runner_crossplatform_95_checks.txt`).
- Fresh full Runtime 2.0 value target `make -j1 test-rt-value`: **RC=0 in
  1,662 s**, including `value-unit` 83, `value-regress` 280, `value-round2`
  1030, property 2,132,609 checks, D-040 191,779 checks and OOM/destroy checks
  (`rt-value-full.txt`, investigation in `runtime2-test-rt-value.md`).
- Existing suites passed in the local aggregate run through the service smoke
  stage: recovery/randomized interruption, v4.24 cancel-resume/cancel-smoke,
  memory-regression, targeted-scaling, v4.22 hybrid/targeted/template/
  tracking/VM/compat, v4.23 authoritative-fast, large-site performance/scaling,
  v4.19/v4.21 metadata, control-flow, template optional, init targets/migration,
  v4.41/v4.42/v4.43 language, zero-mutation, ownership/failure recovery, plus
  version/config/legacy-name checks. `test-serve` was also re-run in isolation
  and passed 51/51 (`serve_smoke: 51 passed, 0 skipped, 0 failed`). The earlier
  local `make test` invocation stopped at `test-serve` because that detached
  launcher inherited ignored SIGINT through `exec` to Python, not because of a
  product failure; the full aggregate is run by CI below.
- Website regression against v4.24 (`benchmark.md`, website JSON evidence):
  - 1000 pages: no-op 0.999x, targeted 1.001x, full 1.006x; 95% CI half-widths
    all <=0.97%; peak RSS +1.4% (128 KiB).
  - 10,000 pages (final 4-core rerun): no-op 1.000x (CI 2.38%), targeted
    1.000x (CI 0.06%), single edit 0.995x (CI 0.68%), full build 1.001x
    (CI 0.16%); byte-identical output. This closes the earlier 12-block 4.1% CI.
  - 100,000 pages: byte-identical output; full build 1.002x (CI 2.15%),
    targeted 1.000x, no-op 1.014x; focused 80-block single edit +2.35% mean
    (CI 1.38%) and final 4-core 80-block diagnostics +1.50% unpinned/+2.27%
    pinned (median +0.2%/+1.2%) with stable user CPU and no extra syscalls
    (100,554 vs 100,539 `newfstatat`, identical `openat`/`getdents64`/`read`
    counts), explaining the residual as host/filesystem scheduling variation
    within the release threshold rather than extra work.
  - Syscall audit: identical 82 file syscalls and zero task-cache/state
    references for ordinary incremental builds (`website-isolation.md`); 100k
    single-edit syscall summaries are retained alongside the diagnostic JSON.
- Task-runner functional and competitive evidence:
  - 1000-node chain dry-run 97.25 ms; 8 MiB restore 32.2 ms vs 51.3 ms; shared
    worktree second hit 4.1 ms; 8 concurrent identical tasks 0.530 s with one
    producer; 24-unit C++ cold 0.407 s/warm 6.8 ms/restore 11.1 ms.
  - Clean 100-block dispatch: comparable to Ninja (1.016x), faster than Task
    (0.232x), Turbo (0.034x), Nx (0.011x) and Bazel (0.020x); slower than
    Make/Just for trivial uncached dispatch (2.1x) due declaration/planning
    overhead; raw evidence `competitive_runners_evidence.json`.
  - Clean scaling/workflows across 100/1k/10k tasks with correct outputs;
    Nift unchanged 10k 1.47 s vs Make 2.77 s/Task 29.76 s/Ninja 0.114 s.
- Independent review findings (cache correctness/security, scheduling/CLI,
  website/docs) were reproduced, fixed and covered by regression tests; see
  `independent-review.md`.
- Release-blocking `make test-warnings` passed locally for GCC and Clang;
  `make test-installer` passed. Gate 6A-R's Windows MinGW warning wall exposed
  one unused Windows-only parameter in `TaskRunner.cpp`; the final candidate
  adds `(void)spec;` under `#ifdef _WIN32` and is certified through the exact-
  commit 15-workflow + rehearsal set recorded in the external ledger.

## CI certification matrix on `c6cfa63d`

- v4.4/v4.5 cross-platform: **success** — Linux, macOS and Windows all ran the
  95-check portable suite (Windows success after platform-aware mode/cancel
  assertions; run [52689318130](https://github.com/nift-dev/nift/actions/runs/52689318130)).
- FreeBSD 14 amd64 build/regression: **success** (run [52689321903](https://github.com/nift-dev/nift/actions/runs/52689321903)).
- Init targets: **success** (run [52689325845](https://github.com/nift-dev/nift/actions/runs/52689325845)).
- Process hardening contracts: **success** (run [52689337552](https://github.com/nift-dev/nift/actions/runs/52689337552)).
- Checkpoint 10 cross-platform equivalence (Linux/macOS/Windows plus normalized
  compare): **success** on final rerun [52696238866](https://github.com/nift-dev/nift/actions/runs/52696238866) (an earlier run's macOS job
  was unassigned and runner-cancelled before starting; it was rerun, not counted).
- Packaging build-only matrix: **success** on final run [52695451149](https://github.com/nift-dev/nift/actions/runs/52695451149) (Linux
  x86_64/arm64, macOS x86_64/arm64, Windows, language packages).
- Runtime 2.0 cross-platform VM subset: **success** on run [52689344752](https://github.com/nift-dev/nift/actions/runs/52689344752)
  (Linux, macOS, Windows).
- Test integrity (run [52689341045](https://github.com/nift-dev/nift/actions/runs/52689341045)): **success** — static scan, i386
  compile/smoke, fast deterministic contracts, clean Linux `make -j2 test-all`,
  exclusive load-sensitive measurements, build-boundary proof, Ubuntu aggregate
  evidence and production binding gates (Go/C#/Node/Python) all passed. The
  macOS aggregate job was rerun after an unassigned-runner cancellation and
  succeeded (`163062452021`, completed 2026-12-30 09:35 UTC).
- Runner-capacity cancellations (unassigned macOS jobs) were rerun rather than
  reclassified as passes. Final green workflow runs on `c6cfa63d`:
  [52689318130](https://github.com/nift-dev/nift/actions/runs/52689318130), [52689321903](https://github.com/nift-dev/nift/actions/runs/52689321903), [52689325845](https://github.com/nift-dev/nift/actions/runs/52689325845), [52695451149](https://github.com/nift-dev/nift/actions/runs/52695451149), [52696238866](https://github.com/nift-dev/nift/actions/runs/52696238866),
  [52689337552](https://github.com/nift-dev/nift/actions/runs/52689337552), [52689344752](https://github.com/nift-dev/nift/actions/runs/52689344752), and [52689341045](https://github.com/nift-dev/nift/actions/runs/52689341045). Earlier duplicate runs
  `52689329485` and `52689333496` lost unassigned macOS jobs to runner capacity
  cancellation and were superseded by the green reruns, not counted as passes.

## Not completed / explicit deferrals

- Remote/distributed caching and distributed execution are deferred design
  extensions (`docs/TASKS.md` documents the versioned cache boundary and trust
  model).
- CPU/memory resource fields are scheduling estimates only; no OS memory-limit
  enforcement (`task-memory-budget-mb` is advisory).
- Task watch mode, JSON-generated dynamic graphs and critical-path scheduling
  are not implemented.
- Full Hugging Face Transformers CI migration is a separate post-release
  campaign; only the bounded Python/C++ agentic workflow was measured.
- Website documentation changes in `nift-dev.github.io` remain local,
  uncommitted and unpublished.
- No merge, tag, package publication or release note publication was performed;
  Operation 1.80 was not touched.
- Release preparation, artifact staging, website/Lab preparation and the
  release-manager exact-commit guard checklist are recorded in
  `release-preparation.md` and `distribution-preparation.md`.
