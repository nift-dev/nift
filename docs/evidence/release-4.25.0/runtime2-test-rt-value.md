# Runtime 2.0 `test-rt-value` investigation (v4.25 vs v4.24)

The prior session left `test-rt-value` incomplete after a timeout. Investigation
established that the default `value-regress` deep-destruction probe (depth
1,000,000) is a pre-existing, heavy, superlinear test, not a task-runner hang
or candidate regression:

| Binary / depth | Time | Peak RSS | Result |
|---|---:|---:|---|
| v4.24 `value-regress` depth 100,000 | 1.30 s | 18,836 KiB | PASS 280 checks |
| v4.24 `value-regress` depth 200,000 | 6.66 s | 31,664 KiB | PASS 280 checks |
| v4.24 `value-regress` depth 400,000 | 72.34 s | 58,288 KiB | PASS 280 checks |
| v4.24 `value-regress` depth 1,000,000 | >120 s (timeout) | 98,664 KiB | still running, not hung |
| v4.25 `value-regress` depth 100,000 | 1.39 s | 18,808 KiB | PASS 280 checks |
| v4.25 full `make -j1 test-rt-value` (default depth 1,000,000 and all other value binaries) | 1,662 s (27m42s) | - | **PASS, RC=0** |

The full v4.25 target completed successfully; the log is in
`rt-value-full.txt`. No runtime value source changes were introduced by v4.25;
the only `src/rt` diff is the generated legacy-name word table refresh caused by
removing dead CLI task-runner code (reserved `kNames`/`kMethods` unchanged).
