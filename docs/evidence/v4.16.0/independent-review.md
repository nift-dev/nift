# Independent review record — integrated v4.16.0 candidate

## Isolated implementation review (2972c4db)

Verdict: **READY**. The reviewed implementation had already resolved the earlier NOT READY findings from the isolated campaign (cross-platform guards, parser validation/fallback, sidecar cache validation/deferred writes, hierarchy race, DAG cache clearing, benchmark equivalence, report provenance).

## Integrated implementation review (e6c314f1..caf440c1)

First integrated review: **NOT READY**, with two concrete test/CI findings:

1. The wall-clock `test-large-site-performance` gate was wired into `test`/`test-all` without load-sensitive deferral, so CI's parallel `make -j2 test-all` could run it concurrently and never rerun it exclusively.
2. `tests/sidecar_cache_contracts.py` unconditionally required the POSIX-only sidecar cache file, so the new routine target would fail on Windows.

Resolution in `caf440c1`:

- `test-large-site-performance` recipe uses `$(LOAD_SENSITIVE_DEFER)` and is included in `test-load-sensitive`; verified `NIFT_DEFER_LOAD_SENSITIVE=1 make test-large-site-performance` defers and `make test-load-sensitive` reruns the gate exclusively.
- `sidecar_cache_contracts.py` verifies discovery on Windows while asserting no POSIX cache file is written; POSIX retains full corruption/truncation/read-only cache contracts.
- `caf440c1` changes only `Makefile` and `tests/sidecar_cache_contracts.py`; binary SHA-256 remains `0262bae6...`.

Re-review verdict: **READY** (no remaining concrete blockers/majors).

## Final evidence and CI review

Final report, raw Linode JSON evidence, local regression/sanitizer logs, release-notes draft, reconciled inventory, provenance (`caf0cb98` / tree `01601799...` / binary `0262bae6...`) and the 16/16 successful GitHub Actions runs on the final tree were reviewed for numerical accuracy and claim discipline. All identified report/provenance/CI-statement corrections were applied; final verdict: **READY**. See `docs/evidence/v4.16.0/ci/summary.md` and the final report section 8.
