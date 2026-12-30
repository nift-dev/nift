# v4.25.0 release-candidate identity and verification

## Revisions

- Branch: `v4.25-task-runner` (remote `origin/v4.25-task-runner` matched local
  `3cfeb758640bdb61a6464f6b430f762f4ac20a7f` at audit start).
- Baseline / target branch (`origin/main`):
  `bde95d34bac6848a52438d6a4f167cbda991f853`; merge-base with the candidate is
  exactly `bde95d34` (no target-branch commits outside the candidate history).
- Certified product/test basis: `c6cfa63dbdcd9fafe38135232e19cfc0120d1e87`.
- Release-preparation docs/evidence base: `47cde248bcaa501d3b81c6076468a1af7cbf28b4`.
- Final candidate adds only the Windows-specific warning fix required by Gate
  6A-R: `(void)spec;` under `#ifdef _WIN32` in `src/tasks/TaskRunner.cpp`.
  Tests tree remains `6be19a77…7c9ce`; `Makefile`, `.github/`, `scripts/`,
  `snap/`, `packaging/` and bindings are unchanged. The exact final branch HEAD
  and full tree are recorded in the campaign `PROGRESS.md`/`HANDOVER.md`,
  `release-4.25.0/release-manifest.json` and final delivery report. No release
  tag, merge, package publication or website deployment was performed.

## Tree identity

| Tree | SHA |
|---|---|
| `c6cfa63d` full tree | `f8b3b746e36a59cfa3855cadc91a62cb23f8c5a6` |
| Certified `src/` tree (pre Windows-warning fix) | `bb76dd0172224b38d42193167e893581776b9afd` |
| Final candidate `src/` tree (with Windows-warning fix) | `59855d7c4465d26d831b8aa2c56cff51108994d0` |
| Certified `tests/` tree | `6be19a77fab3f7c6f59661385106bb3b09e7c9ce` |
| `3cfeb758` full tree | `74787b445bd83d96dc4c55e5f14a58f8ce4c9fcb` |

`git diff --name-status c6cfa63d..3cfeb758` contains only:

- `benchmarks/website_regression_v425.py` (adds optional `--sections` selection
  and records selected sections in `meta.sections`; default full run path and
  measurement math are unchanged);
- `docs/TASKS.md` and `docs/evidence/release-4.25.0/*` evidence/report updates.

The release-preparation change set adds docs/evidence, benchmark
diagnostic/documentation artifacts, and prepared website/lab source outside
the Nift repository. The only product change after `c6cfa63d` is the one-line
Windows-only `(void)spec;` warning fix; tests, build configuration, CI and
packaging are unchanged. Linux/i386 compiled code is unaffected (the line is
inside `#ifdef _WIN32`), and the Linux binary hash remains `505eecf…f0f4ba9`.

## Certified binaries

- Linux x86_64 candidate: `505eecf1697c871bc2f7dfc207fabbcd9c76e5c7b283a263102895baaf0f4ba9`
  (fresh `make clean && make -j8 nift`, 136 s, RC=0).
- Linux x86_64 baseline v4.24.0:
  `1de2f2bc439097b1225755c16b4ab56e3e69d899f85b583542d1833f05ad35c9`.
- Linux i386 candidate:
  `0077073fb405ad5f2a14c9345bf5df3447da64c2760c923462aa61968b8a09a7`.
- Versions: executable and Snap metadata both `4.25.0`.
- Benchmark script IDs used for final evidence:
  `benchmarks/task_runner_v425.py` `975e6e2c4a3b13b15f333827edb6479737c9cd0f0d98cc536153226b530f88ed`,
  `benchmarks/competitive_runners_v425.py` `3a676cfee13b40750ba367627f903e8a27b00c63468075f490706e2e2f6c89e3`,
  `benchmarks/website_regression_v425.py` at final `3cfeb758`
  `2d6a91814e744b7a452eb9f79e65b2b5a9e182da03a85232432b79dd7e6b6d2b`.
  The optional `--sections` change only alters selection/metadata; the final
  10k/100k JSON evidence records the sections used and follows the same paired
  ABBA/mean/95%-CI formulas as the earlier full runs.

## Certification summary on certified revision `c6cfa63d`

All eight final workflow runs are green (runner-capacity cancellations were
rerun, not counted as passes):

| Gate | Run |
|---|---|
| v4.4/v4.5 cross-platform (Linux/macOS/Windows, 95 checks) | [52689318130](https://github.com/nift-dev/nift/actions/runs/52689318130) |
| FreeBSD 14 amd64 build/regression | [52689321903](https://github.com/nift-dev/nift/actions/runs/52689321903) |
| Init targets | [52689325845](https://github.com/nift-dev/nift/actions/runs/52689325845) |
| packaging matrix (build-only) | [52695451149](https://github.com/nift-dev/nift/actions/runs/52695451149) |
| Process hardening contracts | [52689337552](https://github.com/nift-dev/nift/actions/runs/52689337552) |
| Checkpoint 10 cross-platform equivalence | [52696238866](https://github.com/nift-dev/nift/actions/runs/52696238866) |
| Test integrity guards (including clean Linux `make -j2 test-all`) | [52689341045](https://github.com/nift-dev/nift/actions/runs/52689341045) |
| Runtime 2.0 cross-platform VM subset | [52689344752](https://github.com/nift-dev/nift/actions/runs/52689344752) |

Additional local certification on the product-identical source basis:
718/718 task checks, 95/95 portable checks, full `test-rt-value` RC=0 in 1662 s,
i386 24-check smoke + 718 + 95 with 0 warnings, and final benchmark/website
evidence in this directory. The final Windows-fix candidate must pass the full
15-workflow exact-commit set and non-publishing rehearsal; results are recorded
in the external campaign certification ledger (the candidate is frozen and no
evidence commit is made after certification starts).

## Merge and publication boundary

Merging `v4.25-task-runner` into `main` (currently `bde95d34`) would introduce
only the candidate history. However, `scripts/check_release_certification.py`
(used by `.github/workflows/release.yml`) requires **all 15 maintained
pre-release workflows plus a successful non-publishing Release artifacts
rehearsal on the exact tag commit** before publication. The eight workflow
runs above certify the product/test revision; after release-preparation docs
are frozen into the final candidate commit, the release manager must run the
remaining maintained gates/rehearsal on that exact commit (or otherwise follow
the handover freeze rule) before tagging or publishing. No product or
certification input changed, so no product test rerun was triggered by the
docs/benchmark-only preparation.
