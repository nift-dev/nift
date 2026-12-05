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

## Dynamic values

An injected value and anything read from it (an element, member or index) is
an imprecise value (`kKindDynamic`). Exact kinds keep the existing specialized
fast paths; an imprecise operand lowers to the ordinary runtime operation with
a reached-kind check. This covers:

- `for` over an injected array (single form) or object (pair form); the other
  reached form is the ordinary `@for` error. Union array/object sources are
  accepted and validated by `IterCheck`.
- arithmetic and compound assignment on reached int/frac/double values; a
  non-numeric reached value is the ordinary arithmetic error.
- collection methods (`filter`, `map`, `group_by`, `sort_by`, `unique`, the
  `*_by` family, ...) with their callbacks, over a reached array. A reached
  object/bool/null receiver gives legacy's `unknown value or malformed
  expression: <call>`; a reached string/number gives `<method>: unsupported for
  this value`. These are ordinary errors, never internal failures.
- member/index reads, including nested and computed receivers, function
  results, chained calls, and safe `?.`/`?[` links followed by member, index,
  method or call chains (`o?.a.b`, `o?.a?.b`, `o?.k?.length()`, `a?[i].m()`,
  `f()?.m()`), plus collection callbacks on safe/array receivers. A safe link
  whose receiver is null branches around the rest of the postfix suffix, so
  later keys/arguments are not evaluated. An ordinary null link value is not a
  short-circuit: `o := {"a": null}; o?.a.b` still errors on the plain `.b`, as
  legacy does. A parenthesised group also ends the safe suffix, so
  `o := null; (o?.a).b` errors on `.b` rather than returning null. A safe-link
  receiver is evaluated exactly once, unlike legacy's per-link re-evaluation;
  this is the intended forward semantic and is pinned as a deliberate
  difference in `r7_dynamic.py`.
- collection mutation (`push`, `remove`, index and compound stores) through
  the existing mutation protocol and loop entry snapshot.

Invalid reached kinds are ordinary program errors. A dynamic union with a
non-JSON kind (handle, collection, ...) keeps that reached-kind possibility:
for example, a collection used in string concatenation still gets the render
error instead of being hidden by the dynamic bit. Evaluation order,
exactly-once receivers/arguments, aliasing, the entry snapshot, resource limits
and handle restrictions are unchanged.

## Deliberate limitations

- Caller functions and mutation cannot be delivered soundly through the
  expression snapshot evaluator; they are refused rather than run against a
  wrong scope.
- Grouped inline-assignment receivers (`(b = [20]).size()`) remain refused:
  this is the approved D2 evaluation-order restriction, not a missing
  safe-link capability.
- An `inject` during module initialisation keeps the R1 module-host-order
  refusal (a linked module's top-level read cannot be ordered against later
  imports).
- `~` expansion follows the ordinary VM Host path policy in standalone
  scripts; legacy `inject` joins the project root without expanding `~`. This
  pre-existing policy difference is recorded rather than silently changed.
