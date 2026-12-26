# v4.22 engineering campaign — round 3 (implementation, optimisation and Linode validation)

Worktree: `/home/nick/Repositories/nift/v422-work/nift`, branch `v4.22-campaign`.
Previous register: `round2-status.md`; baseline v4.21.0 `adce4c27`.

## Committed checkpoints in this round

| Commit | Scope |
|---|---|
| `abca2db9` | Tracking overlay ordering (add/remove/add), compaction metadata preservation, crash durability (`fsync` WAL/JSON/overlay + rollback keeps WAL on failure), automation/CLI mutation fixes. |
| `2ed565a6` | Template VM executes `@content`/`@input` at lexical insertion points, preserving host-observation and error ordering; composite `inject` + `@content` now admitted. |
| `a0dbe82a` | Hybrid-exp refresh overlay v2: binary shared-stamp table with IDs, 128-bit page-info identity, shared dependency status reuse via the build cache, corruption/compaction handling. |
| `44911c8c` | Tracking overlay compaction rebuilds the indexed base cache and layout index so subsequent mutations stay lightweight instead of falling into full registry rewrites. |
| `c65583b1` | Page-cache validation witness (stat/inode/ctime-bound, 2 s race window, timestamp-preserving tamper still detected); SSE2 path validation; reverse-slash directory-fd lookup with last-parent fast path; stable-key dependency status cache aliases; global no-op instruction reduction 901M -> 752M on the 100k NHM-shaped fixture. |
| `88bf3ddf` | Page-cache witness timestamp-preserving tamper regression (v419 suite 157 checks). |
| `bce087ac` | Recovery of a rolled-back mutation over an existing overlay preserves the prior overlay by refreshing its head stamp instead of deleting it/forcing a full parse. |
| `7fc9038a` | Experimental `NIFT_VM_TEMPLATES=fallback` mode reports admission refusals per page and falls back to legacy; rejected template units cached. |
| `92245eb8` | Bounded tracked-cache header `pread` for lightweight tracking open/mutation availability checks (removes full 153-510 MiB header reads). |
| `b849e442` | Clang move warning fix in rejected template cache. |
| `bc3e67cd` | Lazy `ScriptRenderHost` project-root discovery and registry loading; automation-only scripts stay lightweight (10M batch add 10: 4.6 s / 2.6 GiB -> 84 ms / 10.8 MiB). |

## Linode validation (Sydney, isolated campaign instance)

Raw evidence and scripts: `linode-round3/` (`infrastructure.json` records
instance `114818134`, deleted after extraction; migration instance `114812401`
untouched; cost ~$0.39). Full results summary in
`linode-round3/README.md`.

Highlights:
- Tracking mutation latency at 10M entries: 18.94 ms cold / 18.96 ms warm
  track, 20.68 ms warm untrack, candidate RSS ~10 MiB vs v4.21 77.2 s /
  32.8 s and 9.7 GiB. 1M/3M/7M warm track 8.5-13.6 ms; 1M/3M targeted
  publication after mutation 7.33 ms (vs 2.66 s / 8.98 s v4.21).
- Batch delete 10/100/1000 at 10M: 20/50/305 ms vs v4.21 60.9/64.0/— s.
  Delete 1,000 is ~300 ms constant (single JSON span patch + fsync).
- Compaction cost: 1M 2.35 s, 3M 6.50 s, 7M 15.44 s, 10M 22.62 s; indexed
  cache/index rebuilt and overlay resumes immediately.
- Interrupted recovery latency: 8-22 ms across 1M-10M for after-wal /
  after-json / after-overlay (SIGKILL verified).
- Hybrid-exp 100k touch-identical: 1.886 s and 0 page-info files rewritten vs
  legacy hybrid 17.34 s / 100,000 rewrites; overlay 6.69 MB vs 10.39 MB v1
  equivalent (-35.6%); subsequent no-op 0 hashes / 0 refreshes; relocation
  preserved outputs, reconciled 100k deps, no-op 0 hashes; corruption and
  forced compaction repaired safely.
- Template VM: admitted 50k migration-style template 4.25 s vs legacy 5.26 s
  and lightweight plans 5.03 s (isolated Linode), byte-identical output;
  real NHM agent template with cross-partial parent variable `d` admits 0 /
  50,000 pages (`template-condition-unadmitted`), fallback overhead ~2-3%
  after negative caching. VM remains opt-in.
- Global incremental: 100k no-op 171.5 vs 243.8 ms (-30%), edit 321 vs 392 ms
  (-18%), status 191.5 vs 250.6 ms (-24%); 1M no-op 1641 vs 2755 ms (-40%),
  edit 3565 vs 4350 ms (-18%), status 1735 vs 2439 ms (-29%). 1M full build
  single observation 273 s vs 221 s (flag for interleaved repeat; 100k and
  prior campaign full builds were parity).

## Validation run

- GCC and Clang `warnings-check` pass on the final source (zero first-party
  warnings).
- ASan/UBSan/LSan clean on `tests/v422_template_vm.py` (101),
  `tests/hybrid_exp.py` (77), `tests/v422_tracking_overlay.py` (53),
  `tests/v419_consolidated_metadata.py` (157), plus final normal-binary
  runs of `v421_targeted_modes.py` (57), `v421_portability.py` (30),
  `v422_tracking_registry.py` (9), `v422_targeted_validation.py` (39),
  `tests/path_safety_smoke.sh`, `tests/metadata_safety_smoke.sh`, and
  `tests/v44_automation_smoke.sh`.
- Not run: complete `make test` (long Runtime 2.0 suites), cross-platform CI,
  Windows-native runs, independent reviews, real migration corpus validation.

## Remaining engineering tasks

1. Resolve post-mutation `status`/full-overlay-load regression at 7M-10M
   (+11-12% vs v4.21) while keeping the fast no-op path from a fully built
   project (no-op at 1M is -40%).
2. Repeat 1M full-build A/B interleaved on a quiet host to confirm whether
   the +24% observation was host contention.
3. Real full-scale NHM 7.2M / Smithsonian 17.5M / Museums Victoria / ACL /
   Art Institute and OpenAI validation with built page-caches and actual
   migration templates; measure complete addition/deletion publication.
4. Windows-native tracks overlay and page-cache witness; retain POSIX/portable
   fallbacks.
5. Complete Runtime 2.0 cross-partial lexical variable visibility/subtemplate
   sharing if the VM is to serve real migration templates; otherwise keep it
   opt-in and rely on legacy + lightweight plans.
6. Full regression suite, cross-platform CI, metadata upgrade/downgrade
   matrix, independent architecture/correctness reviews and final release
   certification. Do not merge/tag/release without explicit authorisation.
