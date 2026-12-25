# CP24 Runtime 2.0 template prototype archive

Recovered from the preserved worktree `.cp24-recovery/implementation` and durable
Git references created on 2026-12-25:

- branch `archive/cp24-runtime2-templates` -> `47edff6f3f2d8ed2ac78589186cf440813016002`
- tag `archive-cp24-stage-a-47edff6f` -> `47edff6f3f2d8ed2ac78589186cf440813016002`

Commit chain (oldest first):

- `d1053739` CP24: freeze isolated template design and foundation boundaries
- `be412baf` CP24 foundation: add cold template append and borrowed page Host services
- `dbbaf9e6` CP24 foundation: compile admitted templates and cache isolate-owned code
- `58694917` CP24 foundation: bind sanitizer cache to compiler-discovered inputs
- `5689defc` CP24 Stage A: add invocation slots and exception-safe template cache retention
- `5f3e7dd2` CP24 Stage A: route explicit opt-in website compositions through the VM
- `5ebe7362` CP24 Stage A: preserve website Host context and verify invocation lifetimes
- `47edff6f` CP24 Stage A: admit invocation metadata in preflight-selected input paths

Decision records: `docs/runtime-2/decisions.md` D-053 (CP24 deferred), D-057
(CP25-R/CP25-L split), D-065 #5, D-067 #2d, D-077 #5; `docs/runtime-2/checkpoints.md`;
`docs/runtime-2/checkpoints/cp24-templates.md` at `47edff6f`.

The prototype is not merged into current `main` or v4.21.0. It implemented a
whole-template front end, `TemplateCache` (per-isolate, 16 entries/4 MiB),
internal append/binding/insert natives, original-source offsets, borrowed
`HostCallEnv`, and an explicit opt-in (`NIFT_VM_TEMPLATES=require`) narrow
composition adapter. Remaining refusals included front matter in content bodies,
dynamic/escaped input paths, metadata in general expressions, mixed executable
parents, imports/modules, control/script declarations, pagination, callbacks,
streams/handles and confined/rootless hosts. Its 100-page profile was 118,244,478
instructions (VM route) versus 99,185,184 (legacy), with compilation/lowering
dominating; it was never performance-accepted.
