# Performance acceptance (owner decision 2026-12-13)

Candidate: `cd657e9e` (performance); final test/evidence checkpoint `e82bbc78`.
Baseline: v4.12.0 `f599cdf8`.

- Website generation against v4.12.0 passes the 3% criterion in every measured
  cell: 100 all-core +0.71%, 1,000 -1.20%, 4,000 +1.31%, 10,000 +0.81%;
  single-CPU 1,000 +1.54%, 10,000 +0.71%.
- Startup is near parity (2.73 ms vs 2.67 ms in the final retained run).
- Array push is 374 instructions (target <=382).
- Array set is 389 instructions (historical target <=388). The one-instruction
  excess is explicitly accepted for this release candidate by the owner on
  2026-12-13. **389 is the maximum accepted array-set cost for this release;
  the historical B2 target of 388 remains recorded and is not relaxed.**
- The accepted implementation keeps the B4 live-callable guard, B5
  sort/immutable protection, handle-store validation and the mutation protocol.
  No safety guarantee was weakened to obtain the instruction reduction.
- Evidence: `evidence/perf-20261213/` and `evidence/perf-20261213-opt/`.
- No Linode instance remains; instances `113430486`, `113434849`,
  `113442685`, `113444679` were deleted and API-verified absent.
