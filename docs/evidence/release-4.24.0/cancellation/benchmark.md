# v4.24 safe cancellation and resume benchmark evidence

Controlled on the dedicated 6-vCPU / 16 GiB Linode
(`nift-v424-perf-12272153`, 1024 GiB ext4 volume), prepared NHM optional-content
fixtures, `NIFT_INFO_PACK_THRESHOLD=8`, `NIFT_VM=0`, `modified` mode, 6 build
threads. `cancel_bench.py` runs an uninterrupted full baseline, then for each
point a fresh build is interrupted at the target percentage, followed by a
plain `nift build` resume, then global no-op and targeted checks. Peak RSS is
`wait4` max RSS; wall times include host/cache variance. Raw JSON is alongside
this file (`linode_final6_100k.json`, `linode_final6_1m.json`; earlier candidate
runs are retained as `linode_final2_*`, `linode_final4_*`, `linode_final5_*`).

Final candidate binary: `a34d21ce8a4f455840ed3b39705cb71578b5f06536d307bb4ec43c5348f94c2b`
(Linux x86_64, final streamed-fold recovery implementation).

## Final candidate results

| Fixture | Full baseline | Cancel point | Signal->exit | Preserved / pending / rebuilt | Resume | Combined | Cancel peak RSS | Resume peak RSS | No-op / targeted |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|
| NHM 100,000 | 28.8 s / 69.3 MiB | 50% | 282.6 ms | 48,854 / 48,854 / 48,854 | 5.3 s | 12.3 s | 80,148 KiB | 98,372 KiB | 136.5 / 30.8 ms |
| NHM 1,000,000 | 270.8 s / 584.4 MiB | 50% | 8,752.2 ms | 500,062 / 499,938 / 499,938 | 163.0 s | 302.8 s | 781,764 KiB | 1,007,756 KiB | 959.6 / 61.0 ms |

- `unnecessary_rebuilt = 0` and pending counts exactly equal rebuilt counts in
  both runs; metadata after resume folded back to base size
  (`319,585,274` bytes at 1M, was `517,384,311` after cancellation).
- At 100k the resume peak is 96.1 MiB versus a 69.3 MiB full build; at 1M it is
  984.1 MiB versus 584.4 MiB. Recovery inherently still holds the tracked
  registry, mapped base/delta inputs and the fresh consolidation tables; the
  final implementation avoids extra all-pages delta payload copies, overlay
  maps and one giant fold shard.
- Combined elapsed time includes in-flight cancellation, partial rebuild, merge
  and fold overhead and host variance. It was shorter than a full build on
  some runs and longer on this fast-cache 1M run (302.8 s vs 270.8 s); the
  contract is correct resumption of only pending work, not a guaranteed
  wall-time win at every cancellation point.

## Recovery memory progression (same host/volume, indicative)

| Candidate implementation | 1M cancel peak RSS | 1M resume peak RSS |
|---|---:|---:|
| Pre-fold-reset final | 845,552 KiB | 1,590,700 KiB |
| Fold reset before merge (`final2`) | 845,344 KiB | 1,238,284 KiB |
| Bounded fold shards + deferred compaction (`final4`) | 781,976 KiB | 1,303,916 KiB |
| Streaming append validation + mmap delta (`final5`) | 782,020 KiB | 1,008,848 KiB |
| Streamed fold over base + delta (`final6`) | 781,764 KiB | 1,007,756 KiB |

The final two reduce the 1M resume peak by about 37% versus the pre-fold-reset
implementation, but recovery is still heavier than an uninterrupted full build.
No direct 17.5M cancellation/resume measurement was run; huge-project recovery
memory remains an explicit limitation in the handover.

## Compatibility and fallback checks

- The 100k harness also ran the v4.23 fallback path for comparison: signal
  terminated the child with `-15`, `.nift/.unfinished` remained, and the next
  build conservatively rebuilt all 100,000 pages (`resume ~14.8 s`).
- Recovered output/metadata matched repeated clean and incremental checks in
  `tests/v424_cancel_resume.py` (247 checks), `tests/v424_cancel_smoke.py`
  (portable Linux/macOS/FreeBSD/Windows guard), and targeted/global fast-path
  checks after recovery.
