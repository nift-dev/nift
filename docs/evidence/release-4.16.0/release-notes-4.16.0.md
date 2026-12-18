# Nift v4.16.0 — Large-scale website generation performance recovery

Nift v4.16.0 is a performance release focused on large websites. It removes a
longstanding quadratic hierarchy-fingerprint recomputation from incremental
builds and status checks, speeds up website generation and metadata handling,
and makes large-site incremental workflows practical through hundreds of
thousands of pages. The public language, template, filesystem and Runtime 2.0
contracts remain unchanged.

## Highlights

### Large-site incremental builds and status

- The project hierarchy's structural fingerprint is computed once when the
  immutable hierarchy index is built instead of being rebuilt for every page on
  every incremental build and `nift status`. On the 166,512-page Art Institute
  of Chicago migration fixture, v4.15.0 warm no-op/status timed out at a 120 s
  probe (and had previously exceeded 300 s); v4.16.0 completes warm no-op in
  **~3.0 s** and `status` in **~3.0 s**, approximately 100× faster than the
  historical timeout baseline.
- Shared dependency, requirement, absent-path and template checks are
  deduplicated per build worker, and modified-mode page metadata uses a fast
  parser with a full generic fallback for unusual or invalid metadata.
- Sidecar discovery is parallelised for large projects and uses a validated
  derived directory-mtime cache on POSIX; small projects and Windows keep the
  low-overhead generic scanner. Read-only commands do not persist derived cache
  state.

### Website generation and incremental updates

Controlled same-host medians for historical website workloads:

| Pages | Operation | v4.12.0 | v4.15.0 | v4.16.0 |
|---:|---|---:|---:|---:|
| 1,000 | forced full | 0.0929 s | 0.0905 s | **0.0688 s** |
| 1,000 | no-op | 0.0338 s | 0.0330 s | **0.0155 s** |
| 1,000 | single update | 0.0361 s | 0.0314 s | **0.0165 s** |
| 1,000 | shared template | 0.1132 s | 0.1059 s | **0.0764 s** |
| 4,000 | forced full | 0.3200 s | 0.3328 s | **0.2904 s** |
| 4,000 | no-op | 0.1130 s | 0.1122 s | **0.0434 s** |
| 10,000 | forced full | 0.8056 s | 0.8001 s | **0.6680 s** |
| 10,000 | no-op | 0.2889 s | 0.2831 s | **0.0917 s** |
| 10,000 | single update | 0.2747 s | 0.2749 s | **0.1017 s** |
| 10,000 | shared template | 1.0157 s | 0.9270 s | **0.7271 s** |

The 100-page forced-full cell remained within 1.8% of v4.12.0 (inside the
established 3% non-regression gate); all other historical cells improved.
Incremental outputs and metadata matched successful forced-full builds.

Large-site synthetic certification (realistic four-family fixture, 4 vCPU):

| Pages | Forced full | Warm no-op | Peak build memory |
|---:|---:|---:|---:|
| 10,000 | 1.04 s | 0.12 s | 21 MiB |
| 50,000 | 8.47 s | 0.56 s | 70 MiB |
| 100,000 | 12.26 s | 1.14 s | 131 MiB |
| 166,512 | 19.13 s | 2.04 s | 212 MiB |
| 250,000 | 30.39 s | 2.91 s | 313 MiB |
| 500,000 | 101.66 s | 7.19 s | 624 MiB |
| 1,000,000 (exploratory) | 226.93 s | not measured | 1,237 MiB |

The 500,000-page cold-cache no-op was 49.56 s and the first post-full no-op
was 26.7 s; steady-state warm no-op was 7.19 s. The 1,000,000-page workload was
exploratory rather than a release gate. Increased cost at 500,000 pages is
dominated by filesystem metadata, page-cache and writeback pressure rather than
another quadratic algorithm.

### Fully dirty incremental rebuilds

Fully dirty rebuilds keep their cost close to the no-op plus forced-full
baseline across all-content, all-family-template and universally shared nested
partial invalidation:

| Pages | `T_dirty / (T_noop + T_forced)` |
|---:|---:|
| 1,000 | 0.86–0.96 |
| 4,000 | 0.68–0.93 |
| 10,000 | 0.91–1.003 |
| 100,000 | 0.896–0.910 |

All measured dirty-build output/metadata equivalence checks passed.

### Art Institute of Chicago migrations

On the unchanged 166,512-page public migrations:

| Operation | `artic` | `artic-agent` |
|---|---:|---:|
| Warm no-op | 3.03 s | ~2.90 s |
| `nift status` | 3.03 s | ~3.0 s |
| Single-page update | 3.13 s | 2.98 s |
| Forced full generation | 83.46 s | 81.24 s |
| Shared template update | 70.62 s | 48.91 s |
| Fully dirty incremental | 104.41 s | 62.36 s |
| Complete migration pipeline | 347.40 s | 337.81 s |

Clean alternating full-build comparisons on identical prepared content measured
**104.25 s vs 108.23 s** for `artic` and **84.23 s vs 103.78 s** for
`artic-agent` (v4.16.0 vs v4.15.0), with equal output and metadata. Python
dataset preparation (~130 s) and search-index construction (4–5 s) remain
separate from Nift-core timings.

## Compatibility and safety

- No public language, template, process, filesystem or metadata compatibility
  break is intended.
- Incremental-versus-forced-full output and metadata equivalence gates cover
  single/ten/hundred updates, shared templates, shared nested dependencies,
  assets, page add/remove, sidecar cache recovery and fully dirty rebuilds.
- Sidecar cache records are bounds-checked; truncated, corrupt or incompatible
  caches fall back and are rebuilt. Stat/opendir failures are not cached, and
  cache persistence occurs only after build ownership is acquired.
- Clang/GCC `-Werror` warning gates pass on Linux, macOS and Windows.

## Qualification

Final certification evidence: `docs/performance/v4.16.0-recovery-report.md`,
`docs/performance/v4.16.0-reconciled-regression-inventory.csv` and
`docs/evidence/v4.16.0/`.

- Release certification: 27/27 release-cert targets; full ordinary regression
  surface and 51/51 Runtime 2.0 VM suites; randomized incremental differential;
  hierarchy smoke/incremental/adversarial/pay-for-use; sanitizer ASan/UBSan/TSan
  and lifetime cohorts; embedding, FFI and binding tests; Linux, macOS, Windows,
  FreeBSD and cross-platform GitHub Actions.
- Same-host Linode certification through 500,000 pages, 1M-page exploration,
  fully dirty gates, migration comparisons and broader eight-category checks.
- Independent integrated review and final report/evidence review: **READY**.
- Known limits: 1,000,000-page run is exploratory; full competitive eight-suite
  refresh is a post-release publication task; migration preprocessing remains
  Python-bound; 500,000-page full builds are storage/writeback bound.
