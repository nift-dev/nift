# v4.25.0 distribution preparation (non-publishing)

This records the prepared release channels and the exact approval-gated steps to
run after the release manager freezes and authorizes the candidate. Nothing
here publishes, tags or mutates a Store/channel.

## Version and package metadata

- `src/CLI.cpp` reports `Nift v4.25.0`.
- `snap/snapcraft.yaml` version `4.25.0`; `docs/guarantees/registry.json`
  development version `4.25.0`.
- Chocolatey and Homebrew templates intentionally use `__VERSION__` /
  `__CHECKSUM64__` placeholders; no release checksum is committed.
- `scripts/check_version_consistency.py --expected 4.25.0` passed.
- `scripts/check_release_certification.py --self-test` passed.

## GitHub release artifacts

- Release notes body: `docs/evidence/release-4.25.0/release-notes-4.25.0.md`.
- Local Linux rehearsal archive:
  `v425-work/release-4.25.0/nift-4.25.0-linux-x86_64.tar.gz`,
  SHA-256 `039b1b527e10f5b3c77ff11557fde560d43ed294b2f2dc12734bbd698d88de6e`;
  contents `nift`, `README.md`, `LICENSE`, `THIRD_PARTY_NOTICES.md`; extracted
  `version/init/build/status` smoke passed.
- Native packaging matrix on certified source
  [52695451149](https://github.com/nift-dev/nift/actions/runs/52695451149)
  built and clean-consumer-smoke-tested all five native targets and language
  packages. Artifact metadata is recorded in `artifacts.json`.
- Final versioned archives
  (`nift-4.25.0-{linux-x86_64,macos-arm64,macos-x86_64}.tar.gz`,
  `nift-4.25.0-windows-x86_64.zip`, `SHA256SUMS`) are produced by
  `.github/workflows/release.yml` on the authorized tag/rehearsal. Before tag:
  dispatch `Release artifacts` with `version=4.25.0` on the frozen exact commit;
  it builds the archives, runs extracted-archive smokes, checks the public
  installer and records checksums. Do not reuse the local Linux rehearsal
  archive as a public asset; the workflow output is authoritative.
- The release workflow also runs `make test-warnings` (GCC + Clang) and the
  12-module package-ecosystem contract, which must pass on the exact commit.

## Homebrew

- Template: `packaging/homebrew/nift.rb.in` (version/url/sha derived).
- Before the tag, dispatch `.github/workflows/homebrew.yml` with
  `version=4.25.0` and `source_commit=<frozen 40-char commit>`; it builds and
  tests the formula on macOS arm64 and Linux x86_64 from the exact candidate
  source archive and uploads `nift-homebrew-{macos-arm64,linux-x86_64}` formula
  artifacts. Do not open a manual homebrew-core bump PR: Homebrew automation
  owns ordinary updates (see `packaging/homebrew/README.md`).
- After publication, verify the public formula reports 4.25.0 and that
  `brew install nift` / `nift version` works on a clean runner.

## Chocolatey

- Templates: `packaging/chocolatey/` (no manual edits).
- This is a manual post-release channel. After the GitHub release exists and
  the Windows archive checksum is live, dispatch `.github/workflows/chocolatey.yml`
  with `version=4.25.0`. The workflow downloads
  `nift-4.25.0-windows-x86_64.zip`, verifies the executable reports 4.25.0,
  computes the SHA-256, packs `Nift.4.25.0.nupkg` and submits it only if the
  `CHOCOLATEY_API_KEY` repository secret is configured.
- Record the submission run and pending/approved moderation status separately;
  a submitted package is not approved. Use `resubmit=true` only for an explicit
  same-version moderation replacement decision.

## Snap

- Recipe: `snap/snapcraft.yaml` version `4.25.0`, classic confinement.
- Run non-publishing `.github/workflows/snap.yml` on the frozen exact commit
  (amd64 + arm64 builds and pinned Snapcraft preflight); no Store credentials
  are used. Verify the recipe version matches `src/CLI.cpp`.
- Connected Launchpad/Store builds publish `latest/edge`; after inspecting the
  build records, maintainer promotion uses `.github/workflows/snap-promote.yml`
  in read-only `status` mode first, then explicit `promote=true` candidate and
  stable modes per `PACKAGING.md`. `packaging/snap_release.py` enforces required
  architectures (amd64, arm64, armhf, ppc64el, s390x; riscv64 best-effort) and
  previous-stable rollback snapshots. Never promote by Store metadata alone
  without checking executable identity.

## Website and Lab publication

- Prepared local source changes are listed with hashes in
  `website-lab-preparation.md`; both were built with the certified candidate
  and remain uncommitted/unpublished.
- Publish nift.dev and Lab only after release approval and in the established
  generated-before-source order (`nift-dev.github.io` public `main` before
  source `stage`; Lab public/deployment branch separately), then verify live
  routes, `/install` byte identity, sitemap/agent surfaces and cache-busted
  release pages. Update `docs/handover/PENDING-WEBSITE.md` on publication.
