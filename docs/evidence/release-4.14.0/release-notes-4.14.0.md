# Nift v4.14.0 — Compatibility repairs and developer experience

Nift v4.14.0 is the compatibility and developer-experience release on top of
Runtime 2.0. It hardens the Runtime 2.0 scripting engine across the full
compatibility contract, adds conventional script function declarations, and
adds general-purpose named project tasks. Nift remains a website generator and
dependency-aware build layer with additional scripting, shell, task-running and
build-system capabilities; the website template renderer is unchanged.

## Highlights

### Conventional function declarations

Scripts may use either function spelling; both lower to the same declaration and
share the translator, AST, inference and execution machinery:

```nift
fn add(a, b) { return a + b }
fn(add(a, b)) { return a + b }
```

`fn[async]` and variadic parameters work in both forms. Template functions keep
`@fn`. Reserved words and malformed names keep the existing diagnostics.

### Named project tasks

Projects can define named command strings in `.nift/config.json`, in the
established config object or as a top-level `tasks` object:

```json
{ "tasks": { "dev": "npm run dev", "check": "npm run lint && npm test" } }
```

`nift run` lists tasks and `nift run <task> [args...]` executes one from the
project root through the platform shell with inherited environment and standard
streams. Exit codes and signals propagate; long-running interactive tasks keep
the terminal; recursive `nift run` invocations are refused.

Forwarding is deliberately precise. A single simple command receives arguments
appended as quoted words. A command with shell operators, comments, newlines or
arithmetic receives them as POSIX positional parameters, so arguments can never
become shell syntax. On Windows the task and its descendants belong to a job
object that is terminated when Nift exits; arguments that cannot be passed
safely through `cmd.exe` (embedded double quotes, `%`, `!` or line breaks) are
refused rather than silently rewritten.

## Runtime 2.0 compatibility repairs

The release completes the R1–R11 compatibility repair programme against the
Runtime 2.0 contract:

- native argument evaluation and callable/argument contracts;
- synchronous process APIs, commands and pipelines;
- lexical declarations and scopes;
- JSON and live caller-environment injection with child-callable containment;
- filesystem APIs, host deps and read limits;
- function shadowing and native qualification;
- dynamic runtime-checked values, safe links and mutation, including a
  mixed object/map `get` dispatch used by package facades such as the curl
  response headers;
- interactive sessions, closures, schema order and descriptor-version dispatch;
- expression depth, parser nesting and adversarial-refusal budgets;
- streams and host APIs, handle propagation and ownership;
- concurrency, task identity, cancellation and task-scoped mutex ownership.

The benchmark compatibility follow-up closes the general G1, G3, G4, G5, G7, G8
and G9 gaps (nested scalar path arguments, prefix `!` precedence, member access on
computed receivers in loops, bytes indexing, unknown-typed index paths,
loop-context number-to-int and dynamic element assignment). G2 remains the
intentional `native::` qualification contract; G6 remains a documented
aggregate-held thread-handle limitation, with direct `thread(...).join()`
supported. The eight original benchmark suites were functionally verified during the
G3–G9 compatibility campaign. This release makes no new numerical performance
claims and does not publish competitive results.

## Reliability

- **Value destruction under allocation failure.** The R8 schema live-counter
  table retained one host allocation per struct schema version; it now owns its
  table entry with an allocation-free erasing deleter and lock-safe
  construction. The property, sanitizer and build-allocation sweeps pass with
  the allocation assertions preserved.
- **Failed exec reporting.** A permission-denied PATH entry no longer makes a
  genuinely missing command look like a permission failure; an existing
  non-executable file still reports the conventional 126.
- **CP22 abnormal results.** Missing, malformed or abnormal VM statistics are
  reported as harness failures instead of crashing the refusal harness.
- **FreeBSD portability.** A dangling `std::string_view` in cooperative
  admission, latent on other platforms but trapped by FreeBSD's hardened
  libc++, is fixed.

## Platform certification

The exact candidate `49dff6dd18fb39d9f681d0f4883ee00ae35699e8` is certified on
Linux, macOS, Windows and FreeBSD 14.5 amd64:

- Linux: 96/96 subset entries, subset make targets and the certification guard.
- macOS: 93/93 run subset entries (3 documented exclusions), make targets and
  address-space memory probes.
- Windows: 77/77 run subset entries (19 documented exclusions), native named
  tasks, the invocation contract and the subset make targets.
- FreeBSD 14.5: inherited regression PASS 37/FAIL 0; Runtime 2.0 subset
  PASS 93/FAIL 0 (3 documented exclusions); five independent make gates PASS.

Full identities and evidence:
`docs/runtime-2/evidence/cross-platform-20261214.md`.

## Compatibility and migration

Runtime 2.0 remains the default scripting engine. `NIFT_VM=0` selects the legacy
interpreter. `nift run` is the named-task runner in v4.14.0; a script is run by
passing its path directly (`nift script.f`), not through `nift run`. The
historical v4.5 assertion that both wrapper subcommands were removed is
superseded for `run`; `sh` remains an unknown command. Website rendering continues to use the established renderer.
C ABI 1.4 is unchanged and additive. The compatibility contract and known
limitations remain in `docs/runtime-2/compatibility.md` and
`docs/runtime-2/known-limitations.md`.

`nift run` is the named-task command in v4.14.0; scripts are run by path
(`nift script.f`), and `nift sh` remains unknown. The external Nift regression
contract is updated for this command before publication.

No new numerical performance claims are made in this release. The previously
accepted performance results, including the 389-instruction array-set reference,
remain unchanged; competitive benchmarks will be rerun only after the release
exists.

## Validation

The release is validated on the exact candidate with the Runtime 2.0 subset
table, the integrated regression suites, value-destruction and sanitizer gates,
native process and task tests, embedding/FFI builds, the package regression
contract (PRS 12/12), and the non-publishing release-artifact rehearsal. See
`docs/evidence/release-4.14.0/release-verification.md`.
