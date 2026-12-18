# GitHub Actions evidence — final main commit caf0cb98

All 16 automatically triggered and manually dispatched workflows completed **success** on the final `main` commit `caf0cb98756b7f3db96733adc009411f935cb18e` (binary `0262bae6...`).

| Workflow | Trigger | Result | Run |
|---|---|---|---|
| Checkpoint 10 cross-platform equivalence | push | success | [50251835852](https://github.com/nift-dev/nift/actions/runs/50251835852) |
| Deep guards | workflow_dispatch | success | [50251951019](https://github.com/nift-dev/nift/actions/runs/50251951019) |
| FreeBSD | push | success | [50251835874](https://github.com/nift-dev/nift/actions/runs/50251835874) |
| Gate 6A-R vendored libffi | workflow_dispatch | success | [50251932938](https://github.com/nift-dev/nift/actions/runs/50251932938) |
| Gate 6B bytes value semantics | push | success | [50251835849](https://github.com/nift-dev/nift/actions/runs/50251835849) |
| Hosted certification diagnostic | push | success | [50251835947](https://github.com/nift-dev/nift/actions/runs/50251835947) |
| Init targets | push | success | [50251835766](https://github.com/nift-dev/nift/actions/runs/50251835766) |
| Large-site performance certification | workflow_dispatch | success | [50251941705](https://github.com/nift-dev/nift/actions/runs/50251941705) |
| Performance regression guards | push | success | [50251835860](https://github.com/nift-dev/nift/actions/runs/50251835860) |
| Process hardening contracts | workflow_dispatch | success | [50251960765](https://github.com/nift-dev/nift/actions/runs/50251960765) |
| Runtime 2.0 core vs runtime-2 regression suite | workflow_dispatch | success | [50251955742](https://github.com/nift-dev/nift/actions/runs/50251955742) |
| Runtime 2.0 cross-platform VM subset | workflow_dispatch | success | [50251946551](https://github.com/nift-dev/nift/actions/runs/50251946551) |
| Stage-1B identity native certification | workflow_dispatch | success | [50251937246](https://github.com/nift-dev/nift/actions/runs/50251937246) |
| Test integrity guards | push | success | [50251835856](https://github.com/nift-dev/nift/actions/runs/50251835856) |
| packaging matrix (build-only, non-publishing) | push | success | [50251835984](https://github.com/nift-dev/nift/actions/runs/50251835984) |
| v4.4/v4.5 cross-platform | push | success | [50251835902](https://github.com/nift-dev/nift/actions/runs/50251835902) |

## Superseded commit notes

Commit `7c20c21f` initially failed the Clang/MinGW warning gates (`next_parent` unused local and `cache` unused Windows parameter). Those were fixed in `e8db98e2`/`caf0cb98`; commit `e8db98e2` then exposed one more Windows-only unused lambda parameter (`updates`), fixed in `caf0cb98`. All other old-commit failures/cancellations were superseded by the final tree; the final `caf0cb98` runs above are all green.

Raw run and per-job records: `runs.json`, `jobs.json`, `superseded-7c20c21f.json`.
