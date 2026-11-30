# Runtime 2.0 compatibility repair handover

## State

- Worktree: `/home/nick/Repositories/nift/runtime2-diff-cert`
- Accepted repair: `297855444ff1f159d2a7205aa4449f651247dbf3`
  (`setenv()` computed arguments only).
- Published release `v4.13.0` remains untouched.
- No release candidate, tag or public benchmark update has been made.

## R1 status

- `setenv()`: accepted for statically-string argument 0; eager argument window.
- Still refused/general work required: `move`, `replace`, `substr`, `range`,
  `validate`, `slice`, `get()` defaults, and any additional registry entries.
- Error wording need not match legacy; successful behavior, order, side effects,
  exactly-once evaluation and safe error propagation must match.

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

1. Classify remaining R1 builtin argument-evaluation contracts from
   `src/ParserExpression.cpp`; implement only proven eager/deferred behavior.
2. Add positive/negative regressions to `tests/runtime2/vm_builtins.py`.
3. Run builtins, evalorder, lint and independent review.
4. Proceed to R2 process host APIs. Use isolated worktree/binaries; do not modify
   benchmark fixtures or shared work directories.
