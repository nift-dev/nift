# Runtime 2.0 compatibility repair handover

## State

- Worktree: `/home/nick/Repositories/nift/runtime2-diff-cert`
- Accepted repairs:
  - `29785544` setenv computed argument.
  - `497708a3` eager replace/validate arguments plus v410 pins.
  - `a1026d56` computed substr/range/slice with safe literal proofs.
- Published release `v4.13.0` remains untouched.
- No release candidate, tag or public benchmark update has been made.

## R1 status

- Implemented in the working tree (no commit): a general native argument
  contract with eager fast-path calls, sequential evaluate+validate, lazy
  `get()` defaults, and staged filesystem path operands.
- `setenv`, `unsetenv`, `range`, `substr`, slice (array/bytes), `minify` and
  file-buffer edits use sequential validation; `obj.get(key, default)` is lazy;
  `cp`/`copy`/`mv`/`move`/`rm`/`remove` stage and validate each operand before
  the next and run exactly once.
- Removed the literal-only admissions (`eager_setenv`, `eager_all_args`,
  `eager_numeric_first`) and the `builtin-default:get`/`builtin-lazy-args:*`
  refusals. Pinned refusals now execute; the prepared-loop filesystem recipes
  pin the approved once-only result in
  `tests/data/v410-filesystem-r1-exact-once.json`.
- Tests: `tests/runtime2/r1_native_args.py` plus updates to `vm_builtins.py`,
  `vm_host.py`, the v410 parity/pins and read-limit mutant list.
- `test-rt-vm` still reports only the pre-existing b4_dispatch (7) and safety
  suite failures; no R1 family remains on a literal proof.

## R2-R11

Not implemented. See the campaign handover for required scope:
process APIs (`run`/`cmd`), prepared declarations, `inject`, filesystem APIs,
function shadowing, member/postfix expressions, interactive RC, expression depth,
streams/host APIs, concurrency.

## DX features

Not implemented: script-only `fn name(args)` and `nift run taskname`.

## Verification for accepted commit

- `python3 tests/runtime2/vm_builtins.py --nift ./nift --jobs 4` PASS
- `make test-runtime2-b5-evalorder` PASS
- `python3 tools/rt-lint.py src/rt` PASS
- Independent review PASS under clarified diagnostics policy.

## Next executable action

1. Independent review of the R1 implementation and its exact-once filesystem
   pins; then proceed to R2 process host APIs.
2. Keep using isolated worktrees/binaries; do not modify benchmark fixtures or
   shared work directories.
