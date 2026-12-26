# Linode round-3 evidence (2026-12-26)

Instance: `114818134` (`nift-v422-campaign-12252232`), `g6-standard-6`
(6 vCPU / 16 GiB / 315 GiB disk, 20,775,168 inodes), Sydney
`ap-southeast`, Ubuntu 24.04. Created for this session and deleted after
evidence extraction (HTTP 404 confirmed; ~0.39 USD). The migration session's
`114812401` (`nift-smithsonian-opt`) was left untouched. See
`infrastructure.json`.

All candidate runs used the worktree branch `v4.22-campaign` built from the
commits listed in `round3-status.md`; the baseline was the clean v4.21.0
release build from `adce4c27` (binary SHA-256
`8bec42717de322d4ef30ff1021558810574bb92b19ea5045cf2f26d0a768b6e2`, identical
to the official release binary). Scripts, raw JSON and logs are preserved in
this directory. No credentials are stored here.

## 1. Transactional tracking benchmark (`track_results.json`, `track_bench.py`)

Synthetic tracked-only projects (`NIFT_INFO_PACK_THRESHOLD=20000`, optional
content, modified mode), target-initialized caches; 1M and 3M also built all
outputs once for authoritative page-cache publication tests. Times are wall
milliseconds; RSS in KiB from `/usr/bin/time -f %M`. Candidate track/untrack
RSS was ~7-25 MiB; v4.21 RSS reached 0.94 GiB at 1M and 9.7 GiB at 10M.

| Test | v4.21 | v4.22 candidate |
|---|---:|---:|
| 100k track one | 1052.5 ms | **9.38 ms** |
| 100k untrack one | 356.1 ms | **9.21 ms** |
| 1M track one (cold / warm) | 8311.9 ms | **13.77 / 8.53 ms** |
| 1M untrack one | 3158.6 ms | **8.76 ms** |
| 3M track one (cold / warm) | 24066.2 ms | **17.79 / 10.79 ms** |
| 3M untrack one | 9752.5 ms | **10.14 ms** |
| 7M track one (cold / warm) | 53078.4 ms | **18.44 / 13.60 ms** |
| 7M untrack one | 22970.8 ms | **13.18 ms** |
| 10M track one (cold / warm) | 77218.3 ms | **18.94 / 18.96 ms** |
| 10M untrack one | 32778.6 ms | **20.68 ms** |

(10,000 entries is below the default 20,000 large-project threshold and uses
the full-registry fallback for both binaries: 103.0 vs 80.5 ms track.)

Batch deletes (single CLI mutation transaction) and mixed/repeated workloads:

| Scale | v4.21 delete 10 / 100 / 1000 | v4.22 delete 10 / 100 / 1000 |
|---|---:|---:|
| 100k | 535 / 526 / 764 ms | **12 / 31 / 290 ms** |
| 1M | 5243 / 5875 / — | **10.9 / 31.3 / 286 ms** |
| 3M | 16515 / 17911 / — | **15.8 / 38.2 / 328 ms** |
| 7M | 38879 / 42397 / — | **17.1 / 38.6 / 298 ms** |
| 10M | 60866 / 63997 / — | **20.0 / 50.0 / 305 ms** |

v4.21 batch-add via automation script at 100k: 10 = 6800 ms, 100 = 64744 ms,
1000 = 619383 ms; v4.22 before the lazy ScriptRenderHost fix: 107 / 559 /
8075 ms. Additional 10M lazy-host verification (`track_lazy_verify.json`
after commit `bc3e67cd`): add 10 = **84.0 ms / 10.8 MiB RSS**, add 100 =
**731.8 ms / 11.2 MiB** (previously 4.6-5.7 s / 2.6 GiB because any standalone
script eagerly loaded the full registry).

Targeted publication after mutation (requires an existing authoritative
page-cache; 1M and 3M were full-built in this run):
- 1M: v4.21 target build 2664 ms vs v4.22 **7.33 ms** (7.8-8.4 MiB RSS).
- 3M: v4.21 8984 ms vs v4.22 **7.33 ms**.
- 7M/10M synthetic fixtures were not full-built (inodes/time); their targeted
  build fell back to full metadata load (6.3 s / 9.1 s), so these are not
  publication measurements. The 1M/3M built-project targets are the credible
  <15 ms publication evidence.

Overlay compaction (candidate, after rebuilding the indexed base cache):
1M 2354 ms, 3M 6504 ms, 7M 15443 ms, 10M 22620 ms; this is a global
JSON+cache rewrite amortised over up to 2048 overlay operations (~11 ms/op at
10M) and subsequent mutations resume the overlay immediately.

Interrupted transaction recovery (candidate, commit `bce087ac` preserves an
existing overlay by refreshing its head stamp): 1M 9.85/8.78/7.79 ms,
3M 15.6/16.0/13.7 ms, 7M 16.5/16.3/15.7 ms, 10M 22.0/21.0/18.4 ms for
after-wal / after-json / after-overlay. `crash_rc=137` (SIGKILL) confirmed at
3M+.

Post-mutation `status` (not a global no-op on a fully built project): 1M
5036 -> 3207 ms (-36%), 3M 14110 -> 10659 ms (-24%), but 7M 31734 -> 35239
ms (+11%) and 10M 48767 -> 54729 ms (+12%) — recorded as an open regression
for the full-overlay load path at >5M scale.

## 2. Global incremental comparison (`global_results.json`, `global_bench.py`)

100k and 1M NHM-shaped agent projects (50k contexts per page subset, shared
templates/partials, per-page injected JSON), modified mode with authored
page-cache, separate hard-linked source trees, one full build per tree.
Repeated no-op samples (5) after a cold validation and a 2.3 s settle for the
page-cache witness. Single-edit samples (5) toggle a genuine generated-JSON
content edit on record 777.

| Metric | 100k v4.21 | 100k v4.22 | 1M v4.21 | 1M v4.22 |
|---|---:|---:|---:|---:|
| Full build | 18.82 s | 19.17 s | 220.7 s | 273.2 s* |
| Warm no-op build (median 5) | 243.8 ms | **171.5 ms** | 2754.9 ms | **1641.1 ms** |
| Single-page global edit (median 5) | 392.2 ms | **321.1 ms** | 4350.1 ms | **3565.4 ms** |
| `status` | 250.6 ms | **191.5 ms** | 2439.1 ms | **1735.3 ms** |
| No-op RSS | 58 MiB | 58 MiB | 503 MiB | 504 MiB |

\*Single unrepeated observation; host was shared with another active migration
Linode. 100k (cold + repeated dirty: 20.62 vs 21.30 s) and prior campaign
paired builds showed parity; flag the 1M observation for interleaved repeat.
Instructions for a 100k local NHM-shaped fixture (callgrind) dropped from
1.012B to 0.752B in this session via page-cache witness validation, SSE2 path
validation, cached parent-directory lookup, and stable-key dependency cache hits.

## 3. Hybrid reconciliation comparison (`hybrid_results.json`, `hybrid_bench.py`)

100k project with 2 dependencies per page (unique content + shared template).

| Mode | Full build | Touch-identical template | Info files rewritten | Subsequent no-op |
|---|---:|---:|---:|---:|
| modified | 6.92 s | 6.01 s | 0 (consolidated) | 147 ms |
| hash | 15.00 s | 3.69 s (100k hashes) | 0 | 3241 ms |
| hybrid (v4.21) | 15.37 s | 17.89 s | 100,000 | 3379 ms |
| hybrid-exp v4.22 | 15.21 s | **1.886 s** | **0** | **1278 ms / 0 hashes** |

Hybrid-exp metadata overlay v2: 100k records / 200k dep refs written to
6,688,933 B (66.9 B/page); the equivalent v1 text-stamp log would be
10,388,890 B (-35.6%). Shared template stamps are stored once and referenced
by ID (100,001 unique tokens for 200k refs). Metadata-only refresh wrote 0
page-info files and 4.79 MB of compact record payload (plus the shared stamp
table). Cross-machine/path relocation (`cp -a`, new path/timestamps/ctime)
reconciled 100k dependencies by hash without rebuilding any page, preserved
byte-identical outputs, and subsequent no-op performed 0 hashes/refreshes
(overlay compacted back to 6.69 MB). Corrupt overlay and forced compaction
repaired safely; the compaction run with `NIFT_HYBRID_OVERLAY_MAX_BYTES=4096`
rebuilt a valid v2 overlay and the following no-op did 0 hashes/refreshes.
10k reproduced the same shape (touch 197 ms vs 1655 ms for legacy hybrid;
overlay 658,933 B for 10k pages, -36.0% vs v1 equivalent).

## 4. Template rendering comparison (`template_results.json`, `template_bench.py`)

50k NHM-shaped pages with an admitted migration-style template using
`inject`, `page.name`, metadata expressions, conditionals, loops and
`@content`; isolated Linode:

| Implementation | Full build | RSS | Output files/digest |
|---|---:|---:|---|
| v4.21 legacy renderer | 5257.6 ms | 70.4 MiB | 50,000 / digest identical |
| v4.22 lightweight compiled plans | 5027.8 ms | 71.1 MiB | identical digest |
| v4.22 Runtime 2.0 bytecode (fallback mode) | **4245.9 ms** | 64.4 MiB | identical digest |

Real NHM agent-shaped template with a parent-declared template variable `d`
used from `@input` partials: VM admission **0 / 50,000 pages**, all fall back
with reason `template-condition-unadmitted` (cross-partial lexical variable
visibility). Fallback mode overhead after negative-rejection caching is ~2-3%
at 100k locally (9.68-9.75 s vs 9.48-9.59 s legacy/plans); the template VM
remains opt-in and is not enabled by default. 100k local admitted-template
build also verified byte-identical outputs (VM 3.10 s vs 8.18 s legacy).

## 5. Scope and outstanding work

- No real 7.2M NHM / 17.5M Smithsonian full-scale production reproduction was
  available inside this isolated session; results above are synthetic
  NHM-shaped fixtures up to 10M registry entries and 1M rendered pages.
- Windows-native tracking overlay and Windows page-cache witness remain
  unimplemented (portable fallbacks retained).
- Post-mutation `status` regression at 7M/10M needs profiling of the full
  overlay replay path.
- 1M full-build variance needs an interleaved repeat on a quiet host.
- ASan/UBSan, GCC/Clang warning gates and selected suites pass (see
  `round3-status.md`); complete regression suite, cross-platform CI and
  independent review are still required before any release.
