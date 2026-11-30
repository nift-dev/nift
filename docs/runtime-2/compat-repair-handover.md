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

- `setenv`, `replace`, `validate`: accepted eager computed arguments.
- `substr`, `range`, `slice`: accepted only with a proven safe first/stop literal; otherwise refused.
- Still refused: `move`, `get()` defaults, and any additional registry entries.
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
