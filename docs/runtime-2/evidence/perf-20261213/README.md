# Performance campaign evidence — 2026-12-13

Status: functional and integrated acceptance already passed at candidate
`e52c9ed4` / code `4039e082`. This directory records the first Linode-only
performance campaign. Website and startup non-regression evidence is PASS;
the historical B2 mutation instruction targets are NOT met and are recorded as
an explicit performance follow-up, not hidden.

## Identity

- Candidate commit: `e52c9ed4b27978ef056602c3ec9bd4ceac0fcc64` (code `4039e082`).
- Baseline tag: `v4.12.0` (`f599cdf8df570526890dc6a11890c43b79210b12`).
- Candidate binary SHA-256: `e94e09c48c24d61b9687d1745d1106a99cdb888cc31d4b8b6486b52678dc0dd2`.
- Baseline binary SHA-256: `2055af752e270dd7326830eac0fc4813f65bcdb564e6efc167fc63b4977c5b50`.
- Host: Linode `g6-dedicated-4`, `ap-southeast` (Sydney), 4 dedicated vCPU
  AMD EPYC 7642, 8 GiB RAM, Ubuntu 24.04, GCC 13.3.0, Python 3.12.3,
  kernel 6.8.0-149-generic.
- Instance: `113430486`, label `nift-perf-e52c9ed4`, created
  `2026-12-13T06:38:18Z`, deleted and API-verified absent at
  `2026-12-13T07:27Z`.
- Provider price: US$0.108/hour. Billed duration ~0.85 h, estimated campaign
  cost ~US$0.09 against the authorised US$10 ceiling.
- Both binaries built with `make -j4 nift` in their checkouts on the instance.

## Website generation (release-blocking)

Method: `tests/runtime2/cp19/website_performance.py` adapted only to
`build-threads: 4` for the all-core matrix; paired ABBA, all four CPUs,
exact output-tree parity, balanced 21-sample medians (9 for the first 100-page
pilot). Raw: `website-*/summary.json`, `samples.json`, `binaries.json`,
`affinity.json`.

| Pages / mode | v4.12.0 median | candidate median | ratio | 3% criterion |
| --- | ---: | ---: | ---: | --- |
| 100, all-core, 21 | 12.943 ms | 12.723 ms | -1.70% | PASS |
| 1,000, all-core, 21 | 99.494 ms | 99.923 ms | +0.43% | PASS |
| 4,000, all-core, 21 | 389.136 ms | 386.715 ms | -0.62% | PASS |
| 10,000, all-core, 21 | 962.967 ms | 967.884 ms | +0.51% | PASS |
| 1,000, single CPU, 21 | 212.164 ms | 215.201 ms | +1.43% | PASS |
| 10,000, single CPU, 9 | 2,165.910 ms | 2,223.818 ms | +2.67% | PASS |

Compiler/VM isolation: `NIFT_VM_STATS=/root/nift-perf/site-stats.jsonl
NIFT_VM=require nift build --all` on the 100-page fixture exited 0 and the
stats file was absent. Ordinary website rendering did not invoke the VM.

## Scripting and startup (`benchmarks/runtime2/vm_compare.py`)

Raw: `vm_compare.jsonl` (candidate) and `b2_ops.jsonl`/`b2_mutation.jsonl`
(comparability run at B2 `e30bd6c9` on the same host/toolchain).

- Startup: candidate 2.29 ms vs v4.12.0 2.27 ms (+0.9%), within noise; the
  earlier local 4.69 ms observation was host-specific, not reproduced.
- Steady kernels (median): fib(22) 5.70 ms vs 1,658 ms; 1M loop 27.46 ms vs
  724 ms; 200k calls 18.25 ms vs 459.6 ms.
- Instructions/op candidate vs v4.12.0: loop 117/3,066; add 188/4,957; call
  568/13,533; array index 454/5,356; array push 399/4,568; object member
  769/5,240; string concat 3,325/9,385; if branch 247/6,006; fib call 394/
  184,366 top-level and 394/14,766 in-loop.
- Note: push 399 exceeds the historical B2 `ops/array_push` target 382 and
  set 413 exceeds the B2 `mutation/array_set` target 388. The same harness and
  toolchain measured B2 at 366 and 380 respectively, so the comparison is
  directly comparable. This regression predates the G1-G9 compatibility work:
  pre-G checkpoint `b36fb4f3` measures the same 399/413. The identified
  contributors are later safety features on the shared mutation path (B4 live
  callable-store guard, B5 sort protection, generic object-aware `set_index`,
  handle-store checks), not the benchmark compatibility campaign. No guarantee
  was weakened to chase the count; this remains an open performance follow-up.
- B2 `array_push_pop`, `array_insert_pop`, `map_set`, `set_add`,
  `stack_push_pop` are retained in `b2_mutation.jsonl` for follow-up profiling.

## Cost and cleanup

- No official competitive benchmark publication, release, tag or merge was
  performed.
- The temporary instance was deleted after evidence retrieval; a subsequent
  provider API read returned not-found. Billing records remain the provider's
  authority for the final actual cost.
