# Nift v4.16.0 release verification

Certified candidate implementation source: `caf0cb98756b7f3db96733adc009411f935cb18e`
Final release commit: `fb738461755837f728704631cee6bbd68b17fa61`
Tag: `v4.16.0`, annotated tag object `cd0578a7e701724d6196c8c602a414d54ff72fd7`, peels to `fb738461755837f728704631cee6bbd68b17fa61`.
Published release: **v4.16.0**, <https://github.com/nift-dev/nift/releases/tag/v4.16.0>, published `2026-12-18T20:56:14Z`.

## Published release and verification

- Release workflow `50383241196` on tag `v4.16.0`: **success**. Warning-as-error, version consistency, package ecosystem, packaging matrix (Linux/macOS arm64/macOS x86_64/Windows), `publish`, and all three public-installer smoke jobs passed without product reruns.
- Exactly five public assets: `nift-4.16.0-linux-x86_64.tar.gz`, `nift-4.16.0-macos-arm64.tar.gz`, `nift-4.16.0-macos-x86_64.tar.gz`, `nift-4.16.0-windows-x86_64.zip`, `SHA256SUMS`; local `sha256sum -c` passed on all four archives.
- Published SHA-256 hashes:

```text
877ba42254004b45395fa5d6bf8220a3e2d50fc0f7c41212845960541df6aeba  nift-4.16.0-linux-x86_64.tar.gz
6604b7a665affebbc6e48b430286ebb728a337ca09de3972194f95e1ccebf000  nift-4.16.0-macos-arm64.tar.gz
491ec8e5789a39744ff3216cb435e558480f4e201d173e6a8b9b56328f7dd06d  nift-4.16.0-macos-x86_64.tar.gz
6bec6e83235729e98d5378838f69f278386f8b46e6041909ffa5e475585cb749  nift-4.16.0-windows-x86_64.zip
```

- Published Linux executable SHA-256 `12f96ac56cad7817286b8ae3b64db3cb793ddc37d516391aed3a4dbc4299896b`, reports `Nift v4.16.0`; fresh archive extraction, `about`/`commands`, `init`/`build`/`status` smoke passed. The earlier local release-build binary `fbbcc77e...` differed due compiler environment; the published executable is authoritative.
- Distribution verification `50404026207` (GitHub-release lanes selected): all four public-archive platform lanes passed.
- Live public installer `https://nift.dev/install` is byte-identical to `packaging/install.sh` (`a98bdf72...`); it is the canonical installer hash and passed the established installer smoke in the release workflow.
- The package/distribution metadata and published assets refer to release commit `fb738461...`; no release asset was rebuilt during verification.

## Hosted certification and pre-release gates

Before tagging, all maintained push/manual workflows on exact tag commit `fb738461` completed **success**, including Release artifacts rehearsal `50322524148`, Deep guards `50322532147`, Stage-1B identity native certification `50322539738`, Gate 6A-R vendored libffi `50367089404`, Process hardening contracts `50367096628`, test integrity, FreeBSD, packaging, cross-platform, performance guards, Gate 6B, hosted diagnostic, Init targets, and checkpoint suites. Windows/macOS native certification passed through those workflows; local certification on the release source was Linux.

Local gates on the integrated release source: `make test-release-cert` 27/27, `make test` full regression surface, sanitizers/lifetime cohorts, embedding/build-boundary, Go/Node/C#/Python bindings, and independent review READY. The release version bump changed only version metadata, release notes, README/ReleaseNotes/registry, and documentation.

## Website

- Generated `public` deployment commit `4cf81a1` (`main`).
- Authoritative source commit `5ef92f6` (`stage`).
- Live `https://nift.dev/`, `/docs/installing.html` and `/install` report v4.16.0; live installer hash matches the canonical script.

## Labs publication

- Canonical evidence repo `nift-experiments/lab-evidence` commit `84ce17fc856de54bd02460d5f2f5e88f632007b6`.
- Labs source `stage` commit `8fe119d440135b29ef669dbcbd2dc54fe3569903`; deployment `public` `main` commit `54cbe1c87be3271349008bc2919d081e842981cd` (initial v4.16 publication commits `c7abe46` and `32ab5d4`; follow-up points to the corrected evidence teardown commit).
- Eight competitive suites were rerun on fresh Linode hosts with the published Linux executable, and both Art Institute migrations were rebenchmarked on the same published executable; canonical URLs `/benchmarks/`, `/benchmarks/website-generator/` and `/sites/artic/` are retained (no version-specific Lab URLs).
- Post-release evidence summaries: `docs/evidence/v4.16.0/post-release-campaign.md`; raw campaign evidence is preserved under the Labs evidence commit above. Post-release workflow receipts: `docs/evidence/release-4.16.0/post-release-actions.txt`.

## Package channels

- Homebrew: formula verification workflow `50396795489` passed on macOS arm64 and Linux x86_64; core formula propagation/`brew install nift` remained automatic/pending at verification time. No manual Homebrew PR was opened.
- Chocolatey: package workflow `50396801173` packed and pushed `nift.4.16.0.nupkg`; submission accepted for automated checks/human moderation. Public fresh-install verification remains post-moderation.
- Snap: non-publishing build workflow `50396806686` passed (amd64/arm64) and toolchain preflight passed. Read-only status `50396811813`: `latest/edge` has `4.16.0` ready for amd64/arm64/ppc64el/s390x; armhf is older (4.12.0) and riscv64 best-effort is older (4.13.0); `latest/stable` remains 4.15.0. Stable promotion remains manual/pending under the established five-architecture policy.
- Flathub remains externally maintained/legacy and outside the maintained release pipeline.

The competitive v4.16.0 benchmark campaign and migration rebenchmark use the published Linux binary and are recorded separately from release certification.
