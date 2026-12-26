# v4.22 engineering campaign — round 5 (supplementary scaling, migration workflows and VM certification)

Worktree: `/home/nick/Repositories/nift/v422-work/nift`, branch `v4.22-campaign`.
Previous register: `round4-status.md`; baseline v4.21.0 `adce4c27`.
New implementation checkpoint: `6e09cf93` (VM template admission breadth and
indexed-loop support); round-4 checkpoints `ad8568f2`, `fbbf7e28`, `f493a648`,
`dc8402ad` remain in place.

## 1. Clean global incremental scaling (no reconstruction from dirty state)

Fresh Linode r5b (`114841608`, Sydney, g6-standard-6, deleted after evidence
extraction; active migration instance `114812401` was never touched). Each
size/variant started from a fresh project built by its own binary. Rebuilt
page counts were asserted from command output.

Raw evidence: `round5/global_scale_results.json`, `global_scale.log`.

| Scale | Workload | v4.21 base | v4.22 candidate | Note |
|---:|---|---:|---:|---|
| 10k | full build | 1,938 ms | 1,919 ms | parity |
| 10k | first incremental (0 rebuilt) | 112 ms | 109 ms | no first-pass penalty |
| 10k | settled no-op (0 rebuilt) | 109 ms | **96 ms** | -11.9% |
| 10k | status | 109 ms | **90 ms** | -17.4% |
| 100k | full build | 16,019 ms | 15,901 ms | parity |
| 100k | first incremental (0 rebuilt) | 228 ms | 184 ms | -19.3% |
| 100k | settled no-op (0 rebuilt) | 221 ms | **181 ms** | -18.1% |
| 100k | status | 222 ms | **162 ms** | -27.0% |
| 100k | one dirty page (1 rebuilt) | 331 ms | **269 ms** | -18.7% |
| 100k | ten dirty pages (10 rebuilt) | 346 ms | **314 ms** | -9.2% |
| 1M | full build / RSS | 225,244 ms / 1,176 MiB | 230,461 ms / 1,178 MiB | +2.3% |
| 1M | first incremental (0 rebuilt) | 2,103 ms | **1,659 ms** | -21.1% |
| 1M | settled no-op median (0 rebuilt) | 2,094 ms | **1,438 ms** | -31.3% |
| 1M | status | 3,179 ms | **1,494 ms** | -53.0% |
| 1M | one dirty page (1 rebuilt) | 3,617 ms | 4,155 ms | single-sample outlier; d10 and other scales improve |
| 1M | ten dirty pages (10 rebuilt) | 3,629 ms | **3,030 ms** | -16.5% |
| 1M | targeted rebuild | 32 ms | **6 ms** | process included |
| 2M | full build / RSS | 479,798 ms / 2,347 MiB | 475,198 ms / 2,350 MiB | -1.0% |
| 2M | first incremental (0 rebuilt) | 10,390 ms | **7,931 ms** | first-pass overhead explained below |
| 2M | settled no-op median (0 rebuilt) | 4,403 ms | **2,989 ms** | -32.1% |
| 2M | status | 4,458 ms | **3,141 ms** | -29.5% |
| 2M | one dirty page (1 rebuilt) | 7,211 ms | **5,587 ms** | -22.5% |
| 2M | ten dirty pages (10 rebuilt) | 7,155 ms | **5,801 ms** | -18.9% |
| 2M | targeted rebuild | 66 ms | **7 ms** | process included |

Scaled memory: settled no-op RSS is ~503 MiB at 1M and ~1,001 MiB at 2M for
both v4.21 and v4.22 (same cache formats and tracked materialisation in this
clean comparison); the earlier 51% RSS improvement in round 4 was from an
unequal resumed base state and is **not** claimed. The real clean gains are
speed and the absence of the prior large page-cache representation differences.

### First-pass incremental overhead (2M isolated probe)

`round5/first_pass_probe_results.json`: candidate full build 473.0 s; after
`sync` (Dirty/Writeback both 0), the first incremental was **7,966 ms**
(sys 18.10 s), the next after 2.5 s was **2,823 ms** (sys 4.69 s), and after
30 s it was 2,880 ms. `sync` did not remove the difference, so this is not
plain filesystem writeback. The first incremental performs the one-time
full-cache validation and creates `page-cache-validation.bin`; subsequent
no-ops take the settled witness path. The cost is ~5.1 s on 2M and only ~0.2 s
at 1M; it is reported separately rather than hidden by a warm-up build. We did
not weaken the witness race-window contract to remove it.

## 2. 7M post-mutation status and large-project tracking

Fresh local 7M registry fixture, one `track` then `status` (threshold 20,000):

| Step | v4.21 | v4.22 candidate |
|---|---:|---:|
| track one new page | 49,035 ms | 33,067 ms (cold indexed-cache setup) |
| status immediately after track | 17,838 ms | 18,680 ms |
| untrack one page | 26,421 ms | **66.6 ms** |
| status after untrack | 18,396 ms | 18,632 ms |
| status with active overlay | 18,660 ms / 2,837 MiB | **18,460 ms / 2,837 MiB** |

The prior +11% post-mutation 7M regression is not reproduced under equivalent
states (parity / -1.1% with active overlay; +4.7% on the first cold mutation
path). 7M/10M full-page fixtures are not available locally; 10M remains a
coordinated migration-validation item.

## 3. Targeted migration add/delete and complete pipeline work

The NHM preparation scripts now emit `generated/tracked-batch.jsonl`
(`ensure`/`remove`) and apply it via `nift track --batch`; all derived base
pages (`_site.json`, dataset/department/collection contexts) are refreshed on
stats changes, and deletion no longer forces a global reconciliation when
preparation reports exact affected targets. A stat fingerprint of
`tracked.json` detects external registry writes independently of the periodic
bound and forces full reconciliation.

Complete NHM fixture pipeline (`round5/nhm_workloads.json`, 233 initial
records, search + sitemaps included):

| Sequence size | Add total | Edit total | Delete total | Strategy | Correctness |
|---:|---:|---:|---:|---|---|
| 1 | 111 ms | 58 ms | 104 ms | targeted | 0 missing/stale; records/search/sitemap match; status clean |
| 10 | 125 ms | 62 ms | 111 ms | targeted | clean |
| 100 | 262 ms | 97 ms | 190 ms | targeted | clean |
| 1,000 | 2,728 ms | 366 ms | 1,089 ms | targeted | clean |

1000-add stage split: prepare 143 ms, tracking registry 1,817 ms, Nift build
110 ms, search 29 ms, sitemaps 563 ms. 1000-delete: prepare 472 ms, registry
10 ms, build 12 ms, search 28 ms, sitemaps 520 ms. The batch-add registry
stage is an identified remaining core optimisation opportunity (small-project
CLI batch path repeatedly validates conflicts), not a correctness blocker.

Sustained mixed add/edit/delete sequences (`round5/sust20.json`,
`sust100.json`, `sust1000.json`, `sust20mt.json`, `sust1000mt.json`):

| Sequence | median | p95 | worst | periodic fulls | final vs clean full |
|---:|---:|---:|---:|---:|---|
| 20 mixed | 101 ms | 108 ms | 110 ms | 0 (default 1000) | byte-identical outputs; search/sitemap consistent |
| 100 mixed | 102 ms | 108 ms | 111 ms | 0 | byte-identical |
| 1000 mixed | 103 ms | 112 ms | 135 ms | 0 | byte-identical |
| 25 ops, `--max-targeted 20` | 103 ms | 111 ms | 111 ms | 1 (`max_targeted_reached`) | byte-identical |
| 1000 ops, `--max-targeted 100` | 105 ms | 114 ms | 134 ms | 9 | byte-identical |

Reconciliation policy: defaults were raised from 20/50 to **1000 targeted
runs** with the existing age guard retained (1 h NHM / 6 h Smithsonian),
while shared template/config changes, explicit `full`, target-less reports,
and external tracked-registry changes still force global reconciliation.
Arbitrary external context edits remain bounded by the periodic fallback;
controlled agent-only pipelines assume their events/preparation are the
context writer. Users needing a tighter arbitrary-writer bound can still pass
`--max-targeted 20`.

## 4. Representative Runtime 2.0 VM templating (actual migration templates)

Implementation checkpoint `6e09cf93` broadens admission: bare metadata
`name`/`title` expressions and else-if chains, literal `$[...]` examples and
bare `@input` text, `@pathto`/`@pathtofile`, `loop` metadata in loops,
`@json(name,'path')` lowering to `inject`, and runtime-checked unknown indexing
for indexed template loops (unblocks faithful `g[0]`/`g[1]` sections). Unknown
`@script`/`@markup`/`@fn[...]` remain controlled fallbacks.

### Linode 50k-page matrix (`round5/vm_matrix_50000.json`; actual repo templates)

| Project/template | Legacy | v4.22 VM | Reduction | VM admission | Output |
|---|---:|---:|---:|---:|---|
| NHM agent | 8,102 ms | **4,864 ms** | 40.0% | 50,000/50,000 | byte-identical |
| NHM faithful | 10,422 ms | **5,477 ms** | 47.5% | 50,000/50,000 | byte-identical |
| Smithsonian agent | 10,299 ms | **4,926 ms** | 52.2% | 50,000/50,000 | byte-identical |
| Smithsonian faithful | 10,195 ms | **7,579 ms** | 25.7% | 50,000/50,000 | byte-identical |
| Museums Victoria agent | 6,478 ms | **4,153 ms** | 35.9% | 50,000/50,000 | byte-identical |
| Museums Victoria faithful | 8,595 ms | **4,288 ms** | 50.1% | 50,000/50,000 | byte-identical |

VM peak RSS was 45-61 MiB, slightly above legacy 45-55 MiB; all 300,000 pages
used the VM with zero fallback. Local 200k NHM faithful full build also gave
25.94 s legacy -> 10.88 s VM (-58.1%), byte-identical output and 0 fallback.

Small real sites on local (formal output-equivalence evidence):
- Nift documentation site: 110 pages, 99 VM / 11 fallback (90.0% admission;
  literal documentation examples and one script-specific page), output
  byte-identical; VM 45 ms vs legacy 40 ms (compile overhead exceeds benefit at
  this tiny size).
- Nift Labs site (misleading local directory `openai-docs-work/lab-wt`, not the
  OpenAI SDK documentation projects): 30 pages, 26 VM / 4 fallback (86.7%;
  dynamic-interpolated `@path('$[var]')` unsupported), output byte-identical;
  VM 39 ms vs legacy 18 ms. The OpenAI TypeScript/Python SDK projects were not
  benchmarked this round.
- Art Institute checkout: 166,512 pages evaluated; all templates were admitted
  to the VM without fallback, but the repo checkout lacks generated route
  contexts, so full output equivalence could not be certified there.

Decision: keep VM **opt-in**, not enabled by default yet. Large realistic
templates show material gains, but small sites are slower, dynamic `@path`
interpolation and arbitrary directive constructs still need legacy fallback,
and full cross-platform/concurrency certification is pending.

## 5. v4.20 / v4.21 / v4.22 targeted-build discrepancy

Controlled equivalent 100k NHM-shaped fixture on Linode (`targeted_compare_*`
JSONs; full build then five targeted rebuilds, two status runs):
- v4.20: targeted median **219.3 ms**, status 314.9 ms, full 16.40 s.
- v4.21: targeted median **13.4 ms**, status 225.0 ms, full 16.98 s.
- v4.22: targeted median **5.8 ms**, status 167.6 ms, full 17.54 s.

The earlier 159 ms v4.21-vs-v4.20 Smithsonian comparison was not reproduced
under equivalent fixture/cache/command conditions; v4.21 is substantially
faster than v4.20 here. v4.22 is ~2.3x faster than v4.21 and ~37x faster than
v4.20 on targeted rebuilds.

## 6. Validation and remaining certification gaps

- GCC and Clang `warnings-check`: PASS.
- Focused normal tests: v422_tracking_registry 19, tracking_overlay 54,
  hybrid_exp 84, v419_consolidated_metadata 157, v422_targeted_validation 39,
  v421_targeted_modes 57, v421_portability 30, v49_selector_parity 69,
  vm_postfix 288 programs, vm_records_coverage 51 programs, template VM 130,
  template emission 20, template plan, path/metadata/automation smoke: PASS.
- ASan+UBSan (`detect_leaks=0`) rebuilt on `6e09cf93`: template VM 130,
  tracking registry 19, tracking overlay 54, hybrid 84, v419 157: PASS.
- NHM complete fixture integration test (including targeted add/delete and
  external tracked-registry write): PASS; 249 tracked files up to date.
- Not completed: full `make test`/CI matrix, Windows-native/cross-platform
  runs, independent reviews, real 7.2M NHM / 17.36M Smithsonian end-to-end
  publication and search/index measurements, 10M post-mutation status, and
  any merge/tag/release.

## Audit adjustments and follow-ups

- The small fixture previously labelled `openai_lab` is the **Nift Labs** site
  and is renamed `nift_labs`; it is not evidence for the OpenAI SDK docs.
- The clean 1M/2M RSS result is parity with v4.21; the earlier 51% memory claim
  is withdrawn. No further reduction is claimed without an implementation.
- Binary identities are recorded in `round5/binary-hashes.json`. Global scaling
  and first-pass probe used the pre-VM-only build `774b0a...`; the VM matrix
  and final targeted comparison used `34219e...`. Full-build parity also has
  local 100k/1M measurements, while the three-way Linode 100k full times were
  single-sample and candidate +4.8% over v4.21 there (not reproduced as a CPU
  regression in controlled tmpfs/clean runs).
- The 1M single-edit 4,155 ms value remains a single-sample outlier: 100k and
  2M dirty edits improve, and 1M ten-page edits improve -16.5%; repeat when
  large-host budget permits rather than claiming a regression from one sample.
- First-pass validation/witness work remains inside the first incremental
  (7.97 s vs 2.82 s at 2M); we did not bypass the race-window contract.
  Moving witness creation into full build is a safe-future-work item, not a
  correctness shortcut.

## Files and evidence

`round5/` contains raw JSON, scripts and logs for all measurements above.
External migration repositories retain the uncommitted integration changes in
`naturalhistorymuseum-agent/{scripts/incremental.py,scripts/prepare_go/main.go,scripts/round3_fixture_tests.py}`
and `nift-experiments/smithsonian-agent/{scripts/incremental.py,scripts/prepare_go/main.go}`;
they were not committed or overwritten across sessions.
