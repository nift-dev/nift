# Nift v4.20.0 release verification

## Release identity

- Release commit: `5e64ee87735c25f991770c3750d883ff372bbc40` on `main`.
- Annotated tag: `v4.20.0` object `0afbb87c304103e1cd89c460dec888421004e62c`.
- GitHub release: <https://github.com/nift-dev/nift/releases/tag/v4.20.0>
  (public, complete, five assets).
- Release workflow: run `51179814574` — success after rerunning a cancelled
  macOS-arm64 build; publish and all three public-installer smoke lanes passed.
- Non-publishing rehearsal: run `51174600973` — success (all four archives,
  exact asset set, checksums, notes presence and pre-release guard).
- Local certificate: Linux release certification 28/28 passed on the exact
  release commit; `test-host-seam`, CP01, CP03, host-deps, upgrade compatibility
  and ASan/UBSan sanitize passed. Final CP01 full-build syscall total was 37,201
  (budget 41,215); CP03 kept `getdents=4` with unchanged `stat`/`openat` pins.

## Changes relative to v4.19.0

- Directory-fd cache correctness: lifecycle generation invalidation across
  all thread-local caches at project open/reset and Engine render boundaries;
  full-path fallback when cached operations fail; invalidation after cached
  fallback success and after Nift-side directory moves; cache lifecycle
  regression coverage in `tests/host_seam.cpp`.
- C++17 portability: `shared_ptr::use_count() != 1` replaces deprecated
  `shared_ptr::unique()` while preserving copy-on-write ownership.
- CP03 calibration: `getdents=4` for the two intentional no-op directory scans,
  matching official v4.18.0 and v4.19/v4.20 evidence; other pins unchanged.
- Release guard: `scripts/check_release_certification.py` fail-closed exact-SHA
  checks in `rehearse` and `publish`, requiring all maintained pre-release
  workflows and a successful same-commit rehearsal before publication.
- Certification harness portability: async-memory test pin to its documented
  8 MiB worker stack (GitHub Ubuntu 26.04 default is 16 MiB) and interleaved
  median trials for the two scaling gates; thresholds and runtime semantics
  unchanged.

## Artifact checksums

```text
8e553fcd559757a136ee124a912a464640cffc7d1957c2b208d8cd253b888f0e  nift-4.20.0-linux-x86_64.tar.gz
2f0e3504f1f0bff9cbf2737a97be74639e6f6571e913069dd5fc628874073068  nift-4.20.0-macos-arm64.tar.gz
86d2e1154350a3b65bd6b0ff094c095eb3cdf4921f22c6c785eb29c714e799c0  nift-4.20.0-macos-x86_64.tar.gz
9aca62489519542a73bb6ebd7475b9e52e207d758fd378d929040ef78698c6e6  nift-4.20.0-windows-x86_64.zip
```

`sha256sum -c SHA256SUMS` passed for all four downloaded public assets. Fresh
Linux extraction reports `Nift v4.20.0`; `init`/`build`/`status` and the
help-like/unknown-command diagnostics passed. Windows ZIP and macOS archives
contain the executable, README, LICENSE and THIRD_PARTY_NOTICES.

## Certification workflow table (exact commit `5e64ee87`)

| Workflow | Run | Result |
|---|---|---|
| Local release certification (28 targets) | `v420-work/linux-cert-summary.json` | pass 28/28 |
| [Release artifacts rehearsal](https://github.com/nift-dev/nift/actions/runs/51174600973) | `51174600973` | success |
| [Process hardening contracts](https://github.com/nift-dev/nift/actions/runs/51132883598) | `51132883598` | success |
| [Init targets](https://github.com/nift-dev/nift/actions/runs/51132892766) | `51132892766` | success |
| [Performance regression guards](https://github.com/nift-dev/nift/actions/runs/51132903509) | `51132903509` | success |
| [Hosted certification diagnostic](https://github.com/nift-dev/nift/actions/runs/51132910857) | `51132910857` | success |
| [Gate 6B bytes value semantics](https://github.com/nift-dev/nift/actions/runs/51132919008) | `51132919008` | success |
| [Checkpoint 10 cross-platform equivalence](https://github.com/nift-dev/nift/actions/runs/51132929124) | `51132929124` | success after macOS-runner retry |
| [Stage-1B identity native certification](https://github.com/nift-dev/nift/actions/runs/51132939311) | `51132939311` | success after macOS-runner retry |
| [Gate 6A-R vendored libffi](https://github.com/nift-dev/nift/actions/runs/51132950188) | `51132950188` | success after macOS-runner retry |
| [v4.4/v4.5 cross-platform](https://github.com/nift-dev/nift/actions/runs/51132960739) | `51132960739` | success |
| [packaging matrix](https://github.com/nift-dev/nift/actions/runs/51132969467) | `51132969467` | success |
| [Test integrity guards](https://github.com/nift-dev/nift/actions/runs/51133252232) | `51133252232` | success |
| [FreeBSD](https://github.com/nift-dev/nift/actions/runs/51132804795) | `51132804795` | success after runner retry |
| [Homebrew validation](https://github.com/nift-dev/nift/actions/runs/51132978566) | `51132978566` | success (pre-tag `source_commit`) |
| [Snap non-publishing validation](https://github.com/nift-dev/nift/actions/runs/51132987964) | `51132987964` | success |
| [Deep guards](https://github.com/nift-dev/nift/actions/runs/51132997655) | `51132997655` | success |
| [Release artifacts tag workflow](https://github.com/nift-dev/nift/actions/runs/51179814574) | `51179814574` | success |

Exact-commit guard excluded, with rationale: `Release artifacts` (handled as
the separate rehearsal plus tag workflow), `Chocolatey` (manual post-release
submission), `Promote completed Snap builds` (human-controlled continuation),
`Distribution verification` (post-release external-channel check), `Large-site
performance certification` (closed benchmark campaign), Runtime 2.0 branch
subset certification workflows, historical feature-specific native
certification workflows (`Lambda metadata`, `Scalar S0 numeric AST`, `Compact
Number sorting`, `Template P0`), and the retained v4.0.12 Chocolatey local
install diagnostic.

## Test integrity investigation

Two pre-existing test-harness assumptions were exposed by the current GitHub
`ubuntu-latest` Ubuntu 26.04 runner:

1. `tests/runtime2/async_memory.py` default-environment depth-400 case:
   Ubuntu 26.04 has a 16 MiB stack limit (older Ubuntu 24.04 has 8 MiB), and
   under the default allocator a worker allocation can fail with the documented
   Internal `std::bad_alloc` path before thread creation fails. A temporary
   GitHub diagnostic built the candidate, `f04c380d` and published v4.19.0;
   all three exhibit the same result on the 16 MiB runner, and all three return
   `parallel task resources exhausted` when the documented 8 MiB stack
   assumption is pinned. A matching Linode Ubuntu 24.04 probe and repeated
   4-CPU local tests confirmed this is pre-existing and nondeterministic, not a
   v4.20 regression. The test now pins `RLIMIT_STACK=8 MiB`; production Runtime
   2.0 behavior and expected diagnostics are unchanged. Evidence:
   `async-memory-runner-stack.md`.
2. `benchmarks/typed_content_scaling.py` and
   `benchmarks/project_dependency_scaling.py` used one wall-clock sample under
   parallel `make -j2 test-all`; a transient runner spike produced false 8.7x
   ratios in two runs. Three interleaved trials with medians retain both 8x
   thresholds and both build sizes; an actual quadratic curve remains ~16x.
   Evidence: `scaling-gate-measurement.md`.

## Distribution

- GitHub release: public and complete; all four archives and `SHA256SUMS`
  independently downloaded and checksum-verified.
- Public installer: `https://nift.dev/install` byte-identical to
  `packaging/install.sh`; all three `installer-public-smoke` lanes passed on
  the final release run.
- Chocolatey: run `51189399667` successfully staged, packed and pushed
  `nift.4.20.0.nupkg` to `https://push.chocolatey.org/`. The package contains
  version `4.20.0`, the Windows release URL and SHA-256
  `9aca62489519542a73bb6ebd7475b9e52e207d758fd378d929040ef78698c6e6`;
  public package page is 200 and feed status is `Submitted` / pending automated
  review. Distribution verification's Chocolatey fresh-install job succeeded
  on Windows (`choco install nift --version 4.20.0`).
- Homebrew: pre-release source validation passed on the exact candidate; public
  formula currently reports `4.19.0`; automatic propagation remains pending.
  No manual formula edit/PR was made.
- Snap: non-publishing validation passed; promotion was not dispatched and no
  channel was changed. Store API shows edge `4.20.0` on arm64/ppc64el/s390x
  (amd64 edge still `4.19.0`; stable remains `4.18.0` on the main arches).
- Distribution verification run `51189841171` is a post-release external
  status check: GitHub release Linux/Windows/macOS-x86 passed, Chocolatey
  passed, Homebrew and Snap stable fail strict assertions while those public
  channels lag, and macOS-runner jobs were affected by runner availability.

## Websites and preservation

- nift.dev public generated commit `ade2466ad6574568631e95c814459c38fb5f524e`;
  source `stage` commit `0ed797864e8001d7c91f9c722db81994ddd56910`.
- Homepage `.home-release` promotional panel was removed with its dead CSS;
  live desktop 1280 px and mobile 390 px checks show no panel, no horizontal
  overflow, and natural hero-to-`home-closing` transition. Installing and
  changelog pages report v4.20.0.
- Lab benchmark preservation: no benchmark was rerun and no lab measurement
  was relabelled. `nift-experiments/lab-evidence` remains at
  `c91201894b7f20dca1d0dd9dd8d4efce68ffc616`; lab public/source remain
  `0410258`/`f6713c7` (plus unchanged migration addenda); all v4.19 canonical
  data/graphs remain intact.

## Closure

- No campaign Linodes remain: the diagnostic probe Linode `114513423` was
  deleted (HTTP 404) and Linode API list returned `[]`.
- Remaining genuine limitations: the pre-existing v4.19 large-project memory
  and incremental-time concerns remain out of scope for this corrective
  release; template prepared-reuse and concurrency small-cell variance remain
  as recorded; Homebrew/Chocolatey moderation/Snap stable/edge propagation are
  external.
