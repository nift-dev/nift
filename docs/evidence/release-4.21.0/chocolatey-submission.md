# Nift v4.21.0 Chocolatey submission

## Status

**Submitted to the Chocolatey Community Repository; pending automated review
and not yet approved.** Package page:
<https://community.chocolatey.org/packages/nift/4.21.0> (HTTP 200, shows `Nift
(Pending automated review)` and `All Checks are Pending`: validation,
verification and scan testing pending). Do not describe the package as
approved or publicly installable until moderation completes.

## Release artifact verification

- Official artifact:
  <https://github.com/nift-dev/nift/releases/download/v4.21.0/nift-4.21.0-windows-x86_64.zip>
- Locally downloaded from the public release and verified against published
  `SHA256SUMS`:
  `dcfa0bea7e10bbac5d819fc3fceadf51715ed272e01b9a4f7226f28b3e200878`.
- Archive contains `nift-4.21.0-windows-x86_64/nift.exe`, `LICENSE`,
  `README.md` and `THIRD_PARTY_NOTICES.md`.

## Build and submission

- Workflow: `.github/workflows/chocolatey.yml`, run
  [`51773970433`](https://github.com/nift-dev/nift/actions/runs/51773970433)
  on `main` commit `db362c81a214fed186ea70421980fe86046051fd` (dispatch input
  `version=4.21.0`).
- `validate_version_consistency` and `package` jobs succeeded. The workflow
  downloaded the official Windows ZIP, recalculated its SHA-256, confirmed the
  extracted executable reports `Nift v4.21.0`, staged the package templates,
  packed `nift.4.21.0.nupkg`, and pushed it to `https://push.chocolatey.org/`.
  The submission log records:
  `nift.4.21.0.nupkg was pushed successfully to https://push.chocolatey.org/`.
- Community package download:
  <https://community.chocolatey.org/api/v2/package/nift/4.21.0> (HTTP 200;
  SHA-256
  `435881f2d77cfca6eead92ca5a28d748f66b4b8c3aaaee211bfa382dd8d06dc3`).
- Downloaded `.nupkg` inspection: `<version>4.21.0</version>`; release notes
  URL points to `v4.21.0`; embedded `chocolateyInstall.ps1` downloads
  `nift-4.21.0-windows-x86_64.zip` from the official release and uses SHA-256
  `dcfa0bea7e10bbac5d819fc3fceadf51715ed272e01b9a4f7226f28b3e200878`;
  `VERIFICATION.txt` matches the same URL and checksum.

## Dispatch idempotency note

Due to delayed visibility of workflow-dispatch runs, four additional
dispatches of the same workflow for `4.21.0` (`51774036746`, `51774108577`,
`51774182217`, `51774228227`) also completed successfully. Each logged
`Chocolatey package 4.21.0 already exists; skipping duplicate push`; only
run `51773970433` pushed the package. No resubmission is needed.
