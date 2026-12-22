# Scaling-gate measurement investigation (v4.20.0 Test integrity)

During v4.20.0 Test integrity certification on GitHub's Ubuntu 26.04 runner the
`test-v43-language` aggregate failed at `benchmarks/typed_content_scaling.py`
with `250 pages: 0.021s  1000 pages: 0.181s  ratio=8.7x`; an earlier candidate
run failed `benchmarks/project_dependency_scaling.py` at `1000 pages: 0.132s
4000 pages: 1.144s ratio=8.7x`. Both guards use a single wall-clock sample
around one `nift build --all` subprocess and compare it with the other size;
the 8x guard is intentionally above the ~4x linear expectation and far below
the ~16x quadratic signature.

The builds themselves were correct; on a quiet host the same binaries measure
1.2–1.8x (typed content) and 2.2–2.4x (project dependency). Under the parallel
`make -j2 test-all` CI workload one of the two single samples can absorb a
transient runner scheduling/compile spike, producing a false 8.7x reading. This
is a pre-existing measurement-stability issue in the scaling harness, not a
v4.20 performance regression.

The fix keeps both 8x thresholds, both build sizes, and both build semantics
unchanged; it runs three interleaved small/large trials and uses the median for
each size. The project dependency assertion still runs on its first 1000-page
build. A real quadratic implementation still produces ~16x and fails; a single
host-load outlier no longer does.
