# Runtime 2.0 compatibility repair handover

Final campaign status. This file is the fresh-session entry point; the detailed
campaign history and per-repair evidence live in
`docs/runtime-2/compat-repair-ledger.md`.

## Checkpoint

- Repository: `/home/nick/Repositories/nift/runtime2-diff-cert`
- Branch: `runtime-2-diff-cert`
- Branch tip: `49dff6dd` (final certification candidate; repairs `1817c31f`,
  known-heavy adversarial timeout `dc35c433`, release-rehearsal fixes and
  reconciled certification transcripts through `49dff6dd`)
- Remote: `https://github.com/nift-dev/nift.git`
- v4.14.0 is published at <https://github.com/nift-dev/nift/releases/tag/v4.14.0>
  (annotated tag object `49485e8dfde234ed5fdd6a1e56b5eb4910553f50`, release
  commit `b748a5d6` on `main`). The immutable tag must not be moved.
- The working tree is clean; only ignored build artifacts and normal build
  outputs are present.
- Linux, macOS, Windows and FreeBSD are certified green on the same candidate
  `49dff6dd` (see `evidence/cross-platform-20261214.md`). The campaign is
  complete through certification, release rehearsal and publication.

## Closed repairs (11/11)

| Repair | Commit(s) |
|---|---|
| R1 native argument evaluation | `c613c33c` |
| R2 process APIs | `f84580ab` |
| R3 lexical declarations | `8f692a26` |
| R4 injection (JSON + live non-JSON) | `d32a4959`, `0c787e8a` |
| R5 filesystem APIs | `61209fdf`, `97b01a89` |
| R6 function shadowing | `1e421964` |
| R7 dynamic values + safe links | `c6595f44`, `f91c4cdf` |
| R8 interactive sessions + schema order | `09b4311f`, `b3389206`, `49f2566a` |
| R9 expression depth | `a5a49510`, `c5ba4c36` |
| R10 streams/host APIs | `1aa8609e`, `88e2cb5f`, `55471ddc`, `97b01a89` |
| R11 concurrency | `e639b077`, `3ed0a9b8`, `3dbef8e4` |

Accepted architecture includes: general native argument contracts, first-class
commands/pipelines, lexical declarations, JSON and live caller-environment
injection with child-callable containment, unified task identity/cancellation,
task-scoped mutex ownership, general handle propagation/unwinding, dynamic
runtime-checked operations, safe-link chains, Host observer/write-ownership and
per-context path policy.

## R8 status (CLOSED at `49f2566a`)

Accepted increments at `b3389206` and `49f2566a`:

- Fresh session closures, closure factories, returned/nested closures and
  captured-cell mutation across interactive inputs.
- Retained aliases survive callable replacement.
- Persistent file/stream/command handles captured by synchronous session
  closures stay alive across inputs and close at session end (D-056 on failed
  cooperative tasks).
- Handles cannot be transferred into thread/async tasks through callables,
  factories, aggregates or returns; async/thread tasks may create and use their
  own local handles.
- Order-aware schema registration: a declaration registers where it executes;
  construction resolves the current registration first, then the ordinary
  lexical callable; failed/unexecuted declarations never publish or replace a
  schema; a redefinition keeps old instances on their descriptor.
- Descriptor-version-aware method dispatch: a registration carries its method
  table; receivers whose version is not statically proven dispatch the method
  of the instance's own version and validate arity before arguments. `this` and
  provably earlier straight-line constructions keep the static fast path.
  Ambiguous method result inference unions every candidate version.
- Field reads through proven instances with an unknown version use the
  atom-keyed path; direct constructor-member chains and loop-region
  construction keep their established refusals.
- Recipe lifetimes: each version owns the `Program` that compiled its methods,
  so old instances and retained closures keep executing after redefinition and
  code retirement. Versions are retained conservatively for the VM/session
  lifetime because a descriptor may still be referenced by an instance.

The two previous residual classes are resolved:

1. Same-unit `P := 5; struct(P) { ... }` is admitted; registration follows
   execution order.
2. A same-name lambda/schema call resolves the registered schema first and the
   lexical callable only before registration.

The rejected experiments remain preserved in `stash@{0}` (v2) and `stash@{1}`
(v1), `/tmp/r8-*.patch`, and branches `r8-exp-v2-stash`/`r8-exp-v1-stash`.

## R9 status (CLOSED)

Expression depth is closed at `c5ba4c36`: iterative redundant-paren collapsing,
compiler nesting 256, parser expression depth 96, grouped-target rejection,
explicit stack/VM budgets, low-stack/adversarial coverage, linear deep Member/
SafeMember inference, and a repaired official parser oracle target. Intended
boundaries: grouped top-level output keeps a one-level conservative gap; the
pre-existing explicit legacy 512 KiB-stack fallback can SIGSEGV (not the VM
path); genuinely deep non-grouping shapes refuse cleanly.

R8 is CLOSED (see above).

## Fresh integrated inventory (current candidate)

All previously failing integrated gates now pass:

- `test-runtime2-b3`, `test-runtime2-b4`, `test-runtime2-safety` (plus fuzz),
  `test-runtime2-deferral-dependencies`, `test-rt-handles`/no-handle-strings,
  CP19 resources, `vm_former_replay` seed 1, `test-runtime2-vm-default` (both
  invocations) and the full adversarial suite (seed 1, 600/family) PASS.
- Former replay uses four exact binding-diagnostic witnesses.
- VM-default now uses `timer()` as the still-unsupported refusal witness
  instead of the now-supported `run()`; engine-selection, fallback, session,
  platform, build and no-effect coverage are retained.
- The 97 R6 adversarial `names-*` differences are pinned by exact source hash
  with exact VM results and exact legacy results (four environment-dependent
  legacy outputs pinned by exit only). No blanket names exemption exists.

The original repair campaign has no remaining implementation blocker. R8
closed at `49f2566a`; rerun the full inventory against the final candidate.

## Integrated inventory reconciliation (36ac3842)

R8 admits struct declarations whose order previously produced an early
refusal, so differential suites now see those programs execute. Reconciled:

- `vm-parity`: PASS. `0` differing, `65` approvals, `8` sharing-oracle
  approvals. The sharing oracle now recognises `StructDecl`/`StructField`;
  its five runtime checks still fail closed when `deepcopy` cannot preserve an
  instance. Ten exact seed-1 B5 array-sharing entries (whose programs also use
  `file()`, `thread()`, `await` or a capturing closure) and the
  `callee_struct` R6/R8-B diagnostic are pinned by source/tree hash. No
  blanket exemption.
- `vm-arity-safety`: PASS 34/34 after accepting R8-B's constructor-arity
  runtime error (after earlier statements) instead of a whole-program
  refusal.
- `literal-args`: PASS 152/152 and mutants 5/5. `cwd`, `env`, `pipe`, `run`,
  `stdin`, `stdout`, `stderr` are now bound native receivers, checked as
  `builtin-receiver` refusals; the F6 entry-point witness uses `timer()` now
  that `cmd().run()` is supported (R2).
- `legacy_names`: regenerated from the legacy sources (the generated list was
  stale from the R5/R10 build-write additions).
- `native-qualifier`: PASS 156/156, mutants 5/5 (the single `FAIL` line is
  mutant 6 being caught). `save-safety`: PASS 36/36 standalone.
- The full `test-rt-vm` recipe was run in bounded batches. Every suite except
  `async-memory` completed green in this environment. Its production
  fault-injection case timed out under the host's address-space limit while
  the 20 mutants were still caught; treat that as an environment/harness
  observation to recheck on the certification host, not an R8 regression.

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

## DX progress

- DX1 (CLOSED, `5d697095`): script function declarations accept both
  `fn name(args) { ... }` and `fn(name(args)) { ... }`, including async and
  variadic forms, through the same translator, AST, inference and execution
  machinery. Template functions keep `@fn`. Regressions: parser unit, VM/legacy
  semantics script (recursion, closures, callable aliases, async), imported
  module using both spellings, session inputs, invalid-signature diagnostics.
- DX2 (CLOSED, `52a29342`): named tasks in `.nift/config.json` (config object or
  top-level `tasks`) and `nift run [task] [args...]`. Commands are platform
  shell strings run from the project root with inherited environment and
  standard streams; forwarded arguments are quoted, exit/signal status
  propagates, recursion is detected, and `nift run` lists tasks. Portable smoke
  coverage is in `tests/commands_smoke.sh` (`test-commands`).

## Value-destruction blocker (RESOLVED 2026-12-14)

`test-rt-value` failed at `tests/rt/value_destroy_oom.cpp:356` (allocation count
above baseline while tracked heap bytes returned to baseline; 99438 checks,
4774 failures). Allocation-stack instrumentation identified the source:
`nift::rt::live_counter_for` (`src/rt/struct_type.cpp`) retained one
`std::unordered_map` entry per struct-schema version in a process-global table.
That entry is a host allocation, invisible to `live_heap_bytes()`. The R8
counter table was added at `7af1ec7b`; `4bb95e29` did not touch
`struct_type.cpp`, so the earlier keyed-cell attribution was wrong. The
`keyed-cell` and `indexed-cell` cases pass.

Fixed by making the counter own its table entry (allocation-free erasing
deleter) with an immortal table/mutex and lock-safe construction. Permanent
regression: `value_destroy_oom.cpp` case `struct-type` (destruction under
forced allocation failure plus a creation-OOM sweep). Independent review FAILed
an earlier deadlocking draft and PASSed the corrected one. Full evidence:
`docs/runtime-2/evidence/value-destruction-20261214.md`.

## Certification status (2026-12-14, final)

All four platforms are green on the same candidate code:

- Candidate `49dff6dd` (tree `678d4b59`).
- Linux, macOS and Windows: cross-platform run `49269797167`, all three jobs
  success. Subsets: Linux 96/0 failed, macOS 93/0 (3 documented exclusions),
  Windows 77/0 (19 documented exclusions). Windows also passed native named
  tasks, the invocation contract and the subset make targets.
- FreeBSD 14.5-RELEASE amd64: run `49280678562`, guest status `0 0`, inherited
  regression PASS 37/FAIL 0, Runtime 2.0 subset PASS 93/FAIL 0/EXCLUDED 3, and
  all five independent make gates PASS. An earlier run (`49269784580`) failed
  only the borderline 72 MiB `vm_host_memory/stdin-50m-refused` RSS ceiling and
  passed on re-run; the refusal itself was correct.
- Non-publishing release rehearsals `49269809907` on `49dff6dd` and final
  `49293141021` on `2e0d3425`: version consistency, GCC/Clang warnings, PRS
  12/12, Linux/macOS/Windows archives, installer preflights and the
  four-archive rehearsal all passed. Deep guards `49308292930` passed all
  eight jobs, including the updated NRS 94/94. Exact hashes are in
  `docs/evidence/release-4.14.0/release-verification.md`.
- Value-destruction gate `test-rt-value`: 99438-check property run, 0
  failures; sanitizer and build-allocation sweeps pass (see
  `evidence/value-destruction-20261214.md`).
- Windows named tasks: native step pass (see
  `evidence/windows-named-tasks-20261214.md`).

Full identities, findings and fixes: `evidence/cross-platform-20261214.md`.
The earlier Linux/macOS/Windows green was run `49176799657` at head
`26429f69`; the FreeBSD repairs were landed at `1817c31f`; four-platform
certification is at `49dff6dd`, and the final release rehearsal is
`49293141021` at `2e0d3425` (documentation on top of the production
candidate).

### Release-workflow findings (2026-12-14)

The first non-publishing release rehearsal (`49247299933`, head `b1fee5ff`)
failed on three release-blocking gates; all are repaired on the release
candidate:

- **First-party warnings.** Unused locals/parameters and unused internal
  functions in `Process.cpp`, `ParserScript.cpp`, `compiler_paths.cpp`,
  `compiler_session_order.cpp`, `compiler_struct_dispatch.cpp`, `vm.cpp` and
  `vm_struct.cpp`, plus `class Program`/`struct Program` tag mismatch and
  misleading indentation, now pass `make test-warnings` under GCC and Clang.
- **Package ecosystem contract (PRS).** The current curl facade uses
  `response.headers.get(...)`, where the headers value is an object on the
  failure path and a map on the success path. A mixed plain/tagged `get` union
  now dispatches to the run-time family's own `get` (the only cross-group
  redirect), and entry scripts may use object methods on a path receiver whose
  type is not narrowed. The local PRS run passes 12/12; the curl facade passes
  with and without the sqlite portion.
- **Windows build.** The misleading-indentation warning above was the sole
  Windows compiler failure.

B5 `u6` session goldens (14) were reconciled to the current shared-reference
and session-dispatch behaviour; the same behaviour is present before the
release-prep edits, so these were pre-existing stale expectations, not new
regressions. The exact rendered outputs replace the obsolete
`session:*`/`type:*` refusals without weakening the comparison.

External contracts: PRS `1da43659` passes 12/12 locally. The updated NRS
`6ca52c6e71c22c05e2bcb8f97813d17c6fda6501` (runtime-2) passes **94/94** modules
against the release candidate on the legacy channel (`NIFT_VM=0`) with the
staged embedding prefix. Its v45/v46 modules now accept `nift run` as the
named-task command while keeping `sh` and script-wrapper `run` removed. The
historical NRS modules remain a legacy-channel contract; the default Runtime
2.0 VM is not the NRS runner for this release.

## Independent review status

- R8: independent review FAILed the first implementation with concrete
  privacy, argument-order, presentation, async-seeding and lifetime defects;
  fixes were landed at `7af1ec7b`, then re-reviewed through several rounds
  (isolate atom remap, per-version live counts, task pinning, comment-aware
  task forwarding) and finally **PASS** on `7af1ec7b` plus subsequent
  changes. Residual risks: pinned task versions defer reclamation; live-counter
  map growth; name-based own-schema privacy; session slot-retirement window.
- DX1: independent review found missing corpus goldens and cross-spelling
  reserved/malformed-name divergence; fixed at `2ef1a020`/`3e7897e4` and
  re-reviewed **PASS**. Residual: diagnostic timing for non-identifier
  malformed names; struct methods remain canonical-only.
- DX2: independent review found Windows quoting, forwarding-injection, job
  control, recursion and config-validation defects. Fixed through
  `c36f14d9`...`34845fab`; final design appends arguments only for a simple
  command and uses POSIX positional forwarding for complex commands. Re-reviewed
  **PASS** on Linux/POSIX; Windows native execution remains a certification
  prerequisite.
- Integrated campaign review: conditional acceptance initially, with two test
  debts (`contract-outside-root` obsolete expectation, stale skip inventory).
  Both were reconciled at `e70f9eb0`; `test-project-state` and
  `test-runtime2-certification-guard` now pass. The async-memory suite also
  passed twice on this host (64/64 production, 20/20 mutants); the earlier
  timeout was environmental.
- Final rerun after the path fix: b3 485, b4 13415, safety+fuzz 33512,
  vm-parity (0 differing, 65 approvals, 8 sharing-oracle), project-state,
  certification guard, commands, vm-corpus completeness and rt-lint all pass
  at `86ed791a`.

## Benchmark compatibility through G9 (working checkpoint)

A separate ledger is at `docs/runtime-2/benchmark-compat-ledger.md`.

- scripting-benchmark: PASS 43/43 available Nift workloads (`NIFT_VM=require`,
  zero legacy executions).
- shell-benchmark: PASS 26/26 smoke workloads; only `native::` qualification.
- filesystem-automation: PASS 9/9 kinds including `large-read`.
- concurrency: PASS 63/63 supported scenario/cells fresh and persistent;
  `waiting-memory-10000` is the suite's declared out-of-range cell.
- task-runners: PASS 20-task graph. build-systems: PASS 50-unit build.
- website-generator: PASS 10-page build with no compiler/VM on ordinary rendering.
- template-engines: PASS 393/393 certification cells using a fresh embedded
  `libnift_c.a` adapter.
- G1 fixed at `f5202caa`; G3/G4/G5/G7/G8 at `84d64958`; G9 and the follow-on
  dynamic method/iteration/comparison/assignment work is in the working tree
  (uncommitted at this checkpoint).

Verification at this checkpoint: `make test-rt-vm` 51/51 suites passed;
vm-unit 40,458/0, b3 485/0, b4 13,426/0, safety 33,512, vm-parity PASS,
vm-adversarial (39,633 programs) and vm-former-replay (34,659) zero
non-approved differences, vm-corpus/cp25r/inventory PASS. Aggregate reference
semantics are approved (B5): computed/indexed/member/nested arguments share
identity, parameter rebinding never replaces caller storage, `copy()` and
`deepcopy()` are explicit. Exact source-hash witnesses back the new diagnostic
and evaluation-order approvals; no wording heuristic remains.

Remaining programme:

- Post-release distribution follow-ups: Chocolatey moderation, Snap manual
  promotion, and the Homebrew Linux Tier 3 mixed-configuration build. Report
  each channel from actual public evidence.
- The next campaign is the official eight-suite competitive benchmark against
  the published v4.14.0 binary using the established Linode methodology. Do not
  provision new paid infrastructure or publish competitive results under this
  release closeout.
- Do not move the immutable `v4.14.0` tag or reopen accepted compatibility and
  performance campaigns without a concrete regression.

## Post-publication CI stabilization (2026-12-15)

The published v4.14.0 release is unchanged. Source `main` head
`446592453beb4f5f9ecdca3275e834682043f6a9` is CI-green: all 11 push workflows
passed on `44659245` (Test integrity `49470477720`, FreeBSD `49470477699`,
Checkpoint 10 `49470477668`, v4.4/v4.5 `49470477617`, Gate 6B `49470477750`,
Gate 6A-R `49470477754`, Init targets `49470477746`, packaging matrix
`49470477634`, Process hardening `49470477675`, Performance `49470477858`,
Hosted diagnostic `49470477606`). Exact-head manual dispatches also passed:
Homebrew v4.14.0 `49492483067` (macOS arm64 + Linux x86_64), Stage-1B
`49492488699` (Linux/macOS/Windows), and Deep guards `49492555309` (all eight
jobs after re-running a parser-fuzz job that first hit a 10 s sanitizer
timeout on `interpolation-1m`). Distribution verification `49335783444`
remains the latest run against the unchanged published release.

The stabilization commits reconcile stale test expectations with certified
R6/R8/R9 behaviour (version consistency, file-buffer R8/R9, v4.9 selector,
v4.8 comparison/callback, v4.10 object-member, file-mode copy/move equality,
cp12c R6 probe), repair config-id/Homebrew/selftest/skip-inventory/CP01 depth
control procedures, calibrate the FreeBSD host-memory test ceiling to 76 MiB
within the approved 32 MiB allowance, pin reviewed exact-source R3 and
generated-diagnostic witnesses (including the mutation gate's seed-3 run),
and retire dead VM mutant M10 (its scalar path-kind condition was removed by
the 2026-12-13 owner decision, so it was behaviorally identical to
production). The live mutation gate passes unmutated and rejects 10/10 live
mutants. No production runtime behavior changed; **v4.15.0 is not required**.
Independent review found no correctness regression; non-blocking follow-ups
are recorded in `docs/evidence/release-4.14.0/release-verification.md`.

The competitive benchmark campaign in
`docs/evidence/benchmark-v4.14.0/PLAN.md` remains deferred; no paid
infrastructure was provisioned and no competitive results were published.

## Resume instructions (fresh session)

1. Work only in `/home/nick/Repositories/nift/runtime2-diff-cert` on branch
   `runtime-2-diff-cert`. Verify `git status` is clean and HEAD matches the
   remote branch.
2. Read `docs/runtime-2/compat-repair-ledger.md` for the detailed repair
   history, then this handover and `evidence/cross-platform-20261214.md`.
3. The compatibility repair and cross-platform certification campaign is
   complete at `49dff6dd`; do not restart accepted repair or performance
   campaigns.
4. Release preparation is complete at `49dff6dd`: version metadata, release
   notes, documentation, distribution metadata and consolidated evidence.
5. The exact-candidate non-publishing release rehearsal `49293141021` on
   `2e0d3425` passed. The external NRS contract is updated (`6ca52c6e`, 94/94)
   and PRS `1da43659` is 12/12.
6. v4.14.0 is published and immutable: do not move the tag, alter published
   assets, publish a new release, or publish public benchmarks without explicit
   owner authorization. Post-publication test/build cleanup is on `main`
   through `44659245`; no v4.15.0 is required.

## Latest verification evidence (final candidate)

Four-platform candidate `49dff6dd`: Linux/macOS/Windows run `49269797167`;
FreeBSD run `49280678562`; non-publishing release rehearsal `49293141021`;
details in `docs/runtime-2/evidence/cross-platform-20261214.md` and
`docs/evidence/release-4.14.0/release-verification.md`. Earlier accepted
increments remain covered by the suites listed in the certification evidence:
R1 native args; R2 package/process/args-cmd; R3 declarations, prepared parser,
vm-unit and vm_parity; R4 injection normal+ASan; R5/R10 host-deps, ownership,
read limits; R6 shadowing/native qualification; R7 dynamic/postfix; R8 CP19
session, session-async, resources and handle propagation; R11 cp22/cp23,
cancellation, mutants and allocation; plus cp25r/inventory, rt-lint, sanitizer
and website/template smokes.
