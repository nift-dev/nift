# R4 — general injection (`inject(path)`)

Status: CLOSED (working tree; Future-payload and whole-token protection
review fixes included). Ordinary JSON injection and non-JSON
expressions run on the Runtime 2.0 compiler/VM. Non-JSON injection executes
against the caller's live lexical environment; the legacy interpreter is never
used as a fallback for an admitted `inject` unit. The documented limitations
below are intentional boundaries, not dropped mutations or wrong scopes.

## JSON injection

`inject(path)` is an ordinary Host read, not a package/process privilege.

- The path is an ordinary expression: a directly quoted literal keeps legacy's
  raw spelling (no escape decoding, no interpolation); every other operand is
  evaluated as a value and must be a string. Evaluation happens once, before
  the file is read, because a path expression's effects are visible to the
  injected source.
- The file is resolved by the Host path policy (working directory, `~`
  expansion in standalone scripts, `NIFT_FS_ROOT` containment), read whole
  with `NIFT_READ_LIMIT`/heap bounds, traced as Host op `inject`, and observed
  as a dependency exactly like the other read APIs.
- A missing, unreadable or directory source is `inject: source is not
  readable`; oversized reads are fatal `limit.exceeded` errors; malformed JSON
  is an `inject:` error. A symlink to a regular file follows its target, like
  `open` and legacy. Nothing runs on legacy.
- Strict JSON objects, arrays, numbers, booleans and null use the fast JSON
  reader. A top-level JSON string without `$[` keeps legacy's scalar-literal
  escape rules. A top-level JSON string with `$[` (and every non-JSON source)
  is an expression (below), preserving legacy's interpolation quirk rather
  than silently changing it.
- Supported contexts include scripts, functions, loops, imported modules and
  persistent sessions, and files produced earlier by `run`/`cmd`/filesystem
  writes.

## Non-JSON expression injection

A non-JSON source is compiled and executed on the Runtime 2.0 compiler/VM
against the caller's **live lexical environment**:

- **Scope.** The caller's visible parameters, locals, plain globals and session
  bindings are supplied as live cells or as the caller's own plain global slots.
  Main-frame globals that a caller function or lambda reaches as a free name
  alias the same slot, but only when the declaration identity matches: a
  same-named parameter/local/block/loop binding is never mistaken for the
  top-level declaration merely because a register number coincides. Opaque
  visible bindings (handles, collections, structs, ...) are kept out of the live
  child environment but echoed unchanged by the write-back path, so unrelated
  injection still succeeds; naming one remains a targeted refusal. The reserved
  invocation bindings `args`/`cmd` are never supplied; a direct reference is a
  targeted refusal.
- **Callables.** Caller named functions, lambdas and callable-valued bindings
  are resolved as ordinary values. A call uses the callable's own code, runtime
  arity and captured cells. Shadowing wins over a same-named built-in, and
  `native::` qualification still reaches the registered native. A lambda that
  contains `inject` captures the enclosing lexical bindings it may need, so
  injection inside a lambda (including nested lambdas) sees enclosing
  parameters/locals. Lambda bodies are compiled when their only caller is the
  injected expression. Caller-owned callables remain ordinary values, including
  when nested in caller aggregates and passed through unchanged. A callable
  created by the injected child cannot become reachable from caller-owned state:
  its Proto belongs to the child Program. A conservative store barrier rejects
  such a value (including nested arrays/objects/structs/collections) as either
  key or value before any store into a caller-owned cell or aggregate, and
  result/commit checks refuse any remaining escape. Containment is
  depth-independent: both the store scan and the caller-owned heap scan use an
  iterative visited traversal, so arbitrarily nested values cannot hide a child
  callable. A child container stored into caller-owned state is adopted
  immediately: it and its descendants join the caller-owned taint set, so a
  later fill with a child callable is blocked before the fill. After the child
  run, every start-of-run caller root (including const/non-commit bindings,
  closure cells and nested-inject roots) is rescanned iteratively; a residual
  escape retains the owning child Program on the escaped callable and fails.
  Child-local containers and calls remain allowed when they never escape,
  including child-local map/stack callables.
- **Child scope.** Injected declarations are local to the synthetic child unit
  and never leak. Both a single declaration (`y := 5`) and a script ending in a
  declaration/expression (`y := x + 1; y * 2`) return the intended value.
- **Mutation.** Existing mutable scalars and aggregates can be assigned,
  compounded, incremented and mutated through the ordinary compiler/VM paths,
  including in-place aggregate identity changes. Plain local/global writes are
  committed after successful evaluation; bindings already backed by a live cell
  (captured or session) mutate that cell directly. `const`/`immut` bindings are
  never written back, so a colliding scope cannot bypass const; scalar rebinds
  and aggregate rebinds keep ordinary code's refusal, while const aggregate
  element writes keep ordinary VM semantics. A failed evaluation never commits
  the pending plain local/global write-back. The containment barrier runs before
  the mutation, so a refused child-callable store leaves no partial mutation.
- **Nested injection.** Nested `inject()` inherits the caller's live environment
  and the accumulated protection list. A nested reference to an omitted name
  (a handle or other opaque value) is refused at every depth.
- **Host/path policy.** Ordinary host operations in the injected source use the
  caller's Host context, trace/observation and configured path policy. A handle
  returned as the final value is refused as opaque; handles and other opaque
  caller bindings are never exposed under a name.
- **Limits and failure.** `NIFT_READ_LIMIT`, the VM heap budget, the 64 KiB
  source cap and the eight-level evaluation nesting limit still apply. Output
  from caller code is forwarded in program order. Child parse/compile errors
  use the established `inject: cannot evaluate injected expression '<source>':
  <reason>` wrapper; runtime errors keep their ordinary `inject: ...` text. A
  failed evaluation leaves the process usable for a later run.
- **Large caller scopes.** Above 1,024 visible bindings the compiler keeps the
  bounded read-only snapshot evaluator instead of emitting a live descriptor
  for every binding. Named caller functions/callables are protected in the
  snapshot's omitted list, so they cannot fall through to built-ins or a nested
  Host read. This preserves the JSON fast path's branch distance and the
  established read-only contract; live mutation/callables are refused rather
  than silently altered.

## Deliberate limitations

- An `inject` during module initialisation keeps the R1 module-host-order
  refusal (a linked module's top-level read cannot be ordered against later
  imports). Injection inside imported functions runs normally.
- A non-JSON caller scope over 1,024 bindings uses the read-only snapshot
  contract rather than live mutation; caller named callables remain protected
  and are refused by name when referenced.
- A directly spelled `.json` path does not force caller lambda bodies to compile
  (JSON fast path); computed and non-`.json` paths conservatively may, because
  the source classification is a runtime property.
- The child VM inherits the caller task identity for cancellation checks; it
  does not create an OS process or a separate interpreter.
- `~` expansion follows the ordinary VM Host path policy in standalone
  scripts; legacy `inject` joined the project root without expanding `~`. This
  pre-existing policy difference is recorded rather than silently changed.
