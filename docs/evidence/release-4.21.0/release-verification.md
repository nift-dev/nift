# Nift v4.21.0 release verification

## Release identity

- Release commit: `adce4c27ecf288fc12db2bd703cef23657564d91` on `main`.
- Annotated tag: `v4.21.0` object `51c1ae1d108e765f7e4622263d8e318dabd32517`.
- GitHub release: <https://github.com/nift-dev/nift/releases/tag/v4.21.0>
  (public, published 2026-12-25T09:14:32Z, five assets).
- Non-publishing rehearsal: run `51737942648` — success on the exact release
  commit (native extracted-archive smoke on Linux x86_64, macOS arm64, macOS
  x86_64 and Windows x86_64; all four archives, exact asset set and checksums).
- Tag-triggered Release workflow: run `51741372825` — its Linux, Windows,
  macOS arm64, warnings, package-ecosystem, version and preflight jobs passed,
  but the `macos-26-intel` job hung in `Build and smoke test` for over an hour
  and the run was force-cancelled; its `publish` job therefore never ran.
- Manual recovery: the four archives and `SHA256SUMS` from the successful
  exact-commit rehearsal bundle were downloaded, checksum-verified, extracted
  and smoke-tested, then published with the same `gh release create
  v4.21.0 ... --verify-tag --notes-file docs/evidence/release-4.21.0/release-notes-4.21.0.md`
  command the publish job uses. No workflow certification result was bypassed
  to build or validate the artifacts; all four platform archives came from the
  exact release commit and the rehearsal guard had already passed.

## Artifact checksums

```text
c47bad888549c7c5426ff3e7c97455b6ea32b823be4b1d331d2308b3331bc5e0  nift-4.21.0-linux-x86_64.tar.gz
c66158b828c6ead6c5da303365ca62ddd480eff78c498d0d452349a890cc7c47  nift-4.21.0-macos-arm64.tar.gz
3b37462d7a20412276902faceee541e4c524de40c34069db130add0d8088c150  nift-4.21.0-macos-x86_64.tar.gz
dcfa0bea7e10bbac5d819fc3fceadf51715ed272e01b9a4f7226f28b3e200878  nift-4.21.0-windows-x86_64.zip
```

The five public assets were separately downloaded from the published release;
`sha256sum -c SHA256SUMS` passed for all four archives. The Linux archive
reports `Nift v4.21.0` and passes `nift init`, named/full smoke build and
`nift status`. The public installer at <https://nift.dev/install> is
byte-identical to `packaging/install.sh`; a fresh `NIFT_VERSION=4.21.0` Linux
install through it installed and reported `Nift v4.21.0`.

## Exact-commit certification

All measurements and detailed tables are in
[`docs/evidence/v421-targeted-scaling/EXACT-FINAL-ADCE4C27.md`](../v421-targeted-scaling/EXACT-FINAL-ADCE4C27.md).

- Full `make -j4 test` on exact commit under `systemd --user` with disk-backed
  TMPDIR: **exit 0**; 51/51 Runtime 2.0 VM suites passed; clean identity
  `dirty=0` at `adce4c27`.
- Deferred load-sensitive suite run exclusively: **exit 0** (v4.4/v4.8 scaling,
  process capture, scripting perf, large-site scaling gates).
- `scripts/release_certify.py --jobs 8`: **29 passed, 0 failed, 0 skipped**.
- `scripts/test_integrity_check.py tests scripts`: **0 findings**.
- `make test-version-consistency`: **PASS** (`4.21.0`, Snap `4.21.0`).
- Targeted v4.21 suites: scaling 61 checks, modes 57, delta fault stress 24,
  portability 30; prior ASan/UBSan targeted passes; two independent reviews.
- Exact-final Natural History Museum benchmarks (agent and faithful, fresh
  Linode on the same snapshot, v4.20.0 vs final candidate): targeted single
  page fell from 16.54 s / 1.94 GiB to **0.192 s / 15.07 MiB** (agent) and from
  29.87 s / 3.13 GiB to **0.397 s / 14.89 MiB** (faithful); all sampled hashes
  and 1/10/100/1,000 genuine edit/revert checks passed. V5 metadata grows by a
  constant 24.1 B/page (agent 209,195,616 B -> 383,011,668 B; faithful
  727,940,645 B -> 901,756,700 B).

### Required pre-release GitHub Actions (exact commit `adce4c27`)

| Workflow | Run | Result |
|---|---|---|
| Process hardening contracts | 51679330259 | success |
| Init targets | 51679335598 | success |
| Performance regression guards | 51679340792 | success |
| Hosted certification diagnostic | 51679345252 | success |
| Gate 6B bytes value semantics | 51679349539 | success |
| Checkpoint 10 cross-platform equivalence | 51679355951 | success |
| Stage-1B identity native certification | 51679361897 | success |
| Gate 6A-R vendored libffi | 51679366972 | success |
| v4.4/v4.5 cross-platform | 51679371622 | success |
| packaging matrix | 51679375693 | success |
| Test integrity guards | 51679379874 | success |
| FreeBSD | 51679383665 | success |
| Homebrew | 51679396982 | success |
| Snap | 51679388622 | success |
| Deep guards | 51679393020 | success |

These runs all passed on the exact release commit; macOS runner-allocation
cancellations required retries during the campaign. A later duplicate dispatch
cycle caused by the main-branch push was removed after verifying the original
exact-commit green runs and rehearsal remained the latest evidence; no code or
test changed between them.

## Documentation and labs

- nift.dev source commit `fc09855766b383f626ea46833cf2da267f48d120`, generated
  public site commit `2afc006ead09c0eef3933b2ddb7941bb5126010c`; live
  <https://nift.dev/docs/changelog.html>, installing and incremental-builds
  pages verified to report v4.21.0 and the targeted-build fast path.
- lab.nift.dev source commit `9114e76b3cb8179175365f887824eb0cca6a38c2`,
  public site commit `46fbe23a101a9e47c4dae31f1ef1fd1501f605e3`; live Natural
  History Museum report verified to include the exact v4.21.0 candidate tables
  and metadata trade-off.
- V5 metadata compatibility: v4.20 V2 caches upgrade on first full open;
  unreleased v3/v4 development-snapshot caches are rejected and regenerated.

## Infrastructure and remaining distribution follow-up

- Final benchmark Linode `114713086` (`g6-standard-6`, Sydney) was deleted;
  the account Linode list was verified empty after deletion. All generated
  smokes used the verified public artifact; no test fixture or raw archive was
  committed.
- Manual Chocolatey v4.21.0 submission completed on 2026-12-25: workflow run
  `51773970433` on `main` `db362c81` used the official Windows release archive
  (SHA-256 `dcfa0bea...` verified), packed `nift.4.21.0.nupkg`, and pushed it
  to `https://push.chocolatey.org/`. The community package page is HTTP 200 at
  **Pending automated review** (validation, verification and scan pending;
  not approved). The downloadable package SHA-256 is
  `435881f2d77cfca6eead92ca5a28d748f66b4b8c3aaaee211bfa382dd8d06dc3` and
  embeds the matching v4.21.0 URL and checksum. See
  [`chocolatey-submission.md`](chocolatey-submission.md). This is submitted,
  not approved/publicly installable.
- Remaining release-only distribution follow-up: Homebrew formula/version
  propagation, Snap Store edge/stable promotion and post-publication channel
  verification (left untouched here). The release workflow intentionally stops
  after the GitHub release; do not infer package-manager availability from this
  publication.
