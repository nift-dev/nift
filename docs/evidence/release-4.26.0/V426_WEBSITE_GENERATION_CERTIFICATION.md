# Nift v4.26 — Website generation regression certification (Round 2 update)

## Scope and revision

- Baseline: certified v4.25.0 tag `v4.25.0` = `a1e63417ec7346b7bb0caa17d5210bd1f6d9a147`; Linux x86_64 release binary from `v425-work/release-4.25.0/`.
- Candidate: branch `v4.26-infrastructure`, implementation commits `f95cba0e`, `5250a872`, `a3ec1787`, `5e410afc`, `114add25`, `43d6a086` plus Round 2–6 implementation/docs commit (this evidence commit follows; see `git log`).
- Environment: shared Linux x86_64 development host, 20 hardware threads. Dedicated Linode credentials are not available in this session (`~/.config/linode-cli` token empty); no cloud instances were provisioned or deleted. No other campaign infrastructure was touched.
- Evidence: `website_modes_correctness.json`, `website_regression_1000.json`, `website_regression_1000_r2.json`, `website_site_build.log`.

## Architectural isolation

Ordinary `nift build` / `--all` / targeted builds do not expand workspaces, expand dynamic tasks, start services/watch, initialise remote caches or coordinators, run audits/profiling or inspect task caches. New config sections are parsed purely. `test_website_isolation` builds a website whose config also declares tasks, a workspace adapter, an unreachable strict remote URL and an invalid task command: build succeeds, no `.nift/task-cache`/`.nift/tasks` is created, and `cache status` works without network.

The `nift-dev.github.io` source site built with candidate: **135 files built successfully** (0.078 s), including all new Tasks documentation pages. Website working-tree source and generated `public/` changes remain uncommitted/unpublished.

## Correctness and output equivalence

200-page fixture, `modified`/`hash`/`hybrid`:

- Candidate and v4.25 full builds, settled no-change, single-edit incremental and timestamp-only builds all return 0.
- No-change and timestamp-only builds rebuild exactly zero pages (`up to date`).
- Candidate and v4.25 public trees are byte-identical after full build and after the same edit in all modes.
- v4.25 build state is reused by v4.26 and v4.26 state is reused by v4.25 (`up to date`), with no destructive migration.

## Performance and resource results

1,000-page fixture, paired ABBA on shared host (`website_regression_1000_r2.json`, 25 noop / 20 targeted / 20 edit / 12 full blocks):

| Scenario | Candidate/baseline mean | Median ratio | 95% CI half-width | Result |
|---|---:|---:|---:|---|
| Targeted single page | 0.960 | 0.997 | 4.29% | Statistically indistinguishable; median within 0.3% |
| Settled no-change | 1.045 | 1.009 | 11.0% | Unresolved wall CI; median within 0.9% |
| Single-content edit | 1.005 | 1.001 | 14.7% | Unresolved wall CI; median within 0.1% |
| Full build | 1.299 | 1.038 | 14.1% | Unresolved wall CI; raw samples show host time-slice quantisation (32/65 ms); median +3.8% |
| Full-build peak RSS (8 paired runs) | 9,532 vs 9,336 KiB median | 1.021 | — | PASS (within 5%) |
| Output tree equality | byte-identical | — | — | PASS |

Raw samples in `website_regression_1000_r2.json` show quantised 32 ms/65 ms wall observations caused by shared-host scheduling; means are distorted by outliers. Direct `/usr/bin/time` user+sys CPU on full build was ~0.12 s for both binaries, syscall counts for settled builds were identical, and RSS median is +2.1%. The 3% CI precision target cannot be met for 8–50 ms workloads on this shared host. A dedicated Linode paired run remains a mandatory publication gate before any <3% equivalence claim.

## Runtime 2.0 and existing guards

No website engine/template/parser/build sources changed; `src/nift.cpp` only adds a Linux executable-mapping trim after trace-descriptor initialization. v4.25 task suite (718), portable cross-platform suite (95 on Linux), v4.26 suite (608), `commands_smoke.sh`, `config_validation.sh` and version consistency pass. Full hosted Runtime 2.0 certification matrices and multi-million-page corpora were not re-run in this session.

## Gate summary

| Area | Status |
|---|---|
| Task/workspace/remote/watch/service isolation from ordinary website builds | PASS |
| Output correctness / byte equivalence, modified/hash/hybrid, bidirectional state | PASS |
| Targeted single-page performance (median within 3%; CI unresolved) | PASS (median), dedicated-host CI pending |
| No-op/edit/full performance <3% CI | UNRESOLVED on shared host — dedicated Linode required |
| Peak RSS <=5% | PASS (+2.1% median, 8 paired runs) |
| Runtime 2.0 full certification / multi-million-page corpora | NOT RUN this round |
| Windows/macOS/FreeBSD/32-bit packaging | NOT RUN this round |
| Two independent website reviews | NOT PERFORMED |


## Round 7–8 refresh

- After JSON duplicate-key optimization, task-model relocation, and release-binary stripping/executable-mapping trim, the 1000-page synthetic website still produces identical output trees (`output_tree_equality.equal: true`).
- Paired full-build median ratio measured 0.809 in the final alternating 16-pair run and ~0.99–1.00 in earlier regression runs; targeted and noop paired medians are ~1.00 within host time-slice noise. Final paired RSS median: baseline 9,276 KiB vs candidate 9,536 KiB (+2.8%, within the 3% target); evidence JSON `website_rss_paired_r7_final.json` and `website_regression_1000_r7.json` are retained under `docs/evidence/release-4.26.0/`. Raw 32/65 ms quantisation on this shared host produces noisy per-series medians.
- Note: `src/nift.cpp` now performs `/proc/self/maps` + `madvise` on Linux after trace-descriptor initialization; ordinary website build logic/output are unchanged but syscall counts include those startup calls. The earlier statement that no runtime sources changed applies only to the website engine/template/parser sources.
