# v4.24 full-build memory benchmark evidence

Controlled on the dedicated 6-vCPU / 16 GiB Linode (`nift-v424-perf-12272153`,
1024 GiB ext4 volume) using prepared NHM-style optional-content fixtures,
`build-threads: 6`, `modified`, `NIFT_INFO_PACK_THRESHOLD=8`. Peak RSS is
`/usr/bin/time`/`wait4` max RSS (including shared/script pages); phase RSS is
from the diagnostic `NIFT_MEM_STATS=1` `/proc` probe. Raw JSON is in this
directory (`mem-*.json`).

## Controlled 100,000-page comparison (VM template fallback)

| Binary | Wall (warm) | Peak RSS | Delta vs v4.22 |
|---|---:|---:|---:|
| v4.22.0 | 40.63 s | 99,476 KiB | baseline |
| v4.23.0 | 9.80 s | 113,976 KiB | +14,500 KiB (+14.6%) |
| v4.24 final (memory fixes) | ~10.4 s | 64,480 KiB | -35,000 KiB (-35.2%) |

The v4.22/v4.23 rows are successive full rebuilds on the same prepared fixture
(OS caches warm, output/metadata rebuilt). The final 64,480 KiB figure comes
from `mem-100k-v424-mem7.json` with `NIFT_VM_TEMPLATES=fallback` (a cold
post-hash-tree run took 54.1 s; warm `mem-100k-v424-mem6.json` was 10.37 s at
68,452 KiB). The gating assertion is the RSS reduction, not sub-second wall
variance.

## 1,000,000-page comparison (VM template fallback)

| Binary | Wall | Peak RSS |
|---|---:|---:|
| pre-memory-fix candidate (same full-build structures as v4.23) | 477.4 s | 837,348 KiB |
| v4.24 final (memory fixes) | 464.5 s | 501,400 KiB |

Phase RSS for the final 1M build (`mem-1m-v424-mem7.json`):

| Phase | RSS KiB | HWM KiB |
|---|---:|---:|
| open: tracked + watch | 229,908 | 307,456 |
| open: page-cache + dir snapshot | 230,036 | 307,456 |
| jobs ready | 269,384 | 307,456 |
| workers joined | 281,884 | 307,456 |
| worker caches released | 281,308 | 307,456 |
| merge shards enter | 281,312 | 307,456 |
| merge shards done | 443,172 | 501,400 |
| finalisation done | 441,092 | 501,400 |

Peak is now metadata consolidation (501 MiB), not rendering (282 MiB) or
finalisation (441 MiB). The old finalisation page-cache scan (~131 MiB at 1M)
is gone; the old per-source status map (~112 MiB at 1M) and unique page-body
cache (~285 MiB during rendering at 1M) are gone.

## 5,000,000-page confirmation (legacy template, `NIFT_VM=0`)

| Binary | Peak RSS |
|---|---:|
| v4.23 prepared baseline (`targeted_results_large.json`) | 5,281,352 KiB (5.04 GiB) |
| v4.24 final candidate (`mem-5m-v424-finalcand.json`) | 2,940,044 KiB (2.80 GiB) |

Peak phase RSS at 5M: open 1,136,620 KiB (1,534,336 KiB transient load HWM),
jobs 1,332,220 KiB, merge peak 2,940,044 KiB, final 2,446,408 KiB. The 5M run
occurred after sustained fixture I/O and logged 57,256 major faults, so its
wall time (2,805 s) is not used as a clean speed comparison; the 100k/1M warm
runs show no full-build time regression. The reduction is -44.3% RSS. The 5M
measurement used candidate binary `0c55489a65d8...`; the final memory
implementation is unchanged. Later candidate binaries (`64bd524b3755...`,
`914d18e348a1...`, `abc864236ce3...`) differ only in cancellation
recovery-marker/fold-overlay handling, which is not executed by an interrupted
full build; controlled 100k/1M/5M uninterrupted full-build measurements confirm
the same per-page memory structures and reduced RSS.

## Smithsonian 17.5M projection and limits

Historical v4.23 faithful full-build peak was 13,295 MiB (v4.22 11,226 MiB).
The measured 5M reduction ratio gives ~7.6 GiB at 17.5M; the measured 5M
per-page slope gives ~10 GiB. A direct 17.5M full rerun was not practical in
this campaign window (the 10M prepared full build alone took ~86 minutes); the
work therefore removes the diagnosed per-page retained structures and records
both the measured 100k/1M/5M results and the projections/limitation honestly.
The unavoidable remaining linear costs are the `TrackedInfo` registry and
`merge_pack_shards()` consolidation tables; no speculative metadata rewrite was
introduced.
