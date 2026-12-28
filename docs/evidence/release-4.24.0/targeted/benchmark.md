# v4.24 targeted-build regression and large-scale results

All Linode measurements used a dedicated temporary 6-vCPU / 16 GiB host
(`nift-v424-perf-12272153`, 1024 GiB volume), NHM and Smithsonian-shaped
fixtures, `NIFT_INFO_PACK_THRESHOLD=8`, `NIFT_VM=0`, `modified` incremental mode
and the two prepared fixtures `nhm-5000000` and `nhm-10000000`. Raw JSON is in
`linode_targeted_results_core.json` and `linode_targeted_results_large.json`.

## Targeted clean build and edit/restore

Worst-case v4.23 behaviour (full page-cache materialisation on every targeted
build) is restored to v4.22-level time/RSS by v4.24. Times are medians of the
raw samples; RSS is from `wait4` (`ru_maxrss`; the core harness includes a
~21 MiB parent floor).

| Fixture | Operation | v4.23.0 | v4.22.0 | v4.24.0 fix-candidate |
|---|---|---:|---:|---:|
| NHM 1,000,000 | targeted clean | 441.5 ms / 130048 KiB | 16.1 ms / 21436 KiB | 22.9 ms / 21436 KiB |
| NHM 5,000,000 | targeted clean | 847.5 ms / 651648 KiB | 8.1 ms / 22020 KiB | 8.0 ms / 22020 KiB |
| NHM 5,000,000 | edit / restore | 864.9 / 768.2 ms | 9.8 / 7.6 ms | 9.0 / 11.0 ms |
| NHM 10,000,000 | targeted clean | 1729.4 ms / 1299008 KiB | 9.9 ms / 22020 KiB | 9.6 ms / 22020 KiB |
| NHM 10,000,000 | edit / restore | 1656.7 / 2120.6 ms | 9.8 / 8.7 ms | 19.9 / 18.9 ms |
| Smithsonian 1,000,000 | targeted clean | 234.7 ms / 120576 KiB | 8.5 ms / 21436 KiB | 9.4 ms / 21436 KiB |
| Smithsonian 1,000,000 | edit / restore | 298.1 / 428.0 ms | 8.7 / 10.2 ms | 13.4 / 11.8 ms |

Local independent 1,000,000-page confirmation (`local_1m_before_after.json`):
v4.23.0 124.5 ms / 130904 KiB, v4.22.0 6.0 ms / 9420 KiB, v4.24 fix
5.7 ms / 9224 KiB; `NIFT_TARGETED_STATS` showed `partial=1 materialized=1
pack_materialized=0`.

## Large-scale global validation preserved

| Fixture | Operation | v4.23.0 | v4.24.0 fix-candidate |
|---|---|---:|---:|
| NHM 1,000,000 | global no-op | 789.4 ms / 81336 KiB | 774.5 ms / 82166 KiB |
| NHM 1,000,000 | status | 779.4 ms | 769.7 ms |
| NHM 5,000,000 | global no-op | 3320.6 ms / 377312 KiB | 3977.4 ms / 377308 KiB |
| NHM 5,000,000 | status | 3893.2 ms | 3198.8 ms |
| NHM 10,000,000 | global no-op | 69852.8 ms / 763784 KiB | 65362.2 ms / 748244 KiB |
| NHM 10,000,000 | status | 73608.2 ms | 67058.1 ms |
| Smithsonian 1,000,000 | global no-op | 1104.8 ms / 73262 KiB | 1061.5 ms / 73272 KiB |
| Smithsonian 1,000,000 | status | 1096.5 ms | 1081.7 ms |

Prepared full-build baselines (v4.23.0): NHM 5,000,000 1481.3 s / 5158 MiB;
NHM 10,000,000 5157.7 s / 10434 MiB. The 10,000,000-page full build took
~86 minutes, which is the reason full-build cancellation/resume was measured
on smaller scales rather than repeated three times at 10M.

Final candidate recovery verification: `tests/v424_cancel_resume.py` and the
Linode cancellation survey recorded zero unnecessary rebuilds; targeted builds
after a 1M resumed full build remained ~61 ms in the harness (100k ~31 ms),
and global no-op fast validation measured ~0.96 s at 1M. The final candidate
changes cancellation/fold-memory paths only and keeps the partial tracked path
and sidecar header-only refresh from the targeted fix.
