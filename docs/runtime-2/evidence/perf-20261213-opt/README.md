# Focused mutation optimization and final performance re-certification

Status: mutation optimization implemented and independently reviewable; array
push target met, array set is one instruction over the historical target after
removing all safely removable overhead. Website, startup and steady scripting
remain within their accepted criteria. Candidate `cd657e9e`; integrated
`make test-rt-vm` is 51/51 green.

## Candidate and infrastructure

- Base performance candidate: `e52c9ed4` / `58bc12c4` evidence.
- Optimized candidate: `cd657e9e` (optimization commits `3621ad43`,
  `cd657e9e`).
- Baseline: v4.12.0 `f599cdf8df570526890dc6a11890c43b79210b12`.
- Optimized candidate binary SHA-256:
  `03e9bf2cad7bfc627a8ab51168981d8f7f0aa2f158faf0afc565ebfd479b4e89`.
- Baseline binary SHA-256:
  `2055af752e270dd7326830eac0fc4813f65bcdb564e6efc167fc63b4977c5b50`.
- Machines: `g6-dedicated-4`, `ap-southeast`, 4 dedicated AMD EPYC vCPU,
  8 GiB RAM, Ubuntu 24.04, GCC 13.3.0, Python 3.12.3, kernel
  6.8.0-149-generic. `vm_compare-final.jsonl` records the EPYC 7713 host used
  for the final scripting run; website hosts are recorded in their raw JSON.
- Instances `113434849`, `113442685`, `113444679` were deleted and
  API-verified absent; metadata is in `instance*.json`. A final repeat build at
  `113444679` reproduced the same candidate hash and instruction counts; its
  `vm_compare` file was not retained because the retrieval connection closed.
  Price US$0.108/hour; total campaign cost remains well below the US$10 ceiling.

## Mutation optimization

Changes, all preserving the validate → commit → bookkeeping protocol:

1. `mutation.h`: for a stored scalar/string (`kind() < Array`), skip the
   handle-store and cycle checks, which can only apply to reference kinds.
2. `vm_report.cpp`: only call `reject_unsafe_callable_store` when the VM has a
   live caller-owned-container environment; ordinary scripts have a null
   pointer and pay only the null test. Injection VMs still run the full guard.

The same Linode/GCC13.3 harness measured B2 `e30bd6c9`, the old candidate and
the optimized candidate:

| Operation | B2 achieved | Required max | Old candidate | Optimized | Verdict |
| --- | ---: | ---: | ---: | ---: | --- |
| `ops/array_push` | 366 | 382 | 399 | **374** | PASS |
| `mutation/array_set` | 380 | 388 | 413 | **389** | MISS by 1 |

Remaining `array_set` delta is the runtime live-injection null check plus the
sort-protected/immutable tag test and object-aware store support. Removing the
injection check would bypass the safety gate for injection VMs; removing the
sort/immutable test would weaken the mutation contract. No safety check was
weakened. `array_push_pop` also improved from 1463 to 1438.

## Website re-certification (release-blocking, optimized candidate)

Method unchanged: `website_performance.py` with `build-threads: 4`, paired
ABBA, exact output-tree parity. Raw summaries in `website-*`.

| Pages / mode | v4.12.0 median | candidate median | change | 3% criterion |
| --- | ---: | ---: | ---: | --- |
| 100 all-core, 31 samples | 12.861 ms | 12.953 ms | +0.71% | PASS |
| 1,000 all-core, 21 | 102.107 ms | 100.879 ms | -1.20% | PASS |
| 4,000 all-core, 21 | 381.476 ms | 386.490 ms | +1.31% | PASS |
| 10,000 all-core, 21 | 961.605 ms | 969.354 ms | +0.81% | PASS |
| 1,000 single CPU, 21 | 214.147 ms | 217.455 ms | +1.54% | PASS |
| 10,000 single CPU, 21 | 2,133.045 ms | 2,148.247 ms | +0.71% | PASS |

An earlier 21-sample 100-page run at load 2.55 showed +3.71%; the controlled
31-sample rerun above is the retained result and the 95% intervals overlap.
The 100-page case is the most noise-sensitive; it remains under the criterion.

## Startup and scripting (optimized candidate)

`vm_compare-final.jsonl` on the final candidate:

- Startup 4.26 ms vs 4.15 ms v4.12.0 (+2.7%, near parity; absolute host noise
  differs from the first campaign's 2.29 ms).
- fib(22) 7.62 ms vs 1,553 ms; 1M loop 28.67 ms vs 569 ms; 200k calls 20.56 ms
  vs 362 ms.
- Instructions/op: loop 117, add 188, call 568, array index 454, array push 374,
  object member 769, string 3,325, if 247; fib 394 top-level / in-loop.

## Verification

- `make test-rt-vm`: 51/51 suites passed on `cd657e9e`.
- Added negative controls for the optimized paths:
  `tests/rt/mutation_protocol.cpp` push/set restricted-file-handle refusals;
  `tests/runtime2/r4_injection.py` const-array `SetIndex` child-callable
  refusal plus a child-local indexed callable control;
  `tests/runtime2/cp17/handle_propagation.py` literal and dynamic
  `SetIndex` handle-storage refusals.
- Website output parity and compiler/VM isolation rechecked through the
  website harness; ordinary rendering produced no VM statistics.
- No release, tag, merge or competitive publication performed.
