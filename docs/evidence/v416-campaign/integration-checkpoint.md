# v4.16.0 integration and final certification checkpoint

Status: **complete and ready for an explicit release decision**. Not released, not tagged, not published.

## Final identity

- Certified source/main commit: `caf0cb98756b7f3db96733adc009411f935cb18e`
- Certified source tree: `0160179987657d10fb34604e52e5050abd1f79b4`
- Certified Linux binary SHA-256: `0262bae6a7eff3ed95fdf22341ec4cfb204e94cd585efbbb78d8ede68eb41dbc`
- Base: `origin/main` `4464867a`; integrated `v4.16.0-dev` `d090a80b` merged at `e6c314f1`.
- Final evidence/docs commit adds only documentation/evidence; no source or binary changes.

## Completed

- Integrated the complete v4.16.0 campaign into canonical `main` preserving history.
- Local certification: full `make -j20 test` (ordinary surface + 51/51 VM suites) on binary-identical `f038dec2`;
  `make test-release-cert` 27/27 on `caf0cb98`; `make test-warnings` (GCC + Clang); sanitizer/deep/lifetime/TSan;
  embed/build-boundary; Go/Node/C#/Python bindings; hierarchy/modified-race/randomized-differential/large-site gates.
- Linode final certification (exact `0262bae6...` binary): historical 100/1k/4k/10k; large 10k/50k/100k/166512/250k/500k
  plus 1M exploratory; dirty gate (content/template/nested) 1k–100k; migrations `artic`/`artic-agent` and clean
  alternating full comparison; broad 8-category checks + build-system repeat.
- Independent review: isolated implementation READY; integrated review issues fixed; final integrated source READY;
  final report/evidence/CI review READY.
- GitHub Actions on final main `caf0cb98`: all 16 triggered/manual workflows success (Linux/macOS/Windows,
  FreeBSD, Stage-1B, Gate6A-R, Gate6B, Deep guards, Runtime2 cross-platform/NRS, packaging, test integrity,
  performance regression, process hardening, large-site, etc.).
- Three temporary Linodes deleted with HTTP 404 and empty API list; 8.90 instance-hours, projected compute
  US$0.64, account uninvoiced delta US$0.73.
- Labs local draft branch `v4.16.0-draft` prepared in `/home/nick/Repositories/nift/lab` (not pushed/published);
  canonical URLs retained; post-release refresh with published artifacts remains required.
