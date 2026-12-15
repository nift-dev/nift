# Nift v4.14.0 release verification

Certified production candidate: `49dff6dd18fb39d9f681d0f4883ee00ae35699e8`
Tree: `678d4b594df90c4fee84f9f9da701f2917f35d9d`
Final release-readiness commit: `2e0d3425` (documentation/evidence only on top
of the certified production candidate)
Branch: `runtime-2-diff-cert`
Version: `4.14.0` (executable and Snap metadata)
C ABI: `1.4` (unchanged)

Published release: **v4.14.0**, annotated tag object
`49485e8dfde234ed5fdd6a1e56b5eb4910553f50`, peels to release commit
`b748a5d639cd7f22bea00c3efe914c0fe823934b` on `main`.
Release URL: <https://github.com/nift-dev/nift/releases/tag/v4.14.0>.

The certified production candidate is `49dff6dd`. The exact-candidate
release rehearsal was run on `2e0d3425`. Post-publication CI stabilization
commits through source head `44659245` are test, build and dead-mutant-hook
cleanup only; no executable runtime behavior changed and the published tag,
release commit and archives are unchanged.

## Published release

- Release workflow run `49311889546` on `b748a5d6`: **success** after re-running
  an infrastructure-cancelled macOS arm64 job. `publish` succeeded and all
  three `installer-public-smoke` jobs passed.
- Published assets (exactly five): `nift-4.14.0-linux-x86_64.tar.gz`,
  `nift-4.14.0-macos-arm64.tar.gz`, `nift-4.14.0-macos-x86_64.tar.gz`,
  `nift-4.14.0-windows-x86_64.zip` and `SHA256SUMS`; `sha256sum -c` passes.
- Actual published SHA-256 (not the rehearsal hashes):

```text
2b40bf7a8b70a7a9bd1dddfbacceeea72a91cc4369881663f50f4be82c07232b  nift-4.14.0-linux-x86_64.tar.gz
2102a0d308e18089573a2cccf7332241a3a423769f117cedae18f61522e01f8e  nift-4.14.0-macos-arm64.tar.gz
28643de95657778521d296e667403db57757a0cc1b0e7749f29d23eabad3da67  nift-4.14.0-macos-x86_64.tar.gz
ded4269affb7766efb9e1127b6566d9cabb1676c01201b6d2e242038d8f8ef6e  nift-4.14.0-windows-x86_64.zip
```

- The published Linux archive was extracted fresh: `nift version` reports
  `Nift v4.14.0`; `about` and `commands` are correct; conventional
  `fn name(args)` declarations, `nift run` listing/execution/failure/script
  non-execution, a Runtime 2 script, and a fresh website build all pass.
- Published-binary external contracts: updated NRS
  `6ca52c6e71c22c05e2bcb8f97813d17c6fda6501` **94/94** on the legacy channel
  with the staged embedding prefix; PRS `1da43659` **12/12**.
- Live public installer `https://nift.dev/install` is byte-identical to
  `packaging/install.sh` (`a98bdf72...`) and installed `Nift v4.14.0` into a
  clean temporary directory.
- Website: generated `public/main` `d8d0009`, source `stage` `e2c0564`; live
  pages report v4.14.0 and include the new commands, runtime and processing
  documentation.
- Distribution verification `49335783444` on the published release: all four
  GitHub-release platform checks passed (macOS arm64 re-ran after an
  infrastructure cancellation); Snap, Homebrew and Chocolatey checks were
  intentionally skipped in that run.
- Distribution channels: Chocolatey workflow `49328374596` published the
  package submission (pending external moderation; not public availability).
  Snap workflow `49328389845` passed the non-publishing amd64/arm64 builds and
  toolchain preflight; Store promotion remains manual/pending. Homebrew
  workflow `49492483067` on final source head `44659245` passed the macOS
  arm64 and Linux x86_64 formula builds (the earlier Linux mixed-configuration
  failure is fixed; an intermediate run `49358372899` also passed both).

## Post-publication CI stabilization (2026-12-15)

Source `main` head for the completed stabilization is
`446592453beb4f5f9ecdca3275e834682043f6a9`; the final commit after the listed
source/workflow runs is documentation/evidence only. The immutable `v4.14.0`
tag object `49485e8dfde234ed5fdd6a1e56b5eb4910553f50`, release commit
`b748a5d639cd7f22bea00c3efe914c0fe823934b` and five published assets were not
changed. No production runtime behavior changed after certification;
**v4.15.0 is not required**.

The stabilization commits reconcile stale test expectations with the certified
R6/R8/R9 behaviour, repair build/packaging/CI procedures, calibrate the
FreeBSD host-memory test ceiling (76 MiB process ceiling within the approved
32 MiB allowance; Linux/macOS remain 72 MiB; no runtime memory change), pin
reviewed exact-source diagnostics, and remove dead VM mutation hook M10 after
the 2026-12-13 owner decision retired its scalar-only path-kind condition.

Push-triggered workflows on `44659245` — all **success**:

- Test integrity guards `49470477720` (including the clean parallel
  `make -j2 test-all`, exclusive load-sensitive measurements and the
  non-destructive build-boundary proof)
- FreeBSD `49470477699`
- Checkpoint 10 cross-platform equivalence `49470477668`
- v4.4/v4.5 cross-platform `49470477617`
- Gate 6B bytes value semantics `49470477750`
- Gate 6A-R vendored libffi `49470477754`
- Init targets `49470477746`
- packaging matrix `49470477634`
- Process hardening contracts `49470477675`
- Performance regression guards `49470477858`
- Hosted certification diagnostic `49470477606`

The failing tests reconciled for the aggregate were v4.8 comparison parity,
file-mode copy/move equality, the cp12c R6 probe, the CP01 syscall depth
control and the certification-guard skip-phrase inventory. CP01 now tolerates
the observed one-syscall `munmap` variance in the raw total while requiring
every path-relevant counter exactly; R3 and generated-diagnostic approvals are
exact source-hash pins, and the R3 generator now includes the mutation gate's
seed-3 run. The live VM mutation gate passes unmutated and rejects all ten live
mutants (M10 retired; its hook was behaviorally identical to production).

Exact-head manual verification on `44659245` after the push runs:

- Homebrew v4.14.0 `49492483067`: **success** — version consistency, macOS
  arm64 and Linux x86_64 formula build/test. The earlier Linux
  mixed-configuration failure is fixed.
- Stage-1B identity native certification `49492488699`: **success** — Linux,
  macOS and Windows.
- Deep guards `49492555309`: **success** after re-running the parser-fuzz job,
  whose first attempt hit a 10 s sanitizer timeout on `interpolation-1m`; all
  eight jobs then passed (sanitized parser fuzz and core lifecycle, watch
  endurance, incremental equivalence, checkpoint 6 integration, package
  ecosystem contract, warnings-as-errors, independent NRS 94/94).

Distribution verification `49335783444` remains the latest run against the
unchanged published release. Independent review of the post-publication diff
found no correctness regression and confirmed v4.15.0 is not required.
Non-blocking follow-ups recorded by that review: the `vm_mutation_gate.py`
docstring still lists retired M10/M12; the R6 probe pin lacks a missing-probe
check; `syscall_depth_control.sh` does not check `counts()` exit status and
`run_optional77` does not set `fail` on a `mktemp` failure; the v4.8
non-callable R6 test uses substring checks rather than exact output.

The competitive benchmark campaign in
`docs/evidence/benchmark-v4.14.0/PLAN.md` remains deferred; no paid
infrastructure was provisioned and no competitive results were published.

## Pre-tag gates

Release artifacts rehearsal 4.14.0: PASS — run 49293141021 — candidate SHA 2e0d3425bda749bc65692470a793c5d5d6fe4e87

- Deep guards run `49308292930` on `c71bc2c4`: all eight jobs PASS — parser
  fuzz (sanitized), sanitized core lifecycle, watch endurance, incremental
  equivalence, checkpoint-6 shared-data integration, package ecosystem
  contract, first-party warnings and the independent NRS contract.
- Independent NRS `6ca52c6e71c22c05e2bcb8f97813d17c6fda6501` (runtime-2):
  **94/94** modules PASS on the legacy channel (`NIFT_VM=0`) with the staged
  embedding prefix; the v45/v46 named-task contract update is included.
- Package ecosystem contract: PRS `1da43659`, **12/12** modules PASS.
- First-party warnings: GCC and Clang, zero warnings.
- Website: generated `public/main` commit `d8d0009`, source `stage` commit
  `e2c0564`; the live site reports v4.14.0, the new commands/runtime docs and a
  byte-identical public installer (`a98bdf72...`).

## Certification

All four platforms are green on the exact candidate:

- Cross-platform run `49269797167` (Linux/macOS/Windows): all jobs success.
  Subsets: Linux 96/0 failed, macOS 93 run/3 excluded/0 failed, Windows 77
  run/19 excluded/0 failed; Windows native named tasks, invocation contract and
  subset make targets passed.
- FreeBSD 14.5-RELEASE amd64 run `49280678562`: guest status `0 0`; inherited
  regression PASS 37/FAIL 0; Runtime 2.0 subset PASS 93/FAIL 0/EXCLUDED 3; all
  five independent make gates passed.
- Full evidence: `docs/runtime-2/evidence/cross-platform-20261214.md`.
- Value destruction: `test-rt-value` property/sanitizer/build-allocation
  sweeps pass; repair `a3731594`, independently reviewed.
- Windows native named tasks: `docs/runtime-2/evidence/windows-named-tasks-20261214.md`.

An earlier FreeBSD run of the same candidate (`49269784580`) failed only the
borderline 72 MiB `vm_host_memory/stdin-50m-refused` RSS ceiling (the refusal
was correct); the re-run passed. This is recorded as a measurement boundary,
not a semantic failure.

## Local certification gates

On the candidate tree, run as the ordinary user with a clean worktree:

- `make test-rt-vm` — integrated Runtime 2.0 suite passed.
- `make test-rt-value` and `make test-rt-value-sanitize` — value layer,
  destruction and allocation-failure gates passed.
- `make test-embed`, `make test-v45-ffi` — embedding and FFI gates passed.
- `make test-runtime2-certification-guard` — passed without the full-campaign
  preflight environment.
- `make test-runtime2-packages` — 831 checks, 0 failed.
- `make test-runtime2-b5` — 141 fixtures passed after reconciling the 14 stale
  `u6` session transcripts (shared-reference/session semantics).
- `make test-runtime2-safety` and the safety mutants — 1163 cases, 0 failures
  after reconciling `k_map_get_object_param`.
- `make test-warnings` — zero first-party GCC and Clang warnings.
- `make test-rt-op-admission-unit` — 5227 checks, 0 failures.
- PRS `1da43659`: 12/12 package regression modules passed locally, including
  the curl facade and sqlite combined path.
- NRS `6ca52c6e71c22c05e2bcb8f97813d17c6fda6501` (runtime-2) on the legacy
  channel (`NIFT_VM=0`) with the staged embedding prefix: **94/94 modules
  pass**. The v45/v46 contracts were updated for v4.14.0: `nift run` is the
  named-task command, script paths are not wrappers, and `sh` remains removed.
  The historical NRS modules are a legacy-channel contract; the default
  Runtime 2.0 VM is not the NRS runner for this release.

## Non-publishing release rehearsal — run `49293141021`

All jobs succeeded on `2e0d3425` (the macOS arm64 job was re-run after an
infrastructure cancellation; the earlier rehearsal `49269809907` on `49dff6dd`
passed the same gates):

- version consistency: executable `4.14.0`, Snap metadata `4.14.0`;
- first-party warnings as errors (GCC and Clang);
- package ecosystem contract (12/12) against the recorded clean package
  sources;
- Linux x86-64, macOS arm64, macOS x86-64 archive builds and extracted-archive
  smokes;
- Windows x86-64 archive build;
- installer and public-installer preflights;
- non-publishing rehearsal of the four archives.

Recorded package sources (`package-sources.json` artifact) pin the 19 official
package repositories to the commits used by the rehearsal; the curl facade is
`nift-packages/curl@1d615772e887255c3d93cec13143609bab4f6d09`.

### Archive hashes

```text
6a70c2585775c3122964f9c007e82b9a28d2edc6ea31f0a0eb2f67b500de3b3a  nift-4.14.0-linux-x86_64.tar.gz
0c58b3c9568a497177a6219259d429f0d2dcdf96153f3bbfeab6c42fe583d547  nift-4.14.0-macos-arm64.tar.gz
0429f0e8f69094acc7345d7cfaf3aa41ce7e694f26bbe74fa18628401f102024  nift-4.14.0-macos-x86_64.tar.gz
5be8ba1fe01112eb3e6bde0ccc90d35bdfb1801ca544b8cebfebf51bf961a6f0  nift-4.14.0-windows-x86_64.zip
```

## Release status and limitations

- The GitHub release is published. The immutable tag must not be moved or
  force-pushed. No production behavior change was made after certification;
  post-publication changes through `44659245` are test/build/dead-mutant-hook
  cleanup only, and the published assets are unchanged.
- The updated NRS contract is pinned and passing (94/94). PRS is 12/12.
- Distribution propagation is external to the GitHub release: Chocolatey is
  submitted and pending moderation; Snap Store promotion is manual/pending
  (the non-publishing builds passed); the Homebrew formula passed on macOS
  arm64 and Linux x86_64 in run `49492483067` on the final source head. None
  of these is represented as already publicly available merely because a
  submission or build succeeded.
- The FreeBSD `vm_host_memory` stdin case is a measured 72 MiB RSS boundary
  with a documented re-run; its process test ceiling is 76 MiB on FreeBSD
  within the approved 32 MiB allowance (Linux/macOS remain 72 MiB); no runtime
  memory change is claimed.
- No new numerical performance claims. The established performance acceptance,
  including the 389-instruction array-set reference, is unchanged. Competitive
  benchmarks are the next campaign and are not published here.
- Windows named-task argument restrictions remain as documented (embedded
  double quotes, `%`, `!` and line breaks are refused); no unrestricted
  forwarding is claimed.
