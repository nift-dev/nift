# Nift v4.16.0 — large-scale website generation performance recovery (DRAFT, NOT RELEASED)

> Draft prepared for release authorisation. This file is not a published release note and the candidate is not tagged, released or published.

Nift v4.16.0 is a performance-recovery release for large websites. It removes a longstanding quadratic hierarchy-fingerprint recomputation from incremental builds and status checks, speeds up full website generation, and makes large-site incremental builds practical while preserving output and metadata equivalence.

## Highlights

### Large-site incremental builds and status

- The hierarchy structural fingerprint is computed once per immutable project index instead of being rebuilt for every page on every incremental build/status check. On the 166,512-page Art Institute fixture, v4.15.0 no-op/status timed out at 120 s (historically >300 s); the v4.16.0 candidate completes warm no-op in **~3.0 s** and `status` in **~3.0 s**, approximately 100× faster than the historical >300 s timeout baseline (and ~40× faster than the final 120 s v4.15.0 probe).
- Shared dependency/requirement/absent-path checks are deduplicated per build worker, and modified-mode page metadata uses a fast parser with full generic fallback.
- Sidecar discovery is parallelised for large projects and uses a validated derived directory-mtime cache on POSIX (small projects and Windows keep the low-overhead generic scanner).

### Full generation and incremental updates

- Historical website workloads (100/1,000/4,000/10,000 pages) improved across the suite, with the 100-page forced-full cell within 1.8% of v4.12.0 (inside the 3% gate) and all other cells faster: 10,000-page forced full **0.668 s** (v4.12.0 0.806 s, v4.15.0 0.800 s), no-op **0.092 s** (v4.12.0 0.289 s), single update **0.102 s**, shared template **0.727 s**; all incremental outputs and metadata matched forced full builds.
- Synthetic large-site certification: forced full **1.04 s at 10k**, **12.26 s at 100k**, **19.13 s at 166,512**, **30.39 s at 250k**, **101.66 s at 500k**, and **226.93 s at 1,000,000** pages (exploratory); steady-state warm no-op is **7.19 s at 500k** (cold-cache 49.56 s).
- Worker scaling at 100k is near-linear to 4 vCPUs (full 37.17/22.30/10.56 s at 1/2/4 threads).

### Fully dirty incremental rebuilds

- Fully dirty incremental builds stay within the approximate 5% excess-overhead target across all-dirty content, all family templates and universally shared nested partials: overhead ratios at 10k were 1.003 / 0.911 / 0.919 and at 100k were 0.906 / 0.896 / 0.910, with output and metadata equality verified against successful forced full builds.

### Real-world migrations

- On the unchanged Art Institute migration at 166,512 pages: warm no-op **3.03 s**, `status` **3.03 s**, single update **3.13 s**, full generation **83.46 s** (v4.15.0 93.48 s); clean alternating full comparison **104.25 s vs 108.23 s** with equal output and metadata.
- On `artic-agent`: warm no-op **~2.9 s**, single update **2.98 s**, clean alternating full comparison **84.23 s vs 103.78 s** with equal output and metadata. The earlier single-update slowdown and full-build anomaly did not reproduce under controlled same-host comparison.

### Permanent regression protection

- Adds `benchmarks/website_scaling_campaign.py`, `tests/large_site_scaling_gate.py`, `tests/sidecar_cache_contracts.py`, the dedicated large-site workflow and Makefile targets, with fast large-site gates wired into routine tests and load-sensitive CI deferral.

## Compatibility and safety

- No public language, template, filesystem, process or metadata compatibility break is intended; incremental/full output and metadata equivalence is required by the gates.
- Cross-platform and full CI results for the certified candidate are recorded in `docs/performance/v4.16.0-recovery-report.md` and `docs/evidence/v4.16.0/`; this draft remains unreleased and does not claim a published release.
- Known limitations: 1M pages is exploratory only; 500k full-build cost is dominated by filesystem metadata/writeback; full competitive eight-suite refresh is a post-release publication task.
