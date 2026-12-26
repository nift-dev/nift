# Exact-final v4.21.0 validation (commit `adce4c27`)

Release candidate: `adce4c27ecf288fc12db2bd703cef23657564d91` on
`v4.21-campaign` (includes the release notes, version bump, Homebrew
candidate version fix and the standard exit-77 Windows skip for the v4.21
suites). The earlier `2f072439` candidate differed only in the Homebrew
formula/workflow version injection and the four Windows-only skip exit codes;
all measurements below used the exact `adce4c27` binary.

## Local certification (exact commit)

- Full `make -j4 test` under `systemd --user` on disk-backed TMPDIR:
  **exit 0**; 51/51 Runtime 2.0 VM suites passed; run identity
  `head=adce4c27ecf288fc12db2bd703cef23657564d91 tree=f3ce25981323e96d94b04b7fcd71e6cec512ed43 dirty=0`.
- Deferred load-sensitive suite run exclusively: **exit 0** (v4.4 scaling,
  v4.8 map/set scaling, process capture, scripting perf, large-site scaling).
- `scripts/release_certify.py --jobs 8`: **29 passed, 0 failed, 0 skipped**.
- `scripts/test_integrity_check.py tests scripts`: **0 findings**.
- `make test-version-consistency`: **PASS** (`4.21.0`, Snap `4.21.0`).
- Prior targeted suites: scaling 61, modes 57, delta 24 (fault injection),
  portability 30; ASan/UBSan targeted passes; two independent reviews.

## Exact-final Natural History Museum agent benchmark

Fresh Linode `g6-standard-6` (`114713086`, ap-southeast/Sydney, 6 vCPU /
16 GiB / 315 GiB ext4, 20,775,168 inodes), same raw archive SHA-256
`d48dee82...e40db`, instance deleted afterwards (list empty). Project:
7,204,807 tracked pages, agent prepare 6m41s, baseline v4.20 `build --all`
27m18s / 4.68 GiB, 547,821,326 B `tracked.json`, 1,104,566,949 B page-cache.

| Workload | v4.20.0 | v4.21.0 candidate |
|---|---:|---:|
| Status | 47.96 s / 2.43 GiB | 42.30 s / 2.43 GiB |
| Global no-op build | 42.57 s / 2.00 GiB | 29.35 s / 2.00 GiB |
| Single targeted page | 16.54 s / 1.94 GiB | 0.192 s / 15.07 MiB |
| 10 targeted pages | 10.73 s / 1.94 GiB | 0.097 s / 15.02 MiB |
| 100 targeted pages | 10.33 s / 1.94 GiB | 0.173 s / 15.34 MiB |
| 1,000 targeted pages | 9.80 s / 1.94 GiB | 0.891 s / 15.87 MiB |
| 1,000 random targets | 11.01 s / 1.94 GiB | 1.402 s / 193.74 MiB |
| Genuine edit 1 / 10 | 10.04 / 11.70 s | 0.095 / 0.103 s |
| Genuine edit 100 / 1,000 | not paired | 0.164 / 0.721 s |
| Global single-record edit / revert | not paired | 41.81 / 26.81 s, marker+hash OK |
| Shared template status / targeted 1 | not paired | 16.17 s / 0.201 s, marker+hash OK |

All 1,000 sampled output hashes matched after edits and reverts; edit/revert
markers verified 1/1, 10/10, 100/100, 1,000/1,000; revert hashes 1000/1000;
mixed existing+missing returned correct rc=1. Metadata: V2 209,195,616 B ->
V5 383,011,668 B (+24.1 B/page); delta 886 B.

## Exact-final Natural History Museum faithful benchmark

Same instance, same snapshot; faithful prepare 6m46s, baseline v4.20
`build --all` 35m52s / 8.54 GiB; 1,131,409,397 B `tracked.json`,
2,174,490,704 B page-cache. Full output fits the 20,775,168-inode limit only
after removing the agent stage; agent stage was deleted after its evidence was
preserved.

| Workload | v4.20.0 | v4.21.0 candidate |
|---|---:|---:|
| Status | 51.94 s / 3.64 GiB | 40.25 s / 4.06 GiB |
| Global no-op build | 49.69 s / 3.65 GiB | 41.36 s / 3.65 GiB |
| Single targeted page | 29.87 s / 3.13 GiB | 0.397 s / 14.89 MiB |
| 10 targeted pages | 18.59 s / 3.13 GiB | 0.174 s / 15.22 MiB |
| 100 targeted pages | 17.91 s / 3.13 GiB | 0.294 s / 15.20 MiB |
| 1,000 targeted pages | 19.53 s / 3.13 GiB | 1.467 s / 17.21 MiB |
| 1,000 random targets | 19.42 s / 3.13 GiB | 3.013 s / 195.30 MiB |
| Genuine edit 1 / 10 | 17.30 / 17.18 s | 0.149 / 0.158 s |
| Genuine edit 100 / 1,000 | not paired | 0.252 / 1.077 s |
| Global single-record edit / revert | not paired | 60.68 / 59.72 s, marker+hash OK |
| Shared template status / targeted 1 | not paired | 42.79 s / 0.481 s, marker+hash OK |

All 1,000 sampled hashes and 1/10/100/1,000 edit markers/revert hashes passed.
Metadata: V2 727,940,645 B -> V5 901,756,700 B (+24.1 B/page); delta 1,344 B.
The first faithful bench run crashed after the candidate work at the template
path (`templates/record.html` is agent-only); the V2 cache was restored and the
complete benchmark rerun succeeded with `templates/partials/record.html`.

Raw evidence copied beside this report: `evidence/nhm-exact-final-results.json`,
`evidence/nhm-faithful-exact-final-results.json`, and their timing/log files.

## Required pre-release GitHub Actions (exact commit `adce4c27`)

All 15 maintained pre-release workflows completed successfully on
`adce4c27ecf288fc12db2bd703cef23657564d91` (macOS runner allocation required
retries; failures were cancelled queued macOS jobs only, never code failures):

| Workflow | Run | Result |
|---|---|---|
| Process hardening contracts | 51679330259 | success |
| Init targets | 51679335598 | success |
| Performance regression guards | 51679340792 | success |
| Hosted certification diagnostic | 51679345252 | success |
| Gate 6B bytes value semantics | 51679349539 | success |
| Checkpoint 10 cross-platform equivalence | 51679355951 | success |
| Stage-1B identity native certification | 51679361897 | success |
| Gate 6A-R vendored libffi | 51679366972 | success |
| v4.4/v4.5 cross-platform | 51679371622 | success |
| packaging matrix | 51679375693 | success |
| Test integrity guards | 51679379874 | success |
| FreeBSD | 51679383665 | success |
| Homebrew | 51679396982 | success |
| Snap | 51679388622 | success |
| Deep guards | 51679393020 | success |
