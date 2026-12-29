# v4.25.0 candidate verification record

Status: **checkpoint candidate ready for independent review** — not
release-certified. Self-review/verification is not independent certification.

Candidate binary (Linux x86_64 clean rebuild):
`bbd351cdfab7fbaf0b834e9ebf16a0cbb38d8d8b172133d599b812eafa8eaba3`.
i386 binary: `e6d9402a74cd11fc9eaa87ccf9368662f53219a24afd1ac8f575ce5874668854`.
Version consistency: executable and Snap metadata `4.25.0`.

## Verified in this candidate

- Fresh `make clean && make -j8 nift` succeeds (one pre-existing glibc fortify
  warning in `FileSystem.cpp`; no new warnings; no `comm` ordering warning).
- Task-runner suite `tests/v425_task_runner.py`: **557 checks, 0 failures**
  (Linux x86_64 and Linux i386) covering config/legacy compatibility, graphs,
  scheduling, dry-run/explain, cache correctness, corruption/security,
  shared/worktree dedup, cache management/auto-prune, cancellation/lock waits,
  website isolation, ad-hoc adversarial tests and multi-process stress.
- `tests/commands_smoke.sh`, `tests/config_validation.sh`,
  `tools/rt-vm/legacy_names.py --check`, `check_version_consistency.py`: pass.
- Website regression suites: `test-build-recovery` (including randomized
  interruption), `test-v424-cancel-resume`, `test-v424-cancel-smoke`,
  `test-v424-memory-regression`, `test-v424-targeted-scaling`,
  `test-v422-hybrid-exp`, `test-v422-targeted-validation`,
  `test-v422-template-plan`, `test-v422-template-emission`,
  `test-v422-tracking-registry`, `test-v422-tracking-overlay`,
  `test-v422-template-vm`, `test-v422-tracked-cache-compat`,
  `test-v423-authoritative-fast`, `test-large-site-performance` (including
  large-site incremental scaling gates), `test-control-flow`,
  `test-template-optional`, `test-init-targets`, `test-init-migration`,
  `test-v419-consolidated-metadata`, `test-v421-targeted-metadata` — all pass.
- Earlier focused batch passed: `test-content`, `test-comments`,
  `test-contracts`, `test-json`, `test-runtime-value`, `test-requirements`,
  `test-path-safety`, `test-metadata-safety`,
  `test-incremental-modified-immediate`, `test-v41-certification`,
  `test-v42-language`, `test-v42-struct`, `test-v43-language`,
  `test-zero-mutation`, `test-ownership-concurrency`,
  `test-runtime2-vm-corpus`, `test-runtime2-process-capture`, `test-rt-lint`.
- Website syscall isolation audit: identical 82 file syscalls for v4.24/v4.25;
  zero task-cache/state references; see `website-isolation.md`.
- Temporary Linode benchmark evidence (300 paired blocks, all CIs <=2%) and
  bounded real-world workflow evidence are in `benchmark.md` and companion JSON.
- Linux i386 build via bwrap/rootfs: clean compile (0 warnings), 24-check
  website/language smoke, and 557-check task-runner suite pass. Logs:
  `i386-build.txt`, `i386-smoke.txt`, `i386-task-tests.txt`.

## Not completed / outstanding before release

- Native macOS, Windows (MSVC/MinGW) and FreeBSD builds/tests were not run;
  Windows-specific quoting/locking/process paths remain uncompiled here.
- Full GitHub Actions certification matrix and independent architecture,
  cache-security and website-regression reviews are outstanding.
- `make test-rt-value` heavy property/regression binaries did not finish within
  the available local run window (`value-unit` 83 checks passed; remaining
  binaries timed out); no task-runner or website source in those paths was
  modified, but the full `test`/`certify` matrix should be completed in CI.
- Remote caching/distributed execution are documented deferrals, not implemented.
- Manual competing-tool coverage: Make and Ninja measured; Turborepo, Nx, Just,
  Task and Bazel were unavailable on the temporary host.
- Full Hugging Face Transformers CI migration remains a separate post-release
  session; only the bounded Python/C++ agentic workflow was measured here.
