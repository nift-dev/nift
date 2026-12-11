# Runtime 2.0 compatibility repair campaign ledger

Campaign: R1–R11 compatibility repairs (Operation: Eleven Bananas).
Worktree: `/home/nick/Repositories/nift/runtime2-diff-cert`
Coordinator model: bounded implementation assignment -> independent review ->
finding resolution -> record -> next repair. Sequential only.

This ledger is the recovery point after context compaction. Keep it short.
Large logs belong in `docs/runtime-2/evidence/` or a scratch directory, not here.

## Scope

| ID | Repair | Status | Commit | Evidence / notes |
|----|--------|--------|--------|------------------|
| R1 | Built-in argument evaluation contracts | CLOSED | `c613c33c` | General eager/sequential/lazy/staged argument contracts; get present-null semantics; computed fs/env/range/substr/slice operands; obsolete literal admissions removed. |
| R2 | Process APIs (`run`/`cmd`) | CLOSED | `f84580ab` | Computed executable names/paths and general argument validation; first-class Command handles with arg/spread/cwd/env/stdin/stdin_text/stdout/stderr/append/stderr_to_stdout/pipe/run; multi-stage pipelines; result objects; session/function/loop/module contexts; R11 cancellation; Host SpawnRequest/SpawnStage reuse. |
| R3 | Prepared declarations | CLOSED | `8f692a26` | General lexical declarations in loops/functions: computed and binding-referencing initializers, parameters, nested scopes, aggregates/callables, modules/sessions. Prepared-decl-type, prepared-fn-unprepared and string-arg-type refusals removed; decisions and limits below. |
| R4 | `inject` | CLOSED | `d32a4959`, `0c787e8a` | Ordinary literal/computed-path JSON injection in scripts/functions/loops/modules/sessions; non-JSON expressions now execute against the caller's live lexical environment on the Runtime 2.0 compiler/VM: parameters/locals/globals/session cells, caller functions/lambdas/callables with shadowing and `native::`, local child declarations, scalar/aggregate mutation with const refusals, compound/incdec and exactly-once effects, nested injection, host/path policy, module/async contexts, and the JSON fast path. A caller scope over 1,024 bindings keeps the bounded read-only snapshot. Module-init host ordering remains the documented R1 restriction. |
| R5 | Filesystem APIs | CLOSED | `61209fdf`, `97b01a89` | Host copy, open_bytes, file read_bytes/read_all_bytes/cat run; R1 computed/staged arguments and R10 handle flow supply the rest. VM build scripts now carry Host observation, build-write ownership and the per-context path policy; see the closeout section below. |
| R6 | Function shadowing | CLOSED | `1e421964` | Reservation categories split; user functions/bindings shadow built-ins; `first` un-reserved; `native::` reaches public natives; lexical thread/map/set/stack resolution. |
| R7 | Member/postfix expressions | CLOSED | `f91c4cdf`, `c6595f44` | General grouped receivers; grouped struct receivers refuse before mutation. Dynamic/computed/chained receivers and full safe-link chains (member/index/method/call) lower to runtime-checked operations. Grouped inline-assignment receivers remain the intentional D2 evaluation-order restriction. |
| R8 | Interactive RC | CLOSED | `09b4311f`, `b3389206`, `49f2566a` | Session schema/value name coexistence, schema-constructor precedence, persistent closures and handles, plus order-aware schema registration and descriptor-version-aware method dispatch. |
| R9 | Expression depth | CLOSED | `a5a49510`, `c5ba4c36` | Iterative grouping, compiler/parser depth, grouped-target rejection, low-stack/adversarial limits; deep Member/SafeMember inference now linear and the official parser oracle target links; intended depth/stack boundaries documented. |
| R10 | Streams/host APIs | CLOSED | `1aa8609e`, `88e2cb5f`, `55471ddc`, `97b01a89` | Value I/O, arity crash fix, general handle propagation (args/returns/captures/stream results, unwind reachability, aggregate-store guard), and the closeout's observer/ownership/path wiring. Process host APIs are R2 (`f84580ab`); the R8 working-tree increment admits session closure captures while cross-isolate and aggregate-store refusals stay. |
| R11 | Concurrency | ACCEPTED (async values/sessions; module ruling preserved) | `e639b077`, `3ed0a9b8`, `3dbef8e4` | Future value flow; task identity/cancellation unification; task-scoped mutex ownership; allocation class fix; TransferGraph race fix; first-class async function/lambda values; persistent session scheduler; module-composition investigation (D-064 init/capture kept). |

## R1 detail

Accepted work before this campaign:

- `29785544` setenv computed argument.
- `497708a3` eager replace/validate arguments plus v410 pins.
- `a1026d56` computed substr/range/slice with safe literal proofs.

Campaign R1 implementation (working tree, no commit):

- **Contract:** a closed per-native argument contract shared by admission and
  lowering. Ordinary natives keep the eager contiguous window (fast path).
  `sequential_arguments` evaluates one operand, validates it (including file
  handle state), then evaluates the next. `lazy_default_argument` (`ObjGet`)
  evaluates the key once, branches on `has`, and evaluates the default only
  when absent. `staged_path_arguments` (`cp`/`copy`/`mv`/`move`/`rm`/`remove`)
  resolves and validates each path operand in order into a staged path array,
  then runs the operation.
- **Files:** `src/rt/natives/builtin.{h,cpp}`, `builtin_list.inc`,
  `native_contract.{h,cpp}`, `host_fs_write.cpp` (staged path execution),
  `compiler_native_args.cpp`, new `compiler_native_contract.{h,cpp}`,
  `compiler_dispatch.cpp`, `compiler_session_native.cpp`,
  `compiler_coro_admit.cpp`, `module_host_op.h`, `module_host_order.cpp`.
- **Removed obsolete admissions:** `eager_setenv`, `eager_all_args`,
  `eager_numeric_first`, `nonnegative_integer_literal`, the `may_fail`
  unobservable-later-argument gate for contracted natives, and the
  `builtin-default:get` / `builtin-lazy-args:*` refusals.
- **Preserved static refusals:** arity/typing/host-policy validation, spread,
  receiver-kind refusals, D2 fault-context for uncontracted built-ins, and
  genuine unsupported forms. Contracted natives now short-circuit a faulting
  operand themselves.
- **Dynamic/native:** `native::` filesystem calls use the staged contract;
  Dynamic `get` checks the receiver family before key/default evaluation;
  Dynamic sequential methods check the runtime receiver family before any
  operand. Tagged families that share the legacy string tag are distinguished
  by the internal family check.
- **Coro/module reasons:** staged path calls carry the source operation name,
  so `module-host-op:cp/remove` and `coro-blocking-host:rm` keep their reasons.
- **Filesystem exactly-once:** prepared-loop `move`/`copy` now evaluate each
  operand once. `tests/data/v410-filesystem-r1-exact-once.json` pins the
  approved once-only result; the legacy data rows remain the oracle.
- **Tests:** new `tests/runtime2/r1_native_args.py` (33 cases) and
  `make test-runtime2-r1-native-args`; updated `vm_builtins.py`, `vm_host.py`,
  v410 filesystem parity/pins, read-limit mutant TU list, and builtin counts.
- **Verification:** r1-native-args, vm_builtins, vm_subset, vm_host,
  vm_postfix, vm_depth, b5-evalorder, fs_freedom, host_deps/read_limit,
  v410 recipe parity+guard, cp17 handles/resource, cp22, cp23, cp19 session,
  session-async, cp25r, cp25r-inventory, rt-lint, targeted ASan/UBSan lanes
  all PASS. `test-rt-vm` still reports only the pre-existing b4_dispatch (7)
  and safety-suite (465) failures recorded at clean HEAD.

R1 residual:

- File-buffer edit methods (`insert`/`replace`) have sequential checks; their
  receiver-open precondition is checked before operands, but broader handle
  method families remain unchanged.

## R2 detail

Closed in the working tree (on top of the accepted `581128b4` increment).

- **General run():** any computed executable expression and executable path is admitted. Arguments use the R1 ordered
  helpers (`ProcessArg`/`ProcessSpread`), so scalar/array/spread rendering and validation are exactly run()'s existing
  rules; an invalid earlier operand suppresses later effects. Entry-script calls keep the historical legacy process
  flags; imported-module calls keep the Host safety defaults. `process_run` result objects are unchanged
  (`exit_code`, `stdout`, `stderr`, `launched`, `error`).
- **First-class cmd():** `cmd(...)` constructs a counted `HandleKind::Command` (`CommandResource`) through the CP17
  table. Counted Command/Process handles are returned as boxed VM values (`box_counted_handle`), so the script value's
  last reference drops the table reference and low `NIFT_HANDLE_LIMIT` loops/sessions/unwinds do not accumulate slots.
  Command values assign, pass, return, capture and run with handle identity/ownership; `.pipe(cmd(...))` copies
  stages. `.run()` consumes a snapshot and launches through `host::start_traced`; the builder is reusable and
  mutable after a run. Methods: `arg`, `spread`, `cwd`, `env`, `stdin`, `stdin_text`, `stdout`, `stderr` (second
  argument `"append"`, otherwise overwrite), `stderr_to_stdout`, `pipe`, `run`.
- **Pipelines and redirection:** 1..n `SpawnStage`s, cwd/env on every stage, stdin on the first, stdout/stderr on the
  last, per-stage stderr_to_stdout. Multi-stage results include `stages` with `launched`/`exit_code`/`error`; the
  top-level exit_code is the last stage. Partial exec failures are values, not launch errors. stdin/stdout/stderr
  paths pass the configured path policy.
- **Cancellation/resources:** a parallel worker's synchronous process wait polls R11 task cancellation and terminates
  the pipeline (`runtime.cancelled`) without leaking children; `NIFT_NO_PROCESS` short-circuits before side effects
  (cmd() construction remains allowed); `NIFT_READ_LIMIT` and heap capture bounds apply to the builder too. Zero-argument
  `run()` is a normal program error (never the internal-failure exit 70), and the cmd() argument diagnostic register is
  initialized/reserved before `ProcessArg`/`ProcessSpread`.
- **Intentional differences:** redirection is path-policy constrained; stdout/stderr bind at run() rather than at
  method-call time; `.arg`/`.spread`/`.stdin_text`/`.stderr_to_stdout` are R2 additions; cmd() uses Host safety
  defaults (own group, die-with-parent, no ENOEXEC shell fallback), while entry-script run() keeps the legacy exception.
- **Files:** `src/rt/host/process_handles.{h,cpp}` (CommandResource/kind), `src/rt/natives/host_process.{h,cpp}`,
  new `host_process_command.{h,cpp}` and `host_process_internal.h`, `builtin_list.inc`/`builtin.{h,cpp}`,
  `builtin_bind.cpp`, `infer.h`/`infer_callable.cpp`/`infer_builtins.cpp`, `compiler_process.cpp`,
  `compiler_call.cpp`, `compiler_native_args.cpp`, `compiler_rules.cpp`, `compiler_handles.cpp`, `expr_postfix.cpp`,
  `module_host_order.cpp`, `vm_builtin.cpp`, `vm_handles.cpp`, and the R2 test/inventory updates.
- **Tests:** extended `tests/runtime2/vm_package_process.py` (computed/path executables, scalar/array/spread,
  builder store/pass/return/reuse, arg/spread, pipelines, partial launch, redirection, cancellation, result fields,
  `NIFT_NO_PROCESS`, ENOEXEC, read limits); `vm_host.py`, `args_cmd` and mutants, `read_limit*`, `named_deferrals`,
  cp25 classification/deferrals, host-set, module-host-order, cp19 session/session-async, cp17/cp22/cp23 and their
  sanitizer lanes.

R2 residual: interactive/stream/start/detach process modes and run() option objects are not part of this increment.
The legacy builder's bind-at-call-time ordering is intentionally not reproduced.

## R3 detail

Accepted increment (commit `8dcd093b`):

- `prepared-decl-type` now admits the exact parameter-copy declaration
  `out := p` when every call passes a bare fractional double literal with
  nonzero fractional part and magnitude below 2^52. Integral-valued double text
  (`2.0`, `1e2`) stays refused because legacy value-types it as int.
- Soundness hardening: `outer_bindings_int_typed` now accounts for visible
  `ForBinding`, `Try` catch, `StructField` and `Declare` pattern names, closing
  a pre-existing int-path hole as well as the new fractional path.
- Files: `src/rt/prepared.cpp`, `src/rt/prepared.h`,
  `src/rt/prepared_outer.{h,cpp}`.
- Tests: `tests/runtime2/vm_records_coverage.py` (positive `2.5`; refused
  `2.0`, for-binding, compound large double), `vm_subset.py`,
  `vm_subset_gen.py`, `tests/rt/vm_unit.cpp`.
- Independent review: first attempt FAIL (for-binding scope leak; compound
  double magnitude unsound), fixed and re-reviewed PASS.
- Verification: vm_records_coverage, vm_subset, vm_subset_gen (500),
  vm_modules/globals/structs, b5-evalorder, cp25r, rt-lint, vm-unit all PASS.

R3 completion (working tree):

- **Semantics:** a declaration is resolved and typed from its own lexical scope
  and initializer on every path. Loop bodies and functions called from loops no
  longer use legacy's caller/preparation-scope typing: `a := 2.5; b := a` binds
  `b` from the local `a`, and a parameter copy `out := p` keeps `p`'s declared
  type. Binding types remain the established textual declaration types (D-046
  #1); the deliberate difference is that one lexical rule applies everywhere,
  not legacy's prepared value typing/caller capture. Assignment checking uses
  the declared binding type in loop code and at top level alike (`CheckAssign`
  no longer value-types loop writes), and parameters are lexical declarations
  for later writes (`fn(f(x)) { x = 1.5 }` runs with a double parameter and
  rejects an int/string parameter). Literal-only outer bindings keep the
  previous conservative admission where it protects a real diagnostic
  difference.
- **Removed:** prepared-decl-type, prepared-fn-unprepared, string-arg-type, the
  outer-binding/fractional-double/module-integer proofs, the M12 mutant, the
  parameter-copy and known-refused fixtures, and the generator's declaration
  narrowing. `rt/prepared.cpp` now only marks loop-called functions and
  prepared-lambda typing facts used as context information; `prepared_outer`
  keeps only `prepared_lambda_literals`.
- **Kept:** genuine language/safety refusals (patterns, const, alias
  arguments, comparison chains, modulo/string-append context differences,
  unsupported forms), the prepared parser port (still used by unrelated
  context checks), and every module/session/host gate.
- **Tests:** new `tests/runtime2/vm_r3_declarations.py` (ordinary/computed,
  params/locals, nested scopes, aggregates, callables, numeric spellings,
  valid/invalid writes, declared-type assignment consistency in loops and top
  level, parameter lexical writes and negatives, exactly-once, strings, module
  and session); `vm_subset`/generator (seeds 1-3, declaration narrowing
  removed), `vm_records_coverage` (obsolete parameter/outer proofs removed),
  `vm_modules/_globals/_structs`, cp11 corpus with `.r3` pins, vm_unit,
  vm_known_refused, b4 A14 retargeted to the declaration logic plus a refuse
  fixture, cp25 classification/deferrals, the R3 class policy in
  `tools/rt-diff/policies/r3-declarations-vm.json`, and the R3
  approved-difference policy in `vm_policies.py`/`vm_parity.py`.
- **Verification:** R3 suite, vm_subset + gen seeds 1/2/3, vm_records,
  vm_modules/globals/structs, vm_parity, prepared-parser unit, vm_unit, b5
  evalorder, b3/b4b, b4 mutants (A1-A18 + S10), vm_builtins, cp19
  sessions/session-async, cp25r + cp25r-inventory, rt-lint, the
  website/template import/template smokes, and sanitizer R3/records/subset
  lanes all PASS. `test-rt-vm` still has the pre-existing b4 dispatch (7) and
  the clean-HEAD adversarial `names-*` differences; b4 itself was re-run and
  shows the same seven unrelated mutex/atomic cases.
- **Residual:** literal-only bindings from an outer scope retain the old
  loop-context assignment refusal, and prepared analysis still marks loop
  callers for unrelated wording/context decisions. Neither blocks an ordinary
  declaration in a loop or function.

## R4 detail

Accepted increment (commit `4a8e974b`):

- The guarded imported-package process-JSON admission additionally accepted
  `inject("path")` when the path is a plain string literal (no backslash, no
  `$[`) whose decoded bytes equal the decoded initializer of the stable local
  used by `cmd(...).stdout(local)`.
- All prior conditions still apply: imported struct-method scope, recognized
  JSON backend, stable non-reassigned target, dominating success guard, and the
  sqlite empty/trim guard.
- Files: `src/rt/compiler_process.cpp`.
- Tests: `tests/runtime2/vm_package_json.py` positive literal cases for both
  backends and both engines, mismatched/non-plain refusal controls, and an
  extended admission mutant for the equality/plainness proof.
- Independent review: PASS. Verification: vm_package_json, package-json mutant,
  vm_host, deadcode admission, cp25r, rt-lint all PASS.

General R4 (working tree, no commit):

- **JSON:** `inject(path)` is an ordinary Host read (`BuiltinId::Inject`), no
  process/package guard. Literal and computed paths; strict JSON
  objects/arrays/scalars; top-level JSON strings keep legacy's scalar/escape
  and `$[...]` semantics; read limits, `NIFT_FS_ROOT`, Host `inject` trace and
  dependency observation; scripts/functions/loops/modules/sessions and
  process/filesystem-produced files. The old package process-success /
  literal-stdout-target admission (`package_json_source`,
  `ProcessInjectJson`, `host_inject_json`) is removed.
- **Live expressions:** non-JSON sources compile and run on the Runtime 2.0
  compiler/VM against the caller's live environment. Visible parameters,
  locals, plain globals and session cells are supplied as live cells or shared
  plain global slots. Caller named functions/lambdas/callables execute with
  their own code, arity and captures; shadowing and `native::` qualification
  are ordinary. Binding identity is by declaration, so same-named
  parameters/locals/blocks/loops never alias a top-level slot by register
  coincidence. Injected declarations are child-local. Scalar/aggregate
  assignment, compound assignment, increment/decrement and mutating methods
  run through the ordinary compiler/VM, with const refusals preserved,
  const bindings never written back, and pending plain local/global writes
  committed only after success. Lambdas containing inject capture the enclosing
  lexical bindings they may need. Nested injection inherits the environment and
  protection list. Host operations use the caller's Host trace and path policy;
  opaque handle results are refused. Caller-owned callables remain valid
  values, including nested in caller aggregates; a conservative VM store
  barrier prevents any child-created callable (including nested values) from
  entering caller-owned cells/aggregates as either key or value, with
  depth-independent iterative scans for arbitrarily nested values and
  result/commit checks as a second barrier; completed Future result/error
  payloads are traversed too. Staged adoption is tainted: a child
  container stored into caller-owned state and all its descendants become
  caller-owned for the rest of the run, so a later fill with a child callable
  is refused. A post-run scan of all caller roots (const/non-commit, closure
  cells, nested-inject roots) retains the owning child Program on any residual
  escape and fails safely. Child-local callables may be stored and called inside
  the child unit, including child-local map/stack containers.
  Opaque visible bindings are echoed through
  the write-back path without entering the child environment, so unrelated
  injection succeeds while naming one still refuses. Module-init host ordering
  stays the documented restriction.
- **Bound:** above 1,024 visible bindings the expression branch keeps the
  bounded read-only snapshot evaluator, preserving the JSON fast path's branch
  distance. The snapshot protects caller named functions/callables (including a
  shadowed `inject`), so they cannot leak to built-ins or a nested Host read;
  live mutation/callables are refused rather than silently changed.
- **Contract:** `docs/runtime-2/checkpoints/r4-injection.md`.
- **Tests:** `tests/runtime2/r4_injection.py` (permanent positive/negative/
  composed suite covering live locals/params/globals/session, caller
  functions/lambdas/callables, shadowing/`native::`, child declarations,
  scalar/aggregate mutation and const, compound/incdec, nested injection and
  protections, side-effect order/once, limits/recursion, failed-eval recovery,
  module/async contexts, host/path policy, handle restrictions, the large-scope
  fallback and the JSON fast path), `vm_host.py`, updated `vm_package_json.py`.
- **Files:** `src/rt/compiler_inject.cpp`, new
  `src/rt/read_value_inject.{h,cpp}` and
  `src/rt/read_value_inject_support.{h,cpp}`, `read_value_eval.{h,cpp}`,
  `compiler.{h}`, `compiler_expr.h`, `compiler_session.cpp`,
  `compiler_interp.cpp`, `compiler_closure.cpp`,
  `compiler_collection_lambda.cpp` (lambda bodies are compiled for dynamic
  callers), `natives/builtin.h`, `vm.{h,cpp}`, `vm_builtin.cpp`,
  `vm_session.cpp`, and the hosted-symbol allowlist/test updates.
- **Review fixes:** live binding identity is compared by declaration, not
  register, so same-named params/locals/blocks/loops cannot alias a top-level
  slot or bypass const; const bindings are never written back. The >1,024
  snapshot path protects caller named functions/callables, including a shadowed
  `inject`. A lambda containing inject captures the enclosing lexical bindings
  it may need. Child-created callables are refused as results/commit values
  (no dangling Proto). The containment barrier also covers const aggregates,
  closure-captured arrays, nested containers and in-place mutators, rejecting
  before the store, and guards map keys as well as values. Containment and
  caller-owned heap collection are iterative and depth-independent, so a child
  callable wrapped in >128 nested containers is still refused, and completed
  Future payloads are traversed. The whole-token protection scan includes
  declaration-led scripts, so a shadowed `inject`/`copy` cannot fall through to
  Host/builtin behavior. Staged adoption
  adds newly stored child containers and their descendants to the caller-owned
  set, and all caller roots are rescanned after the run. Child-local callable
  storage/calls are admitted, including map/stack containers. Opaque bindings no
  longer create unmatched commit keys. Atom-id overflow is a compile failure,
  not a skipped key. The child VM inherits the caller task identity for
  cancellation.
- **Inventory:** `cp25r` and `cp25r-inventory` remain green; the inject union
  and its named deferrals are unchanged.
- **Verification:** r4-injection, r7-dynamic, vm-subset(+gen), vm-builtins,
  cp17 handles, cp22, cp23, cp19 session/session-async, cp25r+inventory,
  r5-r10, host-deps, rt-lint(+boundary), website/template smokes and targeted
  ASan/UBSan lanes pass. `test-rt-vm` reports only the pre-existing baseline
  failures.

R4 residual:

- An `inject` during module initialisation keeps the R1 module-host-order
  refusal (a linked module's top-level read cannot be ordered against later
  imports).
- A non-JSON caller scope over 1,024 bindings keeps the read-only snapshot
  contract rather than live mutation; caller named callables remain protected.
- A directly spelled `.json` path does not force caller lambda bodies to
  compile; computed/non-`.json` paths conservatively may because source
  classification is a runtime property.
- `~` expansion follows the ordinary VM Host path policy in standalone
  scripts, while the legacy `inject` built-in joined the project root without
  expanding it; this pre-existing path-policy difference is recorded, not
  silently changed.

## R5 detail

Accepted increment (commit `61209fdf`):

- Host `copy(src..., dst)` overload (>=2 args) reuses the existing host cp path;
  1-arg `copy` remains `FnCopy`; user bindings still win.
- `open_bytes(path)` admitted (native already existed) with read limits and
  existing error mapping.
- File-handle `read_bytes(n)`, `read_all_bytes()` and `cat()` added using the
  existing bounded file buffer and output channel.
- Registrations: builtin list/table, binding/inference, host ordering, host-set
  inventories, module-host order, cp17/read-limit/cp25 coverage.
- Independent review: first pass FAIL (stale B4b `HostOpenBytes` identity probe),
  fixed and re-reviewed PASS. Extra cleanup: B4b HostLs/FnMinify reclassification,
  `copy` in EFFECTFUL, stale open_bytes docs, dead cp16 N1 branch.
- Verification: vm_host 207, cp17 handles 27, read_limit + 40 controls,
  host-set 211/mutant, module-host mutants 5/5, inventory links 11/11, cp25r,
  vm_builtins, b5-evalorder, guardoff/B4b 6557, builtins-unit 1540, rt-lint all PASS.

R5 residual: computed later filesystem arguments and per-argument validation
still need the general native-argument protocol (R1); handle flow through
functions/returns/captures, observer wiring, build-write ownership, missing
`read_val`/stream insertion and full path-policy parity remain.

## R6 owner ruling (Phase III, authorized)

The owner authorized R6 with this policy:

- User-defined functions and callable bindings may generally shadow built-ins.
- Separate reserved syntax, reserved constructs, template metadata, invocation
  bindings, registered built-ins, and user definitions. Built-in membership
  alone does not reserve a name.
- `native::` must provide explicit access to registered native functions,
  including shadowed ones. Keep the mandatory `native::` rule for the seven L6
  filesystem natives.
- Remove the special `first` reservation unless a concrete requirement exists.
- Preserve `args`/`cmd` special invocation and genuine language reservations.
- Implement consistent callable resolution across compiler, inference, modules
  and sessions; record the decision and reconcile D-009#3/D-182 and tests.

## Fixed defect (Phase IV)

- `88e2cb5f`: wrong-arity call to a struct-returning function inside another
  function no longer SIGSEGVs. Root cause: textual-type ArgUse recorded every
  operand before arity validation and the observable-name fixpoint indexed past
  a zero-parameter callee's vector. Fixed with parameter-bounded recording plus
  a defensive check; arity-safety regressions and sanitizer coverage added.

## R7 detail

Accepted increment (commit `b5bc284f`):

- Parenthesised/grouped receivers now work as ordinary member/index bases:
  `(a)[i]`, `(f()).m()`, `(f().k)[0]`, nested groups and multiline grouping.
- Grouped call callees `(f)()` and grouped inline-assignment receivers remain
  refused (the latter is the approved D2 evaluation-order restriction). Grouped
  safe links are supported by the later R7 safe-link composition work.
- Receiver-prefix and loop-context diagnostics are reproduced for the general
  cases; positions are handled with outer/inner receiver-site propagation.
- New `tests/runtime2/vm_postfix.py` (213 programs) is wired into
  `RT_VM_SUITES`/`test-runtime2-vm-postfix`; cp25 sightings updated.
- Independent review: multiple FAIL cycles found genuine grouped-chain wording
  and position defects; each was fixed and re-reviewed. The remaining
  differences are diagnostics-only in exotic deep-group/ternary contexts and
  fall under the owner's relaxed wording policy (message, stdout and exit are
  correct; no side-effect divergence).

R7 residual: loop/fn-loop member reads on call results (pinned L43 wording),
array concatenation inside grouped receivers (`type:+`), and grouped
inline-assignment receivers (`(b = [20]).size()`). The last is the approved D2
evaluation-order restriction, not a missing capability: accepting it would
admit a divergent receiver/assignment order. Full safe-link chains (member,
index, method and call links, mixed safe/plain, computed keys/arguments, and
safe collection callbacks) now lower; their receivers are intentionally
evaluated once rather than legacy's per-link re-evaluation, and an ordinary
null link value does not short-circuit a following plain link. Diagnostics
wording/position for deeply nested grouped receivers may differ from legacy but
is correct and safe.

## R8 detail

Accepted increment (commit `09b4311f`):

- A session struct schema and a value binding may share a name, matching legacy
  (`struct(P){...}; P:=5` and `P:=5; struct(P){...}` across session inputs).
- Schema metadata stays separate from the value symbol; publishing a value does
  not erase the schema. Struct-vs-struct replacement, struct-vs-fn conflict,
  fn-vs-value `session:redeclared`, dynamic-shadow and binding-contract guards
  are retained.
- `P()` resolves to the schema in every expression position when a schema
  exists (return, argument, array element, assignment RHS, nested chains),
  matching legacy precedence; without a schema, callables resolve as before.
- New `tests/runtime2/cp19/session_namespaces.py` (39 observations) wired into
  the CP19 target; CP19 stale witnesses refreshed only where HEAD had already
  moved with B5/bytes work (verified by a detached HEAD build).
- Independent review: first pass FAIL (high-severity `P()` precedence defect in
  non-declarator positions; unjustified vm_default change). Fixed and
  re-reviewed PASS.
- Verification: session_cli 120, refusal 32, callable 132, struct 81,
  boundary 25, namespaces 39, args_cmd, both vm_default runs, cp19 session 405,
  mutants 7, proof, cp25r, rt-lint all PASS.

R8 working-tree increment (no commit; R8 closure/handle session gaps):

- **Fresh closure captures and factories.** A persistent lambda/function
  parameter with no call in its defining unit is no longer refused when used
  by a fresh closure. The compiler lowers that unproved parameter's operations
  through the existing R7 runtime-checked dynamic forms, so a factory or
  returned closure defined in one input can be called in a later input and
  keeps its lexical cells, mutation visibility and code ownership. Callable
  replacement still does not invalidate retained aliases; the old Function
  value and Program stay alive until their final reference and weak session
  code units reclaim the rest.
- **Persistent handles owned by session functions/closures.** The retired
  session-only capture barrier in `check_handle_flow` is removed. A session
  binding holding an open file/stream/command handle may be captured by a
  function or lambda in one input and used/closed from later inputs; the
  capture shares the session cell, not a copied handle. A retained alias keeps
  its original command/file identity when the session callable or handle
  binding is replaced.
- **Task-boundary analysis.** Task transfer is decided from the callable's
  handle dependencies, not from syntactic nesting in `thread(...)`. A callable
  passed to `thread` or an async call, returned by a task, or reached through a
  factory/array/object member is refused when it depends on a handle declared
  outside itself. Direct, captured, returned and aggregate-carried transfers
  now refuse cleanly (`host-handle-flow`/non-transferable) before execution.
  A callable that creates and uses its own local handle inside the task is
  allowed; a local handle returned across the task boundary is refused.
- **Session task error cleanup.** `vm_coro_run` calls a session-scoped
  `abandon_session_task_handles` before releasing a stopped task's registers.
  Only persistent-session tasks use this D-056 abandonment; ordinary script
  coroutine teardown is unchanged. The helper lives in `vm_session` so the
  resource mutant still removes abandonment without a dead guard in
  `vm_coro_run`.
- **Tests/inventories.** Session callable CLI adds fresh uncalled lambda and
  nested factory cases; CP19 resources add multi-input file/stream/command
  captured-handle lifetime, replacement-alias and runtime-error witnesses;
  CP17 propagation adds thread closure/lambda/factory/array/object and async
  callable-argument refusals plus a positive async-local handle case; session
  async adds local-handle success and failed-task D-056 witnesses; the
  resource mutant keeps a reciprocal retired-barrier control; m12 reclassifies
  the now-admitted handle captures and keeps an aggregate-store control.
  Pinned refusals were changed only for these genuinely supported flows.
- Verification: cp19 session 407 (normal and ASan/UBSan), session-cli 120,
  refusal 32, callable 141, struct 81, namespaces 39 (both dispatches),
  resource CLI 16, resources 277 (both dispatches), resource mutants 6/6, m12
  (9 reachable + 1 control), session-async 14 (normal/ASan/TSan), cp17 handles
  and propagation 71, cp17 sanitize, r4/r7, r5-r10, cp22, cp23, vm_default
  (same 60 pre-existing failures as clean HEAD), host-deps, args_cmd,
  template/site smokes, cp25r/inventory and rt-lint all PASS. Full
  `test-rt-vm` stops at the pre-existing B3 `display-interpolation` mismatch
  (reproduced on a clean HEAD build), before the separately recorded
  b4/safety/vm-default/former-replay failures.

R8 closure (commit `49f2566a`):

- **Order-aware schema registration.** Unlinked entry and session declarations
  emit `StructRegister` where the declaration executes. Construction resolves
  the currently registered schema first and otherwise falls back to the
  ordinary lexical callable (or the undefined-callable error). Construction
  before a declaration, failed admission, and a failing redefinition no longer
  publish a schema or replace the previous one.
- **Descriptor-version-aware method dispatch.** A registration carries the
  method table of its declaration (proto, arity via the proto, privacy).
  Receivers whose version the unit cannot prove (factory returns, parameters,
  lambda captures, session values, unions and redefined schemas) use the new
  `StructMethod`/`StructMethodArity` opcodes to resolve the method from the
  instance's own descriptor version and validate arity before any argument.
  A method absent from that version is the ordinary legacy
  `struct has no method` error; a private method keeps the private error.
  `this` and a straight-line construction proven by declaration order keep the
  static fast path.
- **Inference.** An ambiguous struct method call unites every candidate
  version's result type instead of using the first textual declaration.
- **Field access.** A proven instance with an unknown version reads fields
  through the atom-keyed `FieldGet` path. Direct constructor-member chains keep
  the established `type:member` refusal, and loop-region construction keeps the
  established `context:struct-new` restriction; the unproved-version dynamic
  construction path is the order-aware route.
- **Lifetime.** A version recipe owns the compiled `Program` of its
  declaration, so old instances and retained closures keep executing after
  later redefinitions and session code retirement. Versions are retained for
  the VM/session lifetime: an old descriptor may still be referenced by any
  instance, so reclamation is conservative until the session is destroyed.
- **Verification.** `vm_structs` 111 (including function/lambda/parameter/
  closure flow, old+new instances, differing arity, missing/added methods,
  field layouts and nested `this`), cp19 session namespaces 66, cp19 resources
  277, b3 485, b4 13415, safety 1163 + fuzz 33512, former replay 34659,
  adversarial 39626, vm-default and rt-lint all PASS. Supported cases execute
  on the VM with zero legacy executions.

## R9 detail

Accepted increment (commit `a5a49510`):

- Redundant plain grouping parentheses are collapsed iteratively, so pure parens
  no longer consume expression depth (500/5000/8000/100000 run on the VM under a
  1 MiB stack; 100000 also under a 512 KiB thread for the unit test).
- Compiler `kMaxExpressionNesting` raised 48 -> `kMaxUnitTreeDepth` (256); parser
  `kMaxExpressionDepth` raised 64 -> 96 (legacy's generative bound). Explicit
  `DepthGuard`/unit-tree/VM stack and resource limits remain.
- Wholly grouped assignment/increment/compound targets are rejected (legacy
  rejects them); this closes a wrong-success that deep grouping made reachable.
- Call links no longer double-charge depth; the output-native baseline discount
  applies only to a whole top-level print/err/warn statement, not nested uses.
- Inference walks member-call receivers once (removes exponential blow-up on
  admitted deep chains).
- New `tests/runtime2/vm_depth.py` wired into `test-rt-vm`; parser_unit/vm_unit
  boundary and low-stack controls; cp25 raise sites updated.
- Independent review: multiple FAIL cycles (grouped-target wrong-success, output
  discount scope, boundary off-by-one); each fixed and re-reviewed. Final PASS.
- Verification: parser/asan/hardening, vm_subset, vm_subset_gen, vm_adversarial
  (39633), b5-evalorder, vm_postfix, vm_depth, vm-unit (40431), cp25r, rt-lint,
  b4b/vm_chain/vm_review_cp12 all PASS.

R9 residual: grouped top-level output around the whole call keeps a one-level
conservative gap; explicit legacy fallback on a tiny 512 KiB stack can SIGSEGV in
the legacy interpreter (pre-existing, not the VM path); genuinely deep
non-grouping shapes still refuse cleanly.

## R10 detail

Accepted increment (commit `1aa8609e`):

- `read_val()` on file/stream: legacy token scanning, bounded Runtime 2.0
  evaluation against a collision-safe caller snapshot, mutation tokens refused,
  opaque/unsupported bindings omitted per binding with clear diagnostics.
- `write_val()` on file/stream: full serializer (arrays/objects/collections/
  structs), opaque-tag rejection, depth cap, cursor/overlap and newline rules.
- General stream insertion `<<` and extraction `>>` in statement and expression
  (assignment RHS/chains/nested non-call) positions; call-argument propagation
  remains the next handle-flow component.
- Free `read()`: standalone stdin line with read limits, EOF null.
- Bounds: token/result and snapshot budgets from `NIFT_READ_LIMIT`, heap
  headroom and a 64 KiB snapshot cap; per-binding omission; 4096 visible-binding
  cap.
- New BuiltinIds: StreamReadVal, StreamWriteVal, StreamInsert, FileReadVal,
  FreeRead; StreamExtractString -> StreamExtractValue.
- New `tests/runtime2/host_value_io.py` plus inventory/test updates.
- Independent review: multiple FAIL cycles (mutation tokens, `$[` interpolation,
  opaque tags, extraction types, unbounded snapshot, placeholder collisions,
  chained-extraction crash); all fixed and re-reviewed PASS.
- Verification: vm_host 222, vm_subset 92/66, host_value_io 44, read_limit +
  controls, host_deps, cp17 handles, b5-evalorder, host-set 216, module-host
  mutants 5/5, inventory-links 11/11, cp25r, vm_builtins, rt-lint, builtins-unit
  1566, test-rt-builtins, literal-args 152/152, file-mode-parity 232 cells PASS.

R10 handle propagation (commit `55471ddc`):

- File/stream handles flow through user-call arguments (borrow), returns
  (transfer), closure/cell captures, and stream expression results.
- Cross-thread/isolate transfer remains refused; aggregate element storage is
  refused through a central mutation/construction guard, including indirect
  callback-produced aggregates; `reduce` handle seeds/results remain legal.
- Unwinding performs a dying-graph reachability analysis (cycles/shared cells
  handled iteratively, no fixed depth cap) and abandons only handles whose every
  reference dies; surviving aliases stay usable. Performance is near HEAD.
- New/extended cp17 propagation, unwind-performance and callback regression
  coverage; unwind mutants 32/32.
- Independent review: multiple FAIL cycles (aggregate reintroduction, shared
  dying objects, depth cap, callback bypasses, reduce over-refusal, lint
  manifest); all fixed and re-reviewed PASS.
- Verification: cp17 handles/propagation 63, unwind 168, mutants 32/32, cp17
  sanitize, vm_host 222, vm_subset, vm_builtins, host_value_io 47, read_limit,
  b5-evalorder, output-order, cp25r, save-safety, rt-lint, cp19 resource suites,
  ASan/UBSan lanes all PASS.

R10 residual: observer/dependency wiring, build-write ownership, per-context
path policy, and process host APIs (`cmd`, pipelines, options, process handles).
The R8 working-tree increment now admits session closure captures; aggregate,
cross-isolate and native-sink handle refusals remain.

R5/R10 closeout (working tree, no commit):

- **Observer/dependency recording on the VM.** `VmOptions::host_env` now carries the
  runner/build `HostCallEnv` (trace, `PageObserver`, path policy, write guard,
  invocation-local environment). `Vm::builtin` uses it instead of only the static
  standalone policy; nested `inject`/`read_val` evaluations inherit it. The website
  renderer remains legacy (D-053); build scripts opt in with
  `NIFT_VM_BUILD_SCRIPTS=1` and run on the VM with the same observer, guard and
  policy as the legacy build. No website content/template moves to the VM, and an
  invalid/unset `NIFT_VM` does not change a website build.
- **Build-write ownership.** One `nift::build::guard_write` implementation is
  shared by the legacy parser and the VM. `HostCall::begin` checks every write op;
  `ofstream`, stream writes and process redirection check before their own
  truncate/launch. This covers cp/mv/rm (including glob/relative/`..`/symlink and
  absolute spellings), file save/copy/move/remove, touch, mkdir, ofstream and
  `cmd().stdout/stderr`. Ordinary standalone scripts stay unrestricted; only
  `.nift/` and another tracked page's output are protected during a build. No
  mandatory project-root containment is added.
- **Per-context path policy.** `policy_from_environment(standalone, base)` replaces
  the VM's single static policy. Standalone keeps `fs::current_path()`, `~` and
  `cd`; build/page contexts use the project root as base, do not expand `~`, and
  refuse `cd`. `NIFT_FS_ROOT` remains an opt-in containment checked with the same
  lexical-plus-canonical/symlink rules as legacy, and `pwd` reports the context
  base. Build scripts resolve correctly when `nift build` is invoked from a
  subdirectory.
- **Environment overrides.** `HostCallEnv::environment_overrides` supplies
  `NIFT_HOOK_*` and other invocation-local values to `getenv`/`env` without
  publishing them process-globally, and the observer records the same value the
  script sees.
- **Test-infrastructure reconciliation.** R5's extra read-code mismatch
  (`open_bytes`) and the L6 `native::ls` rule are reflected in the CP16 N1
  validator/controls and the M3 witness; the R4 expression injector has an
  isolated-link stub because isolated builtins binaries never call inject.

Imported modules are dependencies: a VM build script that statically imports
`helper.f` records the module bytes through the same observer as any other
read, so `helper.f` appears in the page dependencies and an edit invalidates
the page (legacy-equal). A relative glob is displayed against the context base
(project root in a build, cwd standalone), including when `nift build` runs
from a subdirectory. VM build scripts receive legacy's `<repl>` `cmd` binding.
A refused `file().move`/`mv()` now begins and fails both HostCalls on both
source- and destination-side refusals, so no spurious `internal.host_call` is
emitted. `NIFT_FS_ROOT` containment on Windows
uses the handle-based reparse/junction resolution from `FileSystem.cpp` rather
than `weakly_canonical`; Linux keeps the lexical-plus-canonical rule.

Ownership and containment are checked immediately before the operation, using
the platform's path resolution. They are not a transactional filesystem
guarantee: the check-to-write TOCTOU window remains (a concurrent rename can
change the target after the check), and aliases the filesystem does not resolve
for us (hard-link inode aliases, and case/Unicode-normalisation aliases on
filesystems that treat those names as equal) are not separately enumerated.
Those boundaries are untested protections, not certified ones.

Verification: `test-runtime2-r5-r10` (59 checks, including imported-module
invalidation, subdirectory globs, the `<repl>` command binding and the
HostCall trace assertion), `test-runtime2-host-deps` (incl. read-limit
mutants), `test-rt-host-mutants` (13 behavioural + N2/observer), fs-freedom,
build-write ownership, host_deps, read_limit + controls, cp17
handles/sanitize, vm_host, vm_package_process/json, r1/r4, cp19 session/async,
cp22/cp23 (normal and sanitizer), cp25r + inventory, rt-lint,
platform_subset --check, website/template suites: PASS. Remaining residuals are
those already recorded: R4's standalone `inject` `~` difference (pre-existing,
recorded), R2-owned process APIs, and the campaign's separate pre-existing
`test-rt-vm` b4/safety/vm-default/former-replay failures. Session closure
captures are now supported by the R8 working-tree increment.

## R11 detail

Accepted increment (commit `e639b077`):

- Future values now flow generally through truthiness, `!`/`&&`/`||`, identity
  `==`/`!=`, `??`, `type`, aggregate storage/member/index reads, indexed
  `await`, for-iteration over future arrays, user/async call arguments,
  declaration/assignment, sync returns, ternaries, expression statements and
  repeated await.
- Refused intentionally: print/stringify/concatenation/interpolation (legacy
  leaks raw future tags), arithmetic/ordering, `throw`, compound/inc-dec, future
  receiver methods other than done/status/thread join, top-level/async-task
  future returns, nested-path assignment, serializing aggregate methods.
- Bare expression statements reproduce legacy fatal render errors for array,
  object, bytes, timer and Error values, including task unions and runtime
  mis-typed aggregates (data-driven tag table).
- New cp22 fixtures (positive/negative, goldens from legacy) and cp22/cp23
  classification updates; `r_flow_equal` migrated to a supported case.
- Independent review: two FAIL cycles (future|array union silent discard,
  then future|bytes/Error unions); generalized and re-reviewed PASS.
- Verification: cp22 (legacy 200 / vm 107), cp23 93 classifications, cp22/cp23
  sanitize+tsan, cancellation, 10 mutants/120 controls, coro-module, cp25r,
  vm-default, rt-lint all PASS. `test-cp23-allocation` fails only at the
  pre-existing worker site-4 row verified at HEAD.
- TSan available and used via the existing cp22/cp23/coro-module targets.

R11 task identity/cancellation (commit `3ed0a9b8`):

- Neutral `TaskState` shared by cooperative futures and parallel task records;
  process-unique identity, stable across await/join/status/cancel/same.
- Mutex ownership is task-scoped; cooperative lock contention suspends/retries
  tasks (including main) with wake hooks instead of blocking the scheduler.
- Cancellation extended to local pending/running/blocked/sleeping/completed
  futures: catchable at sleep/lock/await/safepoints, consumed when caught,
  idempotent after completion, uncaught cancellation cancels descendants; no
  forced termination or automatic unlock.
- `test-cp23-allocation` fixed: real worker `bad_alloc` stays Internal; only
  injected creation failures map to the resource limit.
- Fixed a real pre-existing TSan race: parallel result-graph decode is now
  serialized with shared collection and resolving records are rooted, closing
  a TransferGraph clear/decode interleaving. Verified with repeated/concurrent
  TSan runs (cp23-reporting/tsan, 800 stress runs) and nested-graph stress.
- Verification: coro_unit 110, ownership_unit 728 (prod/ASan/TSan), cp22/cp23,
  sanitize+tsan, cancellation, 10 mutants/120 controls, allocation all modes,
  coro-module + sanitize/tsan, cp25r, vm-default, rt-lint all PASS.

R11 async values and persistent sessions (commit `3dbef8e4`):

- Named async functions are first-class values alongside async lambdas:
  store/assign, arguments, returns, captures, object/array storage and calls
  through a binding or aggregate member return real futures. The legacy
  named-async-value defect (`future: invalid async callable`) is corrected;
  cp22's six `r_async_value*` fixtures and `r_thread_async` are reclassified
  or qualified, with positive `av_*` fixtures and stress.
- A persistent session owns one cooperative scheduler across inputs. It
  retains suspended tasks and their compiled units, snapshots session globals
  per task (cell values are copied, not shared), supports `await`/`done()`/
  `status()`/`join()` and cancellation on futures from earlier inputs, keeps
  transactional admission, recovers after a caught task Error, drains parked
  tasks at close (cancelling them on an interrupted close), and tears down with
  no surviving task. Session fresh-capture closures remain a narrow safe
  refusal (`coro-capture`): a task's captured cell would share the session's
  cell on the cooperative path.
- Re-review fixes (2026-12-03): the session spawn snapshot now writes through
  the task stack/window (high-slot session globals are no longer dropped);
  CP25-R removes the stale `coro-async-value` row, classifies
  `coro-future-flow:Return`, and clears the two remaining PENDING-OWNER rows
  into the authorized R6/module-name implementation queue; `Masker::unchain`
  copies AST nodes before `spill_arguments` can reallocate the AST (fixes the
  CP19 ASan use-after-free).
- Module-init ownership/composition investigation: D-064 #2
  (`coro-module-init-task`) and #3 (`coro-module-capture`) remain intentional
  ownership/order refusals, not missing async-value plumbing.
  `coro-module-private-async` remains because legacy itself rejects
  module-private async callables; `coro-module-before-import` remains its
  conservative order witness. Legitimate module-level async calls, tasks
  after module init, nested cross-module tasks and cancellation are covered by
  `tests/runtime2/coro_module` (including the new async-value/non-import
  review witnesses).
- Future-flow residual: a sync lambda's expression body may return a future
  (legacy supports it). Async-task returns of another future and raw
  print/concat/interpolation of futures stay refused (legacy leaks raw tags).

Tests: `tests/runtime2/cp22/cases/av_*.f`,
`tests/runtime2/cp19/session_async.py` (normal plus `make
test-runtime2-session-async-sanitize` and `-tsan`), coro-module review updates,
and cp22/cp23 inventory updates. No new task-group/select features.
`test-runtime2-deferral-dependencies` remains a pre-existing closeout item.

## R6 detail

Closed at commit `1e421964`.

- Reservation categories separated (syntax/metadata/invocation/public natives);
  ordinary built-in names no longer reserved for user functions or bindings;
  `first` un-reserved; L6 seven, args/cmd, keywords and `loop` preserved.
- `native::` reaches public registered natives (including shadowed and `print`);
  internal operators and method-only names remain unnameable; argument/host/
  resource/concurrency checks still apply.
- Compiler/inference/module/session resolution aligned; non-callable shadow
  produces undefined-callable after argument effects; session callable
  replacement and schema/value coexistence preserved.
- `thread`/`map`/`set`/`stack` resolution is lexical/call-site/declaration-order
  aware; a later binding no longer changes an earlier call; RHS constructor
  calls still spawn/construct.
- New r6_shadowing suite; vm_subset_gen, vm_unit, cp11 corpus, v410 callback/
  filesystem pins, v48, script_import_syntax and rt-diff policy reconciled.
- Independent review: first FAIL (unit-wide thread resolution + stale gates),
  fixed and re-reviewed PASS.
- Verification: r6-shadowing, vm_subset_gen seeds, vm-unit 40432, vm-parity 819,
  v410 callback/filesystem, v48, script_import_syntax, b3/b4b, cp22/cp23,
  session suites, args_cmd+mutants, native-qualifier+mutants,
  legacy-name-registration, deadcode, module-host-order mutants, b5-evalorder,
  vm_subset/builtins/modules/globals/structs, cp25r+inventory, rt-lint,
  vm-default all PASS. `test-rt-vm` still has pre-existing b4_dispatch (7) and
  safety-suite failures identical at clean HEAD; reconcile during closeout.

## Next executable action

R4 non-JSON expression injection residuals (caller-callable delivery and
module-initialisation ordering), R8 session residuals, R9 closeout, and the
integrated failures (pre-existing b4_dispatch atomic interpolation, safety,
vm-default, vm-former-replay, cp19-resources, handles, deferral-dependencies).
Then review the 3,220 R3 exact pins for coherent intentional semantics.

## Continuation rules

1. One implementation agent and one reviewer at a time; no parallel writers.
2. A completed subagent is not a completed campaign.
3. Keep this ledger current after every accepted repair.
4. If a repair blocks, record it and start the next independent repair.
5. Integrated regression testing runs after R1–R11 are accepted.
6. Do not publish a release, move `v4.13.0`, or publish benchmark results.

## Verification commands

```sh
python3 tests/runtime2/vm_builtins.py --nift ./nift --jobs 4
make test-runtime2-b5-evalorder
python3 tools/rt-lint.py src/rt
```
