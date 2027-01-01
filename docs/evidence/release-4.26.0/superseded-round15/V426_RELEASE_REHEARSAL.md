# v4.26 Non-Publishing Release Rehearsal

Local rehearsal directory: `~/Repositories/nift/v426-work/release-rehearsal/` (outside the tagged source tree).
Steps exercised: final source commit identification → build candidate archive with pinned contract → record provenance/build environment → certify exact extracted executable (version, eval, website full/noop/targeted, task execute/cache restore) → CPU compatibility on extracted archive → build immutable candidate manifest → eligibility verification → 14 negative integrity controls → simulated publication copy + `SHA256SUMS` → verified public-copy identity.

Result: all positive checks passed; all 14 negative controls were rejected. No production release, tag, package or remote infrastructure was created or modified. Full four-platform rehearsal is wired into `.github/workflows/release.yml` and requires the normal CI runner matrix; it was not executed locally because macOS/Windows runners are only hosted in CI and no tag publication was requested.
