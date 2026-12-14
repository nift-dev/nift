# Nift v4.14.0 release verification

Certified production candidate: `49dff6dd18fb39d9f681d0f4883ee00ae35699e8`
Tree: `678d4b594df90c4fee84f9f9da701f2917f35d9d`
Final release-readiness commit: `2e0d3425` (documentation/evidence only on top
of the certified production candidate)
Branch: `runtime-2-diff-cert`
Version: `4.14.0` (executable and Snap metadata)
C ABI: `1.4` (unchanged)

This candidate is a release candidate. No merge, tag, publication or public
benchmark update was performed.

The certified production candidate is `49dff6dd`. The exact-candidate
release rehearsal was run on `2e0d3425`; later commits are
documentation/evidence only and do not change the executable or archives.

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

## Release blockers and limitations

- No merge to `main`, tag, GitHub release, Snap promotion, Chocolatey
  submission, Homebrew check or public benchmark publication is authorized by
  this report. Stop for owner authorization.
- The NRS external contract needs the v4.14.0 `run` update described above.
- The FreeBSD `vm_host_memory` stdin case is a measured 72 MiB RSS boundary
  with a documented re-run; no runtime memory change is claimed.
- No new numerical performance claims. The established performance acceptance,
  including the 389-instruction array-set reference, is unchanged.
- Windows named-task argument restrictions remain as documented (embedded
  double quotes, `%`, `!` and line breaks are refused); no unrestricted
  forwarding is claimed.
