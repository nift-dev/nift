# R4 — general injection (`inject(path)`)

Status: PARTIAL / ACCEPTED INCREMENT, closed under the narrowed contract below.
Ordinary JSON injection and a bounded non-JSON expression subset run on the
Runtime 2.0 VM. The legacy interpreter is never used as a fallback for an
admitted `inject` unit.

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

A non-JSON source is evaluated as **one expression** on the Runtime 2.0 VM
(`eval_inject_source`, the R10 bounded evaluator with an inject policy):

- The caller snapshot is built **only on the expression branch**. JSON
  injection never constructs it, so a large caller scope cannot fail ordinary
  JSON injection with `limit:read-value-environment`.
- Scope: the caller's visible bindings (parameters, locals, globals, session
  bindings) are supplied as a literal snapshot. Scalars, arrays and objects
  are visible; functions/lambdas, handles, structs, collections, errors and
  bytes are omitted, and referencing an omitted name is a clear error.
- The reserved invocation bindings `args`/`cmd` are never declared in the
  child scope. Their presence does not affect unrelated injection; a token
  that actually references one is refused with a targeted diagnostic (never
  `unresolved-name` or a synthetic declaration failure).
- The protection list is carried through nested evaluation: a callable or
  omitted name protected at the original caller stays protected at every
  nesting depth, so a nested `copy`/`inject` reference cannot fall through to
  a built-in or perform a nested Host read.
- Caller-defined callables and other untranslatable names are refused **before
  evaluation** when a token mentions them. They cannot fall through to a
  same-named built-in; in particular a caller function named `inject` cannot
  turn an injected `inject(...)` into a nested Host read.
- The expression runs in a child scope of that snapshot. Literals, binding
  reads, arithmetic, comparisons, pure built-ins/natives and non-mutating
  method calls are supported. Caller-defined callables are not resolved; a
  call to one fails clearly (`callable:<name>` or an omitted-binding error).
- Mutation contract: declarations, assignments, compound assignments,
  increments and mutating methods are **refused before evaluation**
  (`declaration or mutation in an injected expression is not supported`). A
  snapshot cannot write the caller's bindings, so no mutation is ever silently
  dropped. Outer bindings are read-only for injected expressions.
- Host operations other than nested `inject(...)` are refused. Nested
  injection is supported, inherits the outer Host trace/path/observer, and is
  bounded by the same read limit and an eight-level evaluation nesting limit.
- Evaluation is bounded by `NIFT_READ_LIMIT`, the VM heap budget, and a 64 KiB
  source/snapshot cap. A source over that cap is a clear limit error rather
  than a partial evaluation. Expression output is refused (`expression
  produced output`); the evaluator is not a second I/O/output entry point.
- Errors are reported as `inject: ...` at the `inject` call site. A failed
  injection leaves the caller unchanged (nothing is half-applied).

## Deliberate limitations

- A `for` over an injected JSON value still uses the conservative
  `type:for-source-union` refusal until the general union-kind loop inference
  (D-068 #6) is approved; inject *inside* loops and iterating a binding for
  dynamic member reads works. `type:for-source-union` is recorded as a named
  post-certification deferral for the affected JSON probes.
- Arithmetic/compound assignment on a loop element or an injected value whose
  run-time kind is not statically proven keeps the existing conservative
  refusals (`context:assignment-error`, `type:element-assignment`).
- Caller functions and mutation cannot be delivered soundly through the
  snapshot evaluator; they are refused rather than run against a wrong scope.
- An `inject` during module initialisation keeps the R1 module-host-order
  refusal (a linked module's top-level read cannot be ordered against later
  imports).
- `~` expansion follows the ordinary VM Host path policy in standalone
  scripts; legacy `inject` joins the project root without expanding `~`. This
  pre-existing policy difference is recorded rather than silently changed.
