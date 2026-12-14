# Cross-platform certification checkpoint — 2026-12-13

Workflow: `.github/workflows/runtime2-cross-platform.yml`, dispatched on
`runtime-2-diff-cert`. Runs: `49114994925`, `49125338704`, `49135594981`.

## Reproduced failures / fixes

- Linux and macOS `Subset make targets` fail in `test-rt-value` at
  `tests/rt/value_destroy_oom.cpp:356` (`g_live != base.allocs`). Reproduced
  locally on the pre-G checkpoint `b36fb4f3`; the immediately preceding commit
  `4bb95e29^` passes, so the regression entered at `4bb95e29` (keyed-cell
  locations), which is also in the published v4.13.0 tag. This is a real,
  pre-existing value-destruction/OOM accounting defect and remains **OPEN**.
  **Resolved 2026-12-14:** allocation-stack instrumentation shows the failure
  is the R8 struct live-counter table (`live_counter_for`, added at `7af1ec7b`)
  retaining one host allocation per schema version, not the keyed-cell change;
  see `docs/runtime-2/evidence/value-destruction-20261214.md`.
- Windows named-task certification failed on JSON BOM and on the test helper's
  unquoted `&` echo. Fixes: ASCII config writes and delayed-expansion helper
  (`a9355236`). A repeated Windows run was not completed before this
  checkpoint.
  **Resolved 2026-12-14:** run `49172139511` (head `58bcf6ba`) passes the step.
  Remaining failures were a PowerShell argument-marshalling harness defect
  (embedded quotes stripped before nift saw them) and a real missing job
  object so force-killing Nift orphaned the task tree; see
  `docs/runtime-2/evidence/windows-named-tasks-20261214.md`.
- Windows VM subset reported safe-link/unary diagnostics whose VM and legacy
  paths differed only by the `vm/` vs `legacy/` directory. `r7_dynamic.py` now
  normalizes both slash spellings (`a31551e3`); unverified on a new run.
  Additional Windows-only harness defects found in run `49156018889`: pinned
  sources were written with CRLF (breaking LF source-hash pins), the
  binding-type witness path regex stopped at the drive colon, and vm_postfix
  replaced the temp directory by literal bytes. Fixed at `de909d30`; verified
  locally with a colon-bearing temp path.
- macOS `r5_r10_closeout` failed in `preexec_fn` setting RLIMIT; the harness now
  tolerates unsupported limits (`a31551e3`); unverified on a new run.
- Windows subset make-target failure was `test-rt-value` only; the kind-bits
  line is the mutant being correctly detected. The value fix above applies.

## Final three-platform result (2026-12-14)

Run `49176799657` at head `26429f69` completed **success on all three jobs**:

| Job | Result | Time |
|---|---|---|
| Linux Runtime 2.0 VM subset | success | 43m04s |
| macOS Runtime 2.0 VM subset | success | 54m03s |
| Windows Runtime 2.0 VM subset | success | 1h00m06s |

The Windows job passed every gate, including `Windows named task certification`,
`VM subset on Windows` and `Subset make targets on Windows` (embedding, value
layer, kind bits, source map). Linux and macOS passed `VM subset`,
`Subset make targets` (including `test-rt-value`) and the certification guard.
Artifacts: `runtime2-platform-subset-{linux,macos,windows}` and
`runtime2-windows-invocation`.

## Not done

- FreeBSD 14 qualification (D-152) has not yet been run for this candidate.
- Packaging and release artifacts are not prepared.
- No release, tag, merge or competitive publication was performed.
