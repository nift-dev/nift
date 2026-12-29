# Website-build isolation audit (v4.25 vs v4.24)

Fixture: ordinary Nift website project (tracked page with template and
`.nift/tracked.json`), built with `nift build --all`.

`strace -f -e trace=%file` was run on both binaries. The resulting file-syscall
sequences had the same count (82 lines each) and no `.nift/task-cache` or
`.nift/tasks` references for v4.25. The only differences were process memory
addresses in `newfstatat` arguments and expected ordering of identical calls.

Raw traces and per-call summaries are retained in the campaign evidence
directory (`website_isolation/`).

Task-runner suite also includes `test_website_isolation`, which runs a website
build in a project that declares cached tasks with inputs/outputs and asserts
that no `.nift/task-cache`, configured shared cache directory, or `.nift/tasks`
state is created.
