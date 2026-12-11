# Runtime 2.0 compatibility repair handover

Paused checkpoint for Operation Eleven Bananas (preservation before travel).
This file is the fresh-session entry point; the detailed campaign history and
per-repair evidence live in `docs/runtime-2/compat-repair-ledger.md`.

## Checkpoint

- Repository: `/home/nick/Repositories/nift/runtime2-diff-cert`
- Branch: `runtime-2-diff-cert`
- Paused local HEAD: `98500abc` (branch tip before this handover commit)
- Remote: `https://github.com/nift-dev/nift.git`
- Published release `v4.13.0` is untouched. No release, tag, merge to main or
  public benchmark change was made.
- The working tree was clean at pause; only ignored build artifacts and the
  normal build outputs are present.

## Closed repairs (9/11)

| Repair | Commit(s) |
|---|---|
| R1 native argument evaluation | `c613c33c` |
| R2 process APIs | `f84580ab` |
| R3 lexical declarations | `8f692a26` |
| R4 injection (JSON + live non-JSON) | `d32a4959`, `0c787e8a` |
| R5 filesystem APIs | `61209fdf`, `97b01a89` |
| R6 function shadowing | `1e421964` |
| R7 dynamic values + safe links | `c6595f44`, `f91c4cdf` |
| R10 streams/host APIs | `1aa8609e`, `88e2cb5f`, `55471ddc`, `97b01a89` |
| R11 concurrency | `e639b077`, `3ed0a9b8`, `3dbef8e4` |

Accepted architecture includes: general native argument contracts, first-class
commands/pipelines, lexical declarations, JSON and live caller-environment
injection with child-callable containment, unified task identity/cancellation,
task-scoped mutex ownership, general handle propagation/unwinding, dynamic
runtime-checked operations, safe-link chains, Host observer/write-ownership and
per-context path policy.

## R8 status (accepted increment, not fully closed)

Accepted at `b3389206`:

- Fresh session closures, closure factories, returned/nested closures and
  captured-cell mutation across interactive inputs.
- Retained aliases survive callable replacement.
- Persistent file/stream/command handles captured by synchronous session
  closures stay alive across inputs and close at session end.
- Failed cooperative session tasks abandon their dying handle graph (D-056).
- Handles cannot be transferred into thread/async tasks through callables,
  factories, aggregates or returns; async/thread tasks may create and use their
  own local handles.

Two R8 residuals remain and are still open:

1. Same-unit `P := 5; struct(P) { ... }` is refused by the pre-existing
   `struct-after-statement` fence (the cross-input form works).
2. Same-name lambda/schema call with arguments: constructor precedence/arity
   is only correct after the schema declaration has executed; before then the
   current script path can prefer construction over a live binding.

Two runtime schema-registration experiments were implemented and independently
reviewed, and neither was accepted. The first was unsound for order-aware
resolution (binding-before-declaration, unexecuted session declarations being
published, use-before-redefinition resolving to the new descriptor). A second,
more complete order-aware model passed the three rejected construction repros
but was rejected because construction after a redefinition through a
function/lambda/parameter still dispatched methods from the first declared
schema (silent wrong result). They are preserved only in local stashes
`stash@{0}` (v2) and `stash@{1}` (v1) plus `/tmp/r8-*.patch`; do not apply as-is.

Required design for the next attempt:
- construction resolution at runtime: if a schema of that name is currently
  registered, construct it (constructor precedence); otherwise fall back to the
  lexical binding/callable; a non-callable binding called errors normally;
- method dispatch must follow the constructed instance's descriptor version, not
  the unit's first textual declaration (v2 defect): either a registered method
  table per schema version or a conservative refusal when a redefinition makes
  the receiver version ambiguous;
- session schemas are published only when their declaration actually executes;
  a failed/unexecuted declaration must not become visible or replace the old
  schema;
- constructions before a later redefinition must use the currently registered
  old descriptor/recipe (instances already keep their descriptor); this needs a
  registered schema recipe (fields/initialisers/ctor), not just the compiled
  plan descriptor;
- keep static fast paths where the declaration is provably before the call.
R8 remains PARTIAL until this model (or an owner-approved intentional
restriction) is accepted.

## R9 status (CLOSED)

Expression depth is closed at `c5ba4c36`: iterative redundant-paren collapsing,
compiler nesting 256, parser expression depth 96, grouped-target rejection,
explicit stack/VM budgets, low-stack/adversarial coverage, linear deep Member/
SafeMember inference, and a repaired official parser oracle target. Intended
boundaries: grouped top-level output keeps a one-level conservative gap; the
pre-existing explicit legacy 512 KiB-stack fallback can SIGSEGV (not the VM
path); genuinely deep non-grouping shapes refuse cleanly.

R8 remains PARTIAL (see above). The two residuals require an order-aware runtime
schema model; do not apply the stashed experiment as-is.

## Fresh integrated inventory (current candidate)

At `4352440e`:

- `test-runtime2-b3`: PASS (485 checks).
- `test-runtime2-b4`: PASS (13,415 checks).
- `test-runtime2-safety`: PASS (1,163 cases + 33,512-program fuzz).
- `test-runtime2-deferral-dependencies`: PASS.
- `test-rt-handles` / `no_handle_strings`: PASS.
- CP19 resources: PASS (277 checks, both dispatches).
- Shared registry handles (mutex/atomic/channel) are now legal aggregate values;
  non-shared file/stream/process/command handles remain refused, including
  object literals. Compiler-built read_val/inject environments are exempt only
  internally and omit non-serializable bindings.
- `vm_former_replay` seed 1: PASS. The four former `calls-6` binding-type
  failures are approved only by an exact four-source witness set (source hash +
  complete legacy/VM stdout, exit and path-insensitive diagnostic), with
  positive/negative policy controls. No general wording rule is allowed.
- Remaining: `test-runtime2-vm-default` 60 failures and adversarial `names-*`
  97 differences. The VM-default failures are dominated by stale expectations
  that literal `run()`/`callable:run` must be refused/fallback after R2; they
  need reclassification, not runtime changes. The names differences need
  coherent R6 semantic grouping.
These are current observations, not accepted release conditions.

## Historical integrated verification failures (pre-existing baseline)

These reproduce at the pre-R4/R8 checkpoints and are NOT accepted as release
conditions; reconcile during closeout:

- `test-runtime2-b4` / b4_dispatch: 7 atomic/mutex interpolation failures.
- `test-runtime2-safety`: 465 problems.
- `test-runtime2-vm-default`: 60 failures.
- `test-runtime2-vm-former-replay`: 4 failures.
- B3 `session display-interpolation` mismatch (stops full `test-rt-vm`).
- CP19 `resources.cpp:73` file-handle session-finish failure.
- `test-rt-handles` / `no_handle_strings` gate.
- `test-runtime2-deferral-dependencies`.
- Adversarial `names-*` differences (97 in the default run).

Group by cause; baseline reproduction establishes attribution, not acceptance.
Do not weaken safety/negative controls or broadly regenerate goldens.

## Intentional boundaries to review, not silently reopen

- R3 has 3,220 exact forward-result pins (source hash + filename + complete
  legacy/VM results). They must correspond to documented intentional semantics.
- R4: live injection refuses child-created callable escapes, module-init
  injection keeps the Host-order refusal, and caller scopes over 1,024 bindings
  use the bounded read-only snapshot.
- R7: grouped inline-assignment receivers remain refused as the approved D2
  evaluation-order restriction; safe-link receivers are evaluated exactly once
  (intentional difference from legacy per-link re-evaluation).
- R2 entry-script `run()` keeps the accepted legacy process exception while
  `cmd().run()` uses modern Host safety defaults.
- R5/R10: build-write ownership protects owned outputs without mandatory
  project-root containment; TOCTOU/case/Unicode alias boundaries are untested.
- Website rendering remains on the legacy engine; only explicit build scripts
  opt into the VM, and website builds must not run the VM/compiler except the
  `@import` syntax-check boundary.

## DX / later campaigns (not started)

- Script-only `fn name(args)` syntax and `nift run taskname`.
- Broader benchmark compatibility rediscovery.
- Linode-only performance certification against v4.12.0.
- Cross-platform release certification.
- Release publication and competitive benchmark updates.

## Resume instructions (fresh session)

1. Work only in `/home/nick/Repositories/nift/runtime2-diff-cert` on branch
   `runtime-2-diff-cert`. Verify `git status` is clean and HEAD matches the
   remote branch.
2. Read `docs/runtime-2/compat-repair-ledger.md` for the detailed repair history,
   then this handover.
3. Start with the two R8 residuals (fix or record as intentional), then the R9
   focused closeout.
4. Then build a fresh integrated failure inventory against the current candidate,
   grouping by cause; repair genuine defects and reconcile obsolete expectations
   without weakening assertions.
5. Review the 3,220 R3 pins, the R4 containment/ownership barriers, the R7
   dynamic fast-path distinction, and the R2 process exception.
6. Run the complete integrated regression suite (in bounded batches if needed)
   and obtain independent campaign-level review before declaring completion.
7. Do not merge to main, publish a release, move `v4.13.0`, or publish public
   benchmarks in this campaign.

## Latest verification evidence (at pause)

Representative PASS suites from the accepted increments: R1 native args; R2
package/process/args-cmd; R3 declarations, prepared parser, vm-unit and
vm_parity; R4 injection normal+ASan; R5/R10 host-deps, ownership, read limits;
R6 shadowing/native qualification; R7 dynamic/postfix; R8 CP19 session,
session-async, resources and handle propagation; R11 cp22/cp23, cancellation,
mutants and allocation; plus cp25r/inventory, rt-lint, sanitizer and website/
template smokes. The pre-existing failures listed above remain outstanding.
