# Nift v4.15.0 release verification

Certified production candidate: `1a335df723dffbbe35940ad2756dcf66306e69af`
Final evidence checkpoint / release commit: `a5014e5d9e83b250fd2476fa83e423929cb34867`
Tag: `v4.15.0`, annotated tag object `6fbb00a10a0dc6631b10022fb8ebfda1e7a4de93`, peels to `a5014e5d9e83b250fd2476fa83e423929cb34867`.
Published release: **v4.15.0**, <https://github.com/nift-dev/nift/releases/tag/v4.15.0>, published 2026-12-17T00:42:33Z.

## Published release and verification

- Release workflow `49932911503` on tag `v4.15.0`: **success** after one infrastructure rerun of the macOS x86_64 build and one rerun of the macOS arm64 public-installer smoke. `publish` and all three `installer-public-smoke` jobs passed.
- Exactly five public assets: `nift-4.15.0-linux-x86_64.tar.gz`, `nift-4.15.0-macos-arm64.tar.gz`, `nift-4.15.0-macos-x86_64.tar.gz`, `nift-4.15.0-windows-x86_64.zip`, `SHA256SUMS`; `sha256sum -c` passed on all four archives.
- Published SHA-256 hashes:

```text
39fb04cfc2098f35755a2084863e76aa093935501d493e23e089e22716e8b9b6  nift-4.15.0-linux-x86_64.tar.gz
c439626b0209474f322410efc5a0174bc05e256381bb343e2027044150c7f097  nift-4.15.0-macos-arm64.tar.gz
db906afdd9120578efc5c44a1103115181d27e89492dbdb6c60461b86100ae01  nift-4.15.0-macos-x86_64.tar.gz
5c6adfa3e4e5ff29a62052c709685dfa4434f58d64c0b754ac7db7e5e9f651c7  nift-4.15.0-windows-x86_64.zip
```

- Published Linux executable SHA-256 `8feacba13c239d22b379d810fc037191c8e7b9ea6292dcd5282ca2dbe7e702fd`, reports `Nift v4.15.0`; fresh archive extraction, `about`/`commands`, `init`/`build`/`status` smoke passed.
- Distribution verification `49947150456` (GitHub-release lanes selected): all four public-archive platform lanes passed.
- Live public installer `https://nift.dev/install` is byte-identical to `packaging/install.sh` (`a98bdf72...`); it installed `Nift v4.15.0` into a clean temporary directory and passed the smoke test.
- External contracts against the published Linux binary: NRS `6ca52c6e71c22c05e2bcb8f97813d17c6fda6501` (runtime-2) **94/94** modules with `NIFT_VM=0` and staged embedding prefix; PRS `1da43659` **12/12** modules.

## Hosted certification

Before tagging, all maintained push workflows on exact release commit `a5014e5d` completed **success**: Test integrity guards, FreeBSD, Checkpoint 10, v4.4/v4.5 cross-platform, packaging matrix, Hosted certification diagnostic, Init targets, Process hardening contracts, Performance regression guards, Gate 6B, Gate 6A-R, plus the prior exact-code candidate runs for Deep guards, Stage-1B, Snap, Release rehearsal, external NRS and Runtime 2.0 cross-platform VM subset on `1a335df7`. Infrastructure-only macOS cancellations were inspected and rerun to success; no product defect remained.

Local gates on the release source: `make test-release-cert` 26/26, `test-cp23-mutants` 10/10 with 120 negative controls, `rt-lint` 0 problems. Independent review of the release delta approved; runtime source is semantically identical to measured performance code `6d03272b` and independent-review-approved `1a335df7`.

## Website

- Generated `public` deployment commit `7ab5a7441f521dab0a5006bdca5a94b4f714c12a` (`main`).
- Authoritative source commit `08e097f5226e6ebf438c188ae1b1ceefb4ab18aa` (`stage`).
- Live `https://nift.dev/` and `/docs/installing.html` report v4.15.0 and the performance-recovery highlights; live installer hash matches the canonical script.

## Package channels

- Homebrew: formula verification workflow `49947129083` passed on macOS arm64 and Linux x86_64; core formula propagation/`brew install nift` remained pending at verification time.
- Chocolatey: package workflow `49947134260` packed and pushed `nift.4.15.0.nupkg`; submission accepted for automated checks/human moderation; public fresh-install verification remains post-moderation.
- Snap: non-publishing build workflow `49947140086` passed (amd64/arm64) and toolchain preflight passed. Read-only status `49947145390`: edge has 4.15.0 ready for amd64/arm64/ppc64el/s390x; armhf is older (4.12.0) and riscv64 best-effort is older (4.13.0). Stable promotion remains manual/pending under the established five-architecture policy.
- Flathub remains externally maintained/legacy and outside the maintained release pipeline.

The competitive v4.15.0 benchmark campaign uses the published Linux binary and is recorded separately from release certification.
