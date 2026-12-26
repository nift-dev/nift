# v4.22 engineering campaign — round 4 (integration, cross-machine hybrid and regression triage)

Worktree: `/home/nick/Repositories/nift/v422-work/nift`, branch `v4.22-campaign`.
Previous register: `round3-status.md`; baseline v4.21.0 `adce4c27`.

## Committed checkpoints in this round

| Commit | Scope |
|---|---|
| `dc8402ad` | Shared template globals across partials, lexical partial variable scope, Runtime 2.0 `@path`; real NHM agent template admitted 100% (50k/50k VM pages, 0 fallback). |
| `f493a648` | Sidecar-cache validation accepts newly added content parents without rejecting the indexed base cache; 7M local `status` 17.98 s -> 4.63 s with cache unchanged. |
| `fbbf7e28` | `nift track --batch <file|->` JSONL add/ensure/remove transaction; stable-key fast path for page-cache metadata; hybrid overlay recovery tests; batch/ensure tests (registry 19 checks). |

## Linode evidence

Raw files/scripts are in `linode-round4/`. Two campaign instances were used:
r4 (`114830900`, Sydney, g6-standard-6) and r5 (`114834518`, Sydney,
g6-standard-2); r5 was deleted after extracting evidence. The active
migration instance `114812401` was never touched. Credentials were read from
`~/.bashrc` only and never printed or persisted.

### Real-template Runtime 2.0 `@path`/cross-partial admission

`template_results.json`: 50,000-page NHM agent-template fixture on r4:

| Renderer | Wall | Peak RSS | Output |
|---|---:|---:|---|
| legacy | 10,885 ms | 68.8 MiB | digest `e41b56e5...523c796` |
| lightweight plans | 10,629 ms | 69.5 MiB | identical |
| Runtime 2.0 VM | **6,557 ms** | 76.0 MiB | identical |

The actual `templates/record.html` was admitted for 50,000/50,000 pages with
400,000 template executions and 0 fallback. `NIFT_VM_TEMPLATES=require` succeeds;
VM remains opt-in.

### 1M-page global regression triage (`regress_results.json`, `full_clean_results.json`)

Initial ABBA full builds were strongly affected by storage writeback/host
variance (base 243.7 s then 304.1 s; candidate 295.0 s then 296.3 s; ~1.1-1.2
GiB RSS). A controlled fresh-root run (`full_clean.py`, candidate first then
base after `sync` + 30 s quiet) measured **candidate 296.9 s / 1.204 GiB vs
base 290.8 s / 1.204 GiB (+2.1%)**. A controlled local 1M full build on tmpfs
(no storage/writeback variation) measured **base 89.9 s vs candidate 92.5 s
(+2.9%; user CPU 291.0 s vs 300.9 s)** with identical output counts. The earlier
+24% observation did not reproduce as a Nift CPU regression; a residual ~2-3%
candidate overhead remains documented rather than dismissed.

Clean 1M no-op/edit medians from the first uncontaminated pass: base 2,561 ms /
candidate **1,746 ms** no-op; base 4,636 ms / candidate **3,742 ms** single edit.
After the first tracking-mutation pass, candidate no-op/status stayed ~1.91-
1.95 s / ~515-577 MiB RSS; base page-cache/working set had grown to ~1.06 GiB
and ~6 s in that contaminated state, so base resume timings are not used as the
baseline for no-op/edit claims.

Tracking-mutation integration at 1M (built project; added page context present):

| Operation | v4.21 base | v4.22 candidate |
|---|---:|---:|
| `track` one new page | 14,471 ms / 2.05 GiB | **12.2 ms / 6.6 MiB** |
| `status` after track | 13,222 ms | **2,766 ms / 706 MiB** |
| targeted build of added page | 11,639 ms | **10.5 ms / 8.5 MiB** |
| `untrack` added page | 7,714 ms | **10.0 ms / 6.9 MiB** |

Candidate page metadata is compact (294.8 MB vs base 944.4 MB at this built
state), tracked registry is 146.9 MB vs 179.9 MB, and tracked-cache is equal
(124.0 MB). `regress_bench.py` was fixed to create the added page's injected
context before targeted publication.

### Genuine cross-machine hybrid-exp transfer (r4 -> r5)

`xhyb_r4_result.json`, `xhyb_r5_result.json`, `xhyb_check.log`: 100,000-page
hybrid-exp project built on r4, tarred (including `.nift/public/hybrid-refresh.bin`
6,688,933 B), extracted under a different root on r5, and reconciled.

- r4 full build: 16.66 s / 71.1 MiB; touch-identical template: 2.805 s,
  1 dependency hash (25 B), 100,000 metadata refreshes, 0 pages rebuilt;
  output digest `abe361e8...37b68baa`.
- r5 transfer reconciliation: 12.94 s / 148.5 MiB, 100,001 hashes
  (988,915 B), 100,000 metadata refreshes, 0 pages rebuilt; output digest
  identical to r4; overlay size unchanged (6,688,933 B).
- r5 no-op after transfer: 3.25 s / 67.5 MiB, **0 hashes / 0 refreshes**.
- r5 touch-identical: 3.75 s / 127.6 MiB, 1 hash / 100,000 metadata refreshes,
  output still identical.
- r5 single content edit: 2.85 s, one hash, output `T:T1|edited-on-r5`.
- r5 preserved-mtime same-length edit (`xhyb_preserved_mtime.json`): 3.20 s,
  one content hash, output `T:T2|bodyX` rebuilt (ctime/hash reconciliation).

This is a genuine two-Linode cache transfer with different checkout roots, not a
single-host relocation simulation. Outputs were never rebuilt on transfer.

## Migration-pipeline integration

- Added a transactional batch CLI interface: `nift track --batch <file|->`,
  JSON lines with `add`/`track`, `ensure` (idempotent add), and
  `remove`/`untrack` (idempotent remove). Operations are parsed/validated before
  mutating, applied in one overlay/WAL transaction, content files created after
  commit, and failures are atomic. Tests: `v422_tracking_registry.py` 19 checks.
- 7M-entry local registry experiment (`migration-integration.json`): direct
  external rewrite of `tracked.json` raised `status` from 5.05 s to **16.16 s**
  (2.30 GiB RSS) because the source stamp/cache invalidation forced metadata
  work; `nift track --batch` with 100 adds + 1 remove took **0.06 s / 9.2 MiB**
  and left `status` at **5.41 s / 2.08 GiB**. Single native track with valid
  indexed cache took 0.06 s / 8.3 MiB.
- Integrated the actual preparation scripts in
  `naturalhistorymuseum-agent` and `nift-experiments/smithsonian-agent`:
  incremental preparation now emits `generated/tracked-batch.jsonl` with
  `ensure`/`remove` operations instead of appending/rewriting tracked JSON;
  `scripts/incremental.py` runs `nift track --batch` as a `tracking_registry`
  stage before build. Both Go engines compile cleanly.
- NHM agent-200k integration copy: add event prepared context + batch in 0.022 s
  (0.004 prepare + 0.018 tracking stage), targeted build **8.1 ms**, output
  created; delete event prepared + batch in 0.056 s and removed the tracked
  entry. Search/sitemap stages were not exercised on this synthetic fixture.

## Validation run (this round)

- GCC and Clang `warnings-check`: PASS (zero first-party warnings).
- Normal binary: `v422_tracking_registry` 19, `v422_tracking_overlay` 54,
  `hybrid_exp` 84, `v419_consolidated_metadata` 157, `v422_template_vm` 107,
  `v422_template_emission` 20, `v422_template_plan`, `v421_targeted_modes` 57,
  `v421_portability` 30, `v422_targeted_validation` 39, path safety smoke,
  metadata safety smoke, `v44_automation_smoke` PASS.
- ASan+UBSan (`NIFT_BIN=.build/nift-sanitize`, `detect_leaks=0`):
  `v422_tracking_registry` 19, `v422_tracking_overlay` 54,
  `v419_consolidated_metadata` 157, `hybrid_exp` 84, `v422_template_vm` 107 PASS.
- Not run/pending: full `make test` matrix, cross-platform/Windows-native runs,
  real 7.2M NHM / 17.5M Smithsonian end-to-end migration benchmarks (no local
  full corpus), independent review sign-off, full roadmap/docs/website update.

## Remaining work

1. Full regression/certification matrix and Windows-native/portable verification.
2. Independent architecture/correctness review and fault-injection sign-off.
3. Real full-corpus NHM/Smithsonian publication measurements when accessible;
   migrate remaining migration preparation scripts to the batch interface.
4. Residual ~2-3% 1M full-build CPU overhead investigation/decision.
5. Update final evidence/progress register and prepare release recommendation;
   no merge/tag/release without explicit authorisation.
