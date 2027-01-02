# Nift development handover


## Current development candidate: v4.26.0 (branch `v4.26-infrastructure`)

Round 1 implemented shared infrastructure (exclusions/sets/external inputs, persistent
toolchains, content dependencies, workspaces, affected tasks, automatic worktree
sharing, remote caching + reference server, policies, resources, profiling and
restoration optimisation). Rounds 2–6 added namespace-scoped remote/coordinator
credentials, server-side signature verification, packed/batched remote transfers,
foreground watch mode, persistent managed services, strict/passthrough/secret
environments, `projects`/`graph`/`explain` querying, tags/visibility/boundary rules,
polyglot adapters, dynamic task expansion/test splitting, workspace pruning, Linux
filesystem auditing/inference, self-hosted lease-based distributed execution with a
native worker and optional MCP stdio server.

Verification: v4.26 suite **890 checks** plus **10 scalability guards** and
**15 adversarial guards**, v4.25 suite **718**, portable cross-platform **95** on
Linux; commands/config/version guards pass; website modified/hash/hybrid output
equivalence with bidirectional state reuse; CERN actual verify dependsOnContent
cold 26.2 s → 1.96 s after digest key change vs v4.25 24.6 s; 20k remote restore
3.53 s; 32 concurrent worktrees one execution. R26.1 adds coordinator
heterogeneous-scheduling/snapshot hardening, streamed deferred checkpointing,
task-state serialization and watch-state fixes; exact-candidate results are
bound to the frozen commit in the external release evidence workspace
`/home/nick/Repositories/nift/v426-work/release-r261/`. Reports/evidence:
`docs/evidence/release-4.26.0/`; campaign handover:
`/home/nick/Repositories/nift/v426-work/HANDOVER.md`.

Release certification for v4.26.0 is frozen on branch `v4.26-infrastructure`:
the exact final candidate revision, artifact checksums, two independent
reviews, hosted workflow results and publication verification are recorded in
the external release evidence/ledger for that frozen commit. Earlier website
Round 18..R26 evidence is historical and is only reused where its executable
and applicable service implementations remain unchanged; R26.1 changed the
release executable and requires fresh exact-binary website certification.
The live checklist is `docs/evidence/v4.26-scalability-checklist.md`; the
authoritative roadmap with the three planned post-v4.26 campaigns (persistent
task-engine daemon, hermetic execution/sandboxing, continuous self-improvement
orchestration) is `docs/handover/ROADMAP.md`. Ordinary Nift invocations must
remain independently executable; none of the planned campaigns is implemented
or mandatory in v4.26.

This is the entry point for humans and coding agents developing Nift. Read the
project `README.md` for user-facing usage; read this file before changing the
implementation. Deeper institutional context lives in `docs/handover/`.

## Authority

For current implementation behavior, source and tests are authoritative. The
standalone `nift-regression-suite` is the implementation-independent executable
contract. Current user documentation and the source branch of the Nift website
describe public usage. Git records exact history. These handovers preserve
development practice, architectural rationale, and decisions that are not cheap
to reconstruct from those sources.

When sources disagree, investigate. Do not force current code to match an old
handover statement, and do not dismiss a mismatch as stale prose without checking
whether it is a regression.

## Current identity

- Product: **Nift**, a dependency-aware website generator and task runner.
- Current published release: **Nift v4.25.0** (tag `v4.25.0` targeting
  `a1e63417ec7346b7bb0caa17d5210bd1f6d9a147` on `main`). The original certified
  baseline-compatible Linux executable is
  `505eecf1697c871bc2f7dfc207fabbcd9c76e5c7b283a263102895baaf0f4ba9`;
  the public GitHub Linux asset requires x86-64-v3 and is documented in
  `docs/evidence/release-4.26.0/V425_ARTIFACT_DISCREPANCY.md` and
  `/home/nick/Repositories/nift/LAB_V425_PROVENANCE_RECONCILIATION.md`.
- Current release candidate (frozen, exact revision certified externally):
  **Nift v4.26.0** on branch `v4.26-infrastructure`. It adds shared
  engineering infrastructure, task-runner hardening and the R26.1
  coordinator/watch/task-state closure described in
  `docs/evidence/release-4.26.0/R26_1_CLOSURE_REPORT.md`. Exact candidate
  revision, Linux baseline x86-64 executable/archive hashes, hosted
  certification and publication verification are recorded in the external
  release evidence/ledger keyed by the frozen commit.
- Current executable identity: `Nift v4.26.0` on `v4.26-infrastructure`;
  published `main` carries the preceding v4.25.0 release until the certified
  v4.26.0 commit is fast-forwarded and tagged.
- Language/toolchain: C++17 and Make.
- Output convention for modern projects: `public/`.
- Current project phase: **v4.26.0 frozen candidate certified and published
  from the exact certified revision (evidence bound externally to the frozen
  commit); post-release roadmap work remains deferred**. The v4.25 product/test
  campaign and retrospective certification are complete. `release.yml`'s
  mechanical guard requires all 15 maintained pre-release workflows plus a
  non-publishing Release artifacts rehearsal on the exact final commit.
- Public documentation: the separate `nift-dev.github.io` repository; Labs:
  `lab` (`lab.nift.dev`).
- External contract: the separate `nift-regression-suite` repository.
- Embedded minifier: `minifypp/`, synchronized with standalone Minify++.
- Embedded JSON parser: `jsonic/include/json.h`, synchronized with standalone
  Jsonic++; `src/Json.h` is a compatibility wrapper.
- Embedded markup converter: `markuppp/`, synchronized byte-for-byte with the
  current standalone Markup++ candidate (`make test-markuppp-sync`); standalone
  remains canonical.
- Source comments are opaque: `@//` for a single line and `@/* ... */` for a
  multiline block. Comment bodies are skipped without parsing Nift syntax.
- Snap Store publication is asynchronous relative to GitHub releases and is
  manual-only: `snap.yml` validates/builds locally without contacting or
  mutating the Store, while `snap-promote.yml` (workflow_dispatch, defaulting
  read-only status) promotes completed connected edge builds after the
  maintainer inspects the Snapcraft build page. Required architectures are
  amd64, arm64, armhf, ppc64el and s390x; riscv64 is best-effort and never
  blocks a release. `packaging/snap_release.py` has no initial remote-build
  polling and only short bounded waits after deliberate channel mutations.

Historical release provenance follows.

- v4.13.0 targets `a703876c1b56434b8295413997321bb055c225d5`; annotated
  tag object `882c464a899e534aadab44c527b924cca39d238e`. Release workflow #77
  passed, including all three public-installer smoke lanes. See
  `docs/evidence/release-4.13.0/release-verification.md`.
  Immutable v4.11.0 targets `c8d9c266518d115e4f289c5c6a2b94ddd7ee9968`;
  annotated tag object `aca0cc8bfe5b0b906b300d6f92ad1ef9bb23b9e2`.
  Release workflow #38049463374 and all public installer lanes passed. Exactly
  five public assets, all four native public archive lanes (#38049878898), Linux
  published-artifact NRS/PRS and deployed website bytes were independently verified.
  Chocolatey 4.11.0 was submitted via #38049985758; feed status is Submitted/Pending,
  not approved. Snap edge version metadata is available for the five required
  architectures; Store promotion remains manual-only. Release verification is
  recorded in `docs/evidence/release-4.11.0/release-verification.md`.
  External contracts are NRS `6da99128a5ea053551fe952a4994a390a38d0258`
  (94 modules) and PRS `1da43659da269c96af21aea7234799d2ad56b2df` (12 modules).
  The v4.10 performance campaign is historical and closed. Frozen official
  benchmark evidence remains unchanged; sort/tiny-save architecture, persistent
  indexing and Jsonic++ optimization remain deferred.
  The v4.11 incremental correctness and process-hardening campaigns are accepted
  and CLOSED. Hash/hybrid builds retain per-consumer dependency snapshots;
  native reads record consumed bytes. Modified mode remains timestamp-based.
  POSIX launch preparation and failure cleanup, and Windows child environment,
  handle inheritance, redirects and Unicode capture paths are certified natively.
  No urgent unresolved correctness blocker is known. Further hardening is
  demand-driven; do not reopen these campaigns without a concrete regression.
  Release preparation and authorized publication are complete. The exact-candidate
  certification and rehearsal remain historical provenance. No new feature,
  performance or architecture campaign is authorized by release closeout. STOP
  for next direction; do not move the immutable tag or promote Snap channels.
  Production process source ends at `bb7c95a531d35670352dfa412ec535e9dbdae1cd`;
  `0b642c8` changes a test fixture/evidence and `c16ca7a` records closeout evidence.
  See `docs/evidence/v411-process/closeout.json` and the accepted post-hardening
  review at `docs/evidence/v411-state-review/review.json`.
- Public documentation: the separate `nift-dev.github.io` repository.
- External contract: the separate `nift-regression-suite` repository.
- Embedded minifier: `minifypp/`, synchronized with standalone Minify++.
- Embedded JSON parser: `jsonic/include/json.h`, synchronized with standalone Jsonic++; `src/Json.h` is a compatibility wrapper.
- Embedded markup converter: `markuppp/`, synchronized byte-for-byte with the current standalone Markup++ candidate (`make test-markuppp-sync`); standalone remains canonical.
- Source comments are opaque: `@//` for a single line and `@/* ... */` for a
  multiline block. Comment bodies are skipped without parsing Nift syntax.
- Snap Store publication is asynchronous relative to GitHub releases and is
  manual-only: `snap.yml` validates and builds locally without contacting or
  mutating the Store, while `snap-promote.yml` (workflow_dispatch, defaulting to
  read-only status) promotes completed connected edge builds after the
  maintainer has inspected the Snapcraft build page. The five required
  architectures (amd64, arm64, armhf, ppc64el, s390x) must be complete; riscv64
  is best-effort and never blocks or fails a release. The coordinator
  (`packaging/snap_release.py`) has no initial remote-build polling and only
  performs short bounded waits after a deliberate channel mutation.

Do not habitually reduce Nift to “a static site generator.” Nift generates
website artifacts, but those artifacts may contain client applications, consume
APIs, or form a frontend for a dynamic backend. “Website generator” is the
settled general term.

## The compact mental model

```text
tracked content + templates + structured build-time data
                         ↓
          dependency-aware composition
                         ↓
        optional final-output minification
                         ↓
                   ordinary files
```

Nift provides the glue without trying to become the universe. HTML, CSS,
JavaScript, React, Vite, backend services, npm, Make, and deployment tools remain
themselves. Nift owns the small build-time job it can perform precisely.

## Six things not to misunderstand

1. The modern simplification was deliberate. Do not restore LuaJIT, ExprTk,
   mutable template scripting, arbitrary shell execution, or build hooks merely
   because older Nift had them.
2. Dependencies and requirements are different. A dependency can change output
   bytes; a requirement protects a checked project relationship. Missing concrete
   paths make the referrer stale, while a currently tracked producer owns its own
   output/build state and does not transitively stale or fail pages that link to it.
3. The external regression suite is a black-box behavioral contract, not a copy
   of C++ internals.
4. Standalone Minify++ owns the independent minifier identity. Nift consumes it
   through `<minify/Minify.h>` and minification remains opt-in.
5. Standalone Jsonic++ owns the independent JSON-parser identity. Nift vendors its
   exact `include/json.h` as `jsonic/include/json.h`; parser changes originate in Jsonic++,
   synchronize into Nift, and then pass Nift JSON/schema/parser/incremental contracts.
6. Standalone Markup++ owns markup conversion. Nift evaluates its own template
   language first, calls only Markup++'s public API, and never reparses generated
   HTML. Markup sources and host-resolved includes are dependencies.
7. Green tests are the start of confidence, not permission to stop reasoning.
   Read relevant implementation, attack assumptions, preserve reproducers, and
   test interactions.

## Repository map

- `src/`: Nift implementation.
- `tests/`: implementation-local focused and integration tests.
- `benchmarks/`: reproducible large-project performance fixtures.
- `minifypp/`: embedded standalone-style Minify++ subtree.
- `jsonic/`: vendored Jsonic++ public header used by Nift core.
- `markuppp/`: embedded Markup++ public API, implementation and vendored cmark engine.
- `ARCHITECTURE_RULES.md`: concise current architectural review checklist.
- `PERFORMANCE.md`: retained performance rationale and checkpoint evidence.
- `docs/PLATFORM-TARGETS.md`: current `nift init` extension/hosting-target contract and provider ownership boundaries.
- `ReleaseNotes.md`: public implementation checkpoint history.
- `docs/handover/PROJECT-CONTEXT.md`: historical and product mental model.
- `docs/handover/ARCHITECTURE.md`: implementation architecture, subsystem
  boundaries, safety/performance invariants, and source-reconciliation checklist.
- `docs/handover/DEVELOPMENT.md`: expected development/checkpoint workflow.
- `docs/handover/TESTING.md`: validation architecture and historical bug lessons.
- `docs/handover/DECISIONS.md`: settled, rejected, and unresolved decisions.
- `docs/handover/RELEASES.md`: release-candidate and public-action guidance.
- `docs/handover/PACKAGING.md`: release artifacts, package recipes, store
  publication workflows, credentials, and the externally maintained/legacy
  Flathub listing.
- `docs/handover/PENDING-WEBSITE.md`: internal queue of implementation-driven
  website changes that must be completed during release preparation.
- `docs/handover/ROADMAP.md`: living production-readiness risk assessment.
- `docs/handover/V4.3-LANGUAGE-CAMPAIGN.md`: living v4.3 language/scripting campaign, including the accepted CP115–CP167 JSON/object, agent `nift eval`, project-model, front-matter, schema, typed-content and taxonomy implementation plan.
- `docs/handover/V4.4-EXECUTION-SHELL-PACKAGES.md`: planned v4.4 execution/shell/package campaign; this is the authoritative forward plan for intentionally restoring process execution, shell UX and build hooks on the modern language foundation, plus the Git-native package system and first SQLite package.
- `docs/handover/V4.5-NATIVE-RUNTIME-SHELL.md`: authoritative v4.5 campaign plan for direct script/REPL invocation, finished shell job control, host/target introspection, native threads/mutexes and async/await, C-ABI FFI, and promotion of the existing embedded Engine/C ABI into a supported scripting/template runtime.

### Detailed subject handovers

The documents above are the fastest operational route into the repository. These
deeper living documents retain chronology, debate, examples, rejected paths, test
matrices, and implementation cautions:

- `PROJECT-HISTORY.md`: detailed Nift history and institutional context.
- `ARCHITECTURE.md`: durable codebase model and concrete orientation exercise.
- `PARAMETER-INTERPOLATION.md`: `$[...]` behavioral contract and task context.
- `PARAMETER-INTERPOLATION-IMPLEMENTATION.md`: source-aware implementation plan.
- `PROJECT-CONTRACTS.md`: config-declared project contract semantics, rejected alternatives, route-contract distinction, and required executable evidence.
- `CHECKPOINTS.md`: evidence-based development checkpoint methodology.
- `WEBSITE-CHECKPOINTS.md`: website work coordinated with product checkpoints.
- `HANDOVER-MAINTENANCE.md`: document ownership and maintenance architecture.
- `ECOSYSTEM-OVERVIEW.md`: cross-project orientation and repository roles.
- `ECOSYSTEM-HISTORY.md`: detailed institutional context for the ecosystem.
- `ECOSYSTEM-ROADMAP.md`: shared production-readiness principles.

All are living documents subordinate to current repository evidence. Reconcile and
revise them rather than preserving stale transfer language as immutable history.

## Build and validation entry points

```bash
make
```

Focused targets are defined in the Makefile, including JSON, schema, parser,
control-flow, dependency, requirement, path-safety, persistence/concurrency, and
Minify++ integration tests. Inspect the current Makefile rather than relying on a
copied command list. The external contract runs from its own repository:

```bash
NIFT_BIN=/absolute/path/to/nift ./run-contract.sh
```

Performance entry points currently include `make benchmark-10k`,
`make benchmark-memory-10k`, `make test-tracking-scaling`, and
`make test-full-build-scaling`, and `make test-recovery-epoch`. `make test-performance-scaling` runs both
scaling guards plus the direct recovery-epoch complexity guard. Keep them: Nift has independently suffered O(n²) regressions in
tracked-project validation and in per-output transactional filesystem recovery.

The current Makefile defines `test-sanitize` and `test-sanitize-lifetime` for
ASan/UBSan validation; the lifetime target also enables LSan on Linux. Deep
recursion/fuzz walls use the maintained `checkpoint-9-parser-fuzz` target and
deep-capable sanitizer. Keep the profiles separate: use-after-scope instrumentation
inflates evaluator stack frames, so the lifetime corpus is intentionally shallow. Inspect
the current targets and record actual commands/results. `test-warnings` checks
GCC/Clang first-party code, and `test-binding-warnings` checks native wrappers.
`test-v410-allocation-guard` is an explicit Valgrind capture/dispatch regression
guard registered in the performance workflow. Normal builds are not sanitizer
evidence.

## Development checkpoint rule

A checkpoint is a coherent, evidence-backed state suitable to become the next
trusted baseline. It is not automatically a commit, tag, version, release, push,
or deployment.

```text
trusted baseline → bounded work → evidence → checkpoint candidate
                → reconciliation → validated checkpoint
```

For substantial changes, report baseline provenance, scope, tests added,
focused/full validation, risk-specific checks, performance/memory evidence where
relevant, website/docs/handover impact, repository state, and remaining limits.
The newest files do not become trusted merely by existing.

## Public-action boundary

The current user authorization covers normal v4.11 release-preparation commits
and pushes, exact-candidate hosted certification, manual Deep guards and the
non-publishing Release artifacts rehearsal. It does not authorize a tag, GitHub
release, package submission, website release-state publication, or new engineering
campaign. Stop after the readiness report for explicit final release authorization.

## Preserved local evidence and release inputs

Historical local campaign evidence under `docs/evidence/v411-hardening/` and
`docs/evidence/v411-resume/`, the original
`docs/evidence/v411-process/preserved-drafts.patch`, and
`tests/observed_dependency_boundary_reproducer.py` are intentionally preserved.
The exact 38-file inventory and classifications are in
`docs/evidence/v411-state-review/review.json`. Do not delete them to make status
empty, automatically commit them, or treat superseded drafts/red reports as
current implementation instructions. They are not release inputs. Release archives
are built in fresh hosted checkouts and stage only the executable, README and
LICENSE; never package this local workspace wholesale.

Deep guards remains manual-only: run before release candidates and after substantial
parser/runtime/FFI/process changes; optionally weekly during active stabilization.
Do not rename it or add scheduling as part of release preparation.

## Jsonic++ synchronization

Nift no longer treats `src/Json.h` as an independently owned parser. The canonical
parser is standalone Jsonic++ `include/json.h`; Nift mirrors the standalone project under `jsonic/` and consumes its public header at
`jsonic/include/json.h`, while `src/Json.h` remains a compatibility include for existing
Nift source. After any Jsonic++ parser change, run standalone Jsonic++ tests and
`make check-nift-sync NIFT_DIR=/path/to/nift`, then Nift `test-json`, schema, JSON
binding, contracts and affected full integration gates. Minify++ also vendors the
same parser privately and must be reconciled separately before the ecosystem
checkpoint is complete.

## Markup++ synchronization and template boundary

Standalone Markup++ is canonical. Nift mirrors its public header, converter
sources, licence and vendored cmark files under `markuppp/`; run
`make test-markuppp-sync MARKUP_DIR=/path/to/markup` after either side changes.
Nift owns filesystem policy, dependency recording and template evaluation;
Markup++ remains IO-free and knows nothing about Nift.

`@markup(format){source}` and `@markup(format, path)` accept `md`, `adoc` or
`rst` (and their long names). Nift resolves and templates the source first,
records file/include dependencies, converts it once, and appends the HTML
directly. Never re-enter the template parser on conversion output: generated
`@...` or `$[...]` text is data. Markdown retains Markup++'s raw-HTML default;
AsciiDoc and RST retain their converter capability policy. Includes are resolved
by Nift inside the project root and their contents are templated before Markup++
continues conversion. Include resolution participates in the same input-loop
tracking as `@input` and `@markup` file sources, so a cycle that closes through
a nested `@markup` directive is reported as a cycle rather than exhausting the
parse-depth guard.

RST raw directives are fail-closed: `.. raw::` is disabled by Markup++ and Nift
surfaces the converter diagnostic as a build error. AsciiDoc `pass:[...]` and
`++++` passthrough and Markdown raw HTML remain available. Inline `@markup` and
`@json` bodies are delimited with brace counting that already ignores quoted
strings, comments and backtick code spans/fences; a lone unmatched `}` in plain
prose still terminates the block, so prefer the file-backed forms for prose that
must contain unbalanced braces.

`@json` is name-first. Its supported forms are `@json(name, path)`,
`@json(name, schema-path, path)`, `@json(name, schema-name, path)`, and the
corresponding inline forms `@json(name){...}`, `@json(name, schema-path){...}`
and `@json(name, schema-name){...}`. Inline bodies are templated before parsing;
schema names refer to earlier JSON bindings. Source and schema files remain
project-bound dependencies.

In the schema position a bare identifier is a schema binding name and must
already exist; a quoted string is a schema path. A missing bare schema name is a
build error and never falls back to a same-named file.

## Maintaining this handover

This handover and every linked handover document are living project
infrastructure. Review them whenever architecture, behavior, development or test
workflow, release procedure, project relationships, or durable decisions change.
Add lessons from significant investigations and bug families. Correct, reorganize,
split, consolidate, or remove obsolete material. Do not turn the files into
append-only diaries: individual defects normally belong in tests and Git history;
the handover should retain the durable lesson.

A substantial checkpoint is not complete until handover impact and the living
production roadmap have been considered. When the checkpoint changes protected
behavior, regression coverage, test families, or validation evidence, also review
the website's Battle Tested page and related public reliability claims before
calling the Nift work complete.
## 2026-08-18 — vendored Jsonic++ memory-safety gate

- Standalone Jsonic++ Checkpoints 1A and 1B are complete for the maintained lifetime corpus. Sanitizer/RSS evidence is supplemented by an independent Valgrind 3.26.0 Linux pass at canonical Jsonic++ commit `b9d0ff3`: 40 corpus iterations, 0 errors, 0 bytes in use at exit, all 6,579,515 allocations freed.
- Nift's vendored Jsonic++ documentation is synchronized with that canonical record. This is component-level evidence only; Nift's own lifecycle, incremental-state, watch/endurance, large-project and cross-project integration memory gates remain open.
- Keep standalone Jsonic++ as the source of truth for parser lifetime evidence and rerun Nift integration checks whenever the vendored parser implementation changes.
## 2026-08-18 — standalone Minify++ memory-safety checkpoint

- Nift's vendored Minify++ test infrastructure now mirrors the standalone Checkpoint 2A lifetime corpus and CLI stress harness. Standalone Minify++ at `db2a6ff` passed its sanitizer/RSS/CLI campaign without requiring a production source fix.
- This is component-level evidence only. Do not claim Nift-owned Minify++ lifecycle/resource behavior until the later cross-project integration checkpoint exercises that ownership boundary directly.
- Independent standalone Minify++ Valgrind confirmation remains open because the current environment has no Valgrind executable.

## 2026-08-18 — standalone Minify++ memory-safety gate complete

- Standalone Minify++ Checkpoints 2A and 2B are complete. The independent gate used Valgrind 3.26.0 on Linux x86_64 at canonical Minify++ commit `2a51a38`: 30 lifetime-corpus iterations, 0 errors, 0 bytes in use at exit, all 2,448 allocations freed and 184,908 KiB peak Valgrind process RSS.
- The exact evidence is mirrored under `minifypp/docs/evidence/` so Nift's vendored component record remains synchronized with the canonical standalone checkpoint. This is still component evidence, not a Nift lifecycle/resource verdict.
- The memory campaign now advances to Nift core command/state/failure-recovery lifetimes. Long-duration watch/10k endurance remains later, and sustained component-integration ownership stress remains reserved for the cross-project checkpoint.

## Memory-safety Checkpoints 3 and 4A (2026-08-18)

- Checkpoint 3 core lifecycle evidence is retained under `docs/evidence/memory-safety/checkpoint-3-core.json`; 57 sanitizer-backed lifecycle/test phases passed without ASan/LSan/UBSan findings.
- Checkpoint 4A retains native and sanitizer watch evidence plus the 10k worker/minification matrix under `docs/evidence/memory-safety/`.
- `build-auto` exits after a failed watched rebuild; failure/repair cleanup therefore remains part of the repeated command-lifecycle corpus rather than the one-process watch soak.
- Checkpoint 4B is still open pending `make valgrind-memory-safety-checkpoint-4` on Linux with Valgrind.

## Checkpoint 4B Valgrind shutdown-harness correction (2026-08-18)

- The first Linux/Valgrind Checkpoint 4B attempt did not produce leak evidence because `checkpoint4_watch_endurance.py` signalled only the Valgrind supervisor PID and waited four seconds; the monitored `build-auto` process could remain alive underneath it.
- The harness now launches the monitored command in a dedicated session/process group, sends SIGINT to the whole group, allows 30 seconds for Valgrind to finalize its leak report, then escalates to SIGTERM/SIGKILL only if shutdown genuinely wedges.
- A direct Nift probe and a synthetic supervisor+child probe both complete through the new SIGINT path. Checkpoint 4B remains pending until `make valgrind-memory-safety-checkpoint-4` is rerun on Linux with Valgrind and its JSON evidence passes.

## Checkpoint 4B acknowledgement-driven watch harness (2026-08-18)

- The second external Valgrind attempt shut down cleanly and itself reported 0 bytes in use at exit, 39,102 allocations / 39,102 frees and 0 errors, but `build-auto` exited before the 30-cycle workload completed.
- Root cause was test pacing: the harness issued edits every 220 ms regardless of whether the much slower Valgrind-supervised rebuild had finished. That could mutate a dependency while the previous rebuild was still reading it.
- The watch harness is now acknowledgement-driven. After each edit it waits for `public/index.html` to receive a new mtime before issuing the next edit, with a configurable rebuild timeout. The interval is now only an optional post-acknowledgement pause.
- A synthetic slow-supervisor probe completed 30/30 cycles through the new path. The partial clean Valgrind result is useful diagnostic evidence but does not close Checkpoint 4B; rerun the maintained target and retain the full JSON evidence.

## Checkpoint 4B terminal-safe supervisor correction (2026-08-18)

- The third external attempt completed all 30 watch cycles and showed Valgrind-process RSS settling at 197,864 KiB from the midpoint through completion, but shutdown escalated to SIGKILL (`process_exit_status=-9`) before Valgrind could emit a final heap report.
- The harness now launches watch mode with stdin connected to `/dev/null`, so a failed endurance run cannot alter the caller's interactive terminal settings.
- `valgrind_nift.sh` now remains as an explicit supervisor, traps SIGINT/SIGTERM from the harness, forwards the signal to Valgrind and waits for Valgrind to finish. This preserves Valgrind's opportunity to observe Nift termination and write its final leak/error summary.
- A synthetic forwarding-supervisor probe completed 30/30 acknowledgement-driven cycles and shut down through SIGINT with exit 130. Checkpoint 4B remains open until the corrected external Valgrind target completes and its final report is retained.

## Memory-safety Checkpoint 4 complete (2026-08-18)

- Checkpoint 4B now passes on the external Linux/Valgrind host at Nift commit `92e6c05`.
- The corrected acknowledgement-driven watch corpus completed all 30 cycles in 14.044 seconds and shut down through the intended SIGINT path (`process_exit_status=130`, `shutdown=sigint`).
- Machine-readable evidence is retained at `docs/evidence/memory-safety/checkpoint-4-watch-valgrind.json`.
- Wrapper/supervisor RSS was 3,824 KiB at cycle 20 and cycle 29. Treat this as operational telemetry, not the leak oracle.
- Combined with Checkpoint 4A's native 180-cycle settling run, sanitizer watch run and 10k worker/minification matrix, Checkpoint 4 is complete. The memory-safety campaign advances to Checkpoint 5 (tscc).

## Memory-safety Checkpoint 6 complete (2026-08-18)

- At commit `9b64e94`, standalone/embedded synchronization passed for Jsonic++ (20 mirrored files) and Minify++ (24 mirrored files).
- Native cross-component integration completed 60 rounds over 90 pages with schema-validated JSON, Project Contracts, HTML/CSS minification and ordinary content/template rebuilds in the same project. Twenty malformed-JSON/minifier-configuration failures were injected and each recovered successfully.
- The sanitizer build completed 12 rounds over 30 pages with four injected failure/recovery transitions and no ASan/LSan/UBSan finding.
- Focused JSON/schema, Contracts, Minify++, cross-feature, incrementality and persistence/concurrency contracts remain green. Exact evidence is retained under `docs/evidence/memory-safety/checkpoint-6-*.json`.
- Corrected Checkpoint 6B passed externally at commit `03e18b4`: 19 separate Nift invocations ran directly under Valgrind across a 40-page / 12-round mixed workload with four expected component failures; every invocation reported zero Valgrind errors and no non-zero definite/indirect/possible leak bytes. All 12 recovery phases and the final clean build passed. Exact evidence is retained at `docs/evidence/memory-safety/checkpoint-6-valgrind.json`.
- The generic memory campaign completed here. At that point the roadmap moved to incremental-vs-clean equivalence, filesystem/transaction integrity, parser fuzz/resource boundaries and cross-platform behavioural equivalence; all of those later checkpoints are now complete and the hardening plateau has been reached.

## Checkpoint 6B instrumentation correction (2026-08-18)

- The first external 6B `FAIL` is not Nift evidence: the target accidentally ran Valgrind around `python3 scripts/checkpoint6_integration.py`, so Memcheck observed the Python harness rather than the Nift subprocesses.
- `checkpoint6_integration.py --valgrind` now runs every Nift invocation directly under Memcheck. Exit 99, non-zero `ERROR SUMMARY`, and non-zero definite/indirect/possible leak byte counts fail the harness even during deliberately expected Nift build failures.
- The final evidence records each monitored Nift invocation. A synthetic Valgrind shim completed the mixed workload and verified the corrected process boundary.
- Rerun `make valgrind-memory-safety-checkpoint-6`; only that corrected result can close 6B.

## Checkpoint 6B completion note (2026-08-18)

- The corrected external run supersedes the rejected Python-wrapped attempt.
- Commit under test: `03e18b4`; platform recorded by the evidence: Linux 7.0.0-29 x86-64.
- Workload: 40 pages, 12 rounds, four injected Jsonic++/Minify++ failure paths, 12 successful repair phases, 19 directly Valgrind-monitored Nift invocations.
- Every monitored invocation recorded `ERROR SUMMARY: 0 errors`; no non-zero definite/indirect/possible leak bytes were reported.
- Checkpoint 6 is fully closed. Do not keep adding generic memory torture unless future changes invalidate this evidence; advance to Checkpoint 7.
## Battle Tested pre-Checkpoint-7 editorial baseline (2026-08-18)

- The website now defines Battle Tested as scoped executable evidence, not test-count marketing or a claim of perfection. It distinguishes test hardening from field hardening and explicitly acknowledges Nift's shorter production exposure.
- Checkpoint 6 memory/resource evidence is public and complete. Checkpoint 7 incremental-vs-clean equivalence is deliberately described as the next planned/current frontier, not a proven property.
- When Checkpoints 7–10 complete, reconcile implementation ↔ regression evidence ↔ HANDOVER/checkpoint ↔ public Battle Tested claims and promote only the properties actually established.

## Checkpoint 7 complete — incremental-vs-clean equivalence (2026-08-18)

- Maintained gate: `make checkpoint-7-incremental-equivalence`.
- Commit under test: `93b7c2c`.
- All three incremental modes were exercised across 8 deterministic seeds × 30 mutations each: 720 complete public-output-tree comparisons.
- Mutation coverage included content, templates, JSON, schemas, Project Contracts, build-thread config, shared input dependencies, metadata and tracked-page add/move/remove operations.
- After every mutation, the incremental tree was compared byte-for-byte (SHA-256 per path) with a clean `build-all` from the same logical project state. All 720 comparisons passed.
- Discovery corrected the oracle rather than Nift: untracked files in `public/` are user-owned and should not be erased to simulate a clean build. The maintained harness removes only generated tracked outputs and page build metadata.
- Evidence is scoped deliberately: the generated/mutated states tested establish equivalence for that corpus; this is not an absolute proof over every possible Nift project.
- Checkpoint 8 still makes sense unchanged: it attacks safe failure and persistent-state integrity under hostile filesystem/interruption conditions, a property not exercised by successful incremental equivalence.

## Checkpoint 8 complete — filesystem/transaction integrity (2026-08-18; CP3 direct-write contract, reconciled 2026-09-04)

- Maintained gate: `make checkpoint-8-filesystem-transaction`.
- Exact evidence is retained at `docs/evidence/checkpoint-8/filesystem-transaction.json`. The recorded commit is the head the gate ran under; the evidence and the gate description were refreshed in the v4.0.9 cycle (2026-09-04) to match the CP3 direct-write contract and to add the unreadable `@input` case (case count 16 → 17).
- The seventeen Linux adversarial cases are: unreadable content, unreadable template, unreadable `@input`, unreadable JSON, dangling symlink, symlink loop, file↔directory obstruction classes, read-only output/state directories, metadata-write obstruction/recovery, long Unicode path, `RLIMIT_FSIZE` partial-write pressure, forced `SIGKILL` during a 48 MiB generated-output write, stale-temporary recovery that preserves temporaries owned by a live concurrent process, long-running `build-auto` recovery of a dead-owner temp on the next relevant build pass, and identical-output rebuilds that must still refresh modified-mode current-state metadata.
- **Write contract (CP3 direct-write).** Regenerable generated output and `.info.json` page metadata are written **in place** (`write_direct_file`, truncate + write) — not through a temporary and not atomically replaced. The durable `.nift/.unfinished` marker is the interruption protection: a failed or interrupted build never claims success, the marker remains, an ordinary build refuses while it is present, and `build --repair` reconstructs the complete correct output, clears the marker, and leaves `nift status` clean. A failed/killed direct write may therefore leave a truncated output; repair (not an atomic replace) is the recovery path. This deliberately replaced the pre-CP3 temp-and-rename output writes for performance (see `docs/handover/CP3-DIRECT-WRITE-REPORT.md`); the write-interruption checkpoint cases assert the marker-and-repair invariants, not last-good output preservation.
- **Retained atomic machinery.** Authoritative state files that are not regenerable (`tracked.json`, `config.json`, hashes, and other committed state) remain `write_file` temp-and-rename, atomic on POSIX. Stale-temporary recovery applies to that retained machinery: each output/state parent is scanned at most once per build pass when that parent next receives a write, and only temporaries whose recorded owner PID is no longer live are removed. Idle `build-auto` polls are not background garbage collection; a later relevant pass gets a fresh recovery opportunity. This preserves bounded full-build scaling, long-running recovery and concurrent writers.
- Failed output writes do not refresh page metadata. Failed metadata writes leave the page stale so `nift status`/`nift build --repair` can repair it.
- Historical bug families fixed around this checkpoint: unreadable inputs being conflated with empty files; directory-as-file reads reaching a `std::length_error` abort; the later O(n²) full-build regression caused by scanning an output directory before every transactional write. The v4.0.9 cycle additionally fixed the CLI `ProjectInfo::read_shared_source` regression that silently rendered unreadable content/`@input`/template sources as empty (it returned an empty string instead of `nullptr`, masking "not readable" diagnostics).
- Claim scope is intentionally limited to the tested Linux failure classes. Direct ENOSPC and platform-specific Windows/macOS permission/locking semantics remain outside this checkpoint and belong in later platform evidence.
- Checkpoint 9 remains appropriate and distinct: fuzz/sanitizer the n++ parser and explicit resource/depth boundaries, without duplicating standalone Jsonic++ or Minify++ parser campaigns.

## Checkpoint 9 complete — parser fuzz/resource boundaries (2026-08-18)

- Maintained gate: `make checkpoint-9-parser-fuzz`.
- Commit under test: `45d96ba`; exact evidence is retained at `docs/evidence/checkpoint-9/parser-fuzz.json`.
- Sanitizer-backed corpus: 1,200 grammar-aware generated/mutated n++ cases across seeds 9001/17713/424242 plus 17 explicit resource/depth boundaries.
- Final outcomes: 1,217 total cases; 234 successful builds; 983 controlled Nift errors; 0 timeouts; 0 crashes/signals; 0 ASan/LSan/UBSan findings.
- Boundary coverage included recursive control flow around the 64-level parser guard, 8 MiB literal templates, multi-megabyte comments/content, 1 MiB parameters/interpolations, 100k balanced parentheses and high-volume Unicode.
- The 64-level parser-depth boundary was verified directly: 16/32/63/64 succeeded for the nested fixture; 65/80/128 failed cleanly. The diagnostic was clarified from `maximum @input depth` to `maximum template parse depth` because the limit covers recursive parser entry generally.
- No n++ crash/memory bug was found in this campaign. Existing parser/content, comments, control-flow, template-optional, Contracts, Checkpoint 7 and Checkpoint 8 gates remain green.
- Checkpoint 10 still makes sense and is now the final deliberate-hardening campaign: cross-platform behavioural equivalence via normalized Linux/macOS/Windows CI evidence, not merely compilation.

## Codex handover for Checkpoint 10 (2026-08-18)

- The repository is intentionally paused after Checkpoint 9 at a clean handoff boundary.
- The full Checkpoint 10 execution/design brief is now committed at `docs/handover/CODEX-CHECKPOINT-10.md`.
- Preferred execution is a GitHub Actions matrix over `ubuntu-latest`, `macos-latest` and `windows-latest`, with normalized per-platform JSON artifacts and a final semantic comparison job.
- Compare user-visible output semantics separately from selected internal behavioural state; normalize only documented platform noise and keep genuinely platform-specific filesystem expectations separate.
- Checkpoints 7–9 are regression constraints during cross-platform fixes: `make checkpoint-7-incremental-equivalence`, `make checkpoint-8-filesystem-transaction`, and `make checkpoint-9-parser-fuzz`.
- Do not promote Battle Tested claims until the required matrix and final comparer are green. After Checkpoint 10, deliberately stop adding arbitrary hardening checkpoints and move toward distribution, real-world dogfooding and the planned AI-DX example-site experiment.

## Checkpoint 10 complete — cross-platform behavioural equivalence (2026-08-18)

- Maintained gate: `make checkpoint-10-cross-platform`; decisive CI workflow: `.github/workflows/checkpoint-10-cross-platform.yml`.
- Final passing run `32118334090` at commit `f1512bf` executed the same 18 portable contracts on `ubuntu-latest`, `macos-latest` and `windows-latest`; each runner uploaded normalized JSON and the final artifact-consuming comparer reported zero portable mismatches.
- Evidence compares normalized complete output-tree hashes, selected tracked/build metadata, status classes, lifecycle/failure/recovery observations and diagnostic classes. Normalization is deliberately limited to path separators and non-contractual CRLF/LF spelling.
- Two separately classified platform contracts passed: the Windows `.exe` suffix and portable deletion of Nift-owned artifacts (build metadata is read-only, and page outputs preserve their source content file's permissions, so restoration of write permission before deletion is handled portably).
- The campaign found and fixed a genuine Windows defect: tracked `mv`/`rm` could leave stale generated output and metadata while tracking state moved on. `filesystem::remove_owned_file` now removes Nift-owned artifacts portably (restoring write permission as needed); the cross-platform add/move/remove lifecycle is the maintained regression.
- Checkpoints 7–9 were rerun after the change and remain green: 720 incremental-equivalence comparisons, 13 filesystem/transaction cases and 1,217 sanitizer-backed parser/resource cases.
- Exact run/artifact identities, SHA-256 archive digests, scope, findings and limitations are retained in `docs/evidence/checkpoint-10/cross-platform-equivalence.json`.
- The deliberate hardening sequence is now at its planned plateau. Future emphasis moves to distribution, real-world dogfooding, field exposure and evidence-driven work; do not invent Checkpoint 11 by default.

## v4.0.3 shorthand ternary follow-up (2026-08-19)

- Lazy ternary rendering now also accepts `$[condition ? true-branch]` as shorthand for an empty false branch. The condition is still evaluated by the same condition evaluator as `@if`, and the true branch is parsed only when selected; a false shorthand branch produces no output and no dependency/requirement side effects.
- The source-tree and independent black-box control-flow contracts cover selected/unselected shorthand branches, nested shorthand ternaries and lazy dependency behavior.

## v4.0.3 pure-expression follow-up (2026-08-19)

- `$[...]` now supports pure numeric expressions with `+`, `-`, `*`, `/`, integer-valued `%`, unary signs and parentheses. The same arithmetic is available inside `@if`/ternary conditions; division/modulo by zero, non-integer modulo and arithmetic on non-numeric values fail cleanly.
- `@pathtopage(n)` retains absolute-page semantics, while an explicit leading sign selects a relative offset: `@pathtopage(+1)`, `@pathtopage(-1)`, `@pathtopage(+$[offset])`, etc. Existing `$[paginate.previous]` / `$[paginate.next]` remain supported.
- The feature was defined by source-tree and independent regression tests before implementation.

## v4.0.3 pure collection operations follow-up (2026-08-19)

- Added immutable, composable typed collection operations: `@filter`, `@map`, `@sort`, `@slice`, `@find`, `@some`, `@every`, `@distinct`, `@reverse`, `@sum`, `@prod`, `@min`, `@max`, and `@reduce`.
- Simple forms such as `@sort(array)`, `@sum(array)`, `@prod(array)`, `@min(array)` and `@max(array)` cover direct scalar collections. Advanced per-item forms use the canonical arrow grammar `binding : collection => expression`; the earlier comma-shaped prototype is intentionally rejected before release.
- Tuple bindings such as `@sum((a,b,c) : triples => a + b + c)` positionally unpack array elements and require exact arity. Binding names are ordinary local names, not inferred object-member names.
- `@reduce(item : items & acc = initial => expression)` is the general pure fold. The initial accumulator is evaluated once; each iteration exposes immutable item/accumulator bindings and carries the pure expression result forward. Empty reduction returns the initial value.
- Predicate/mapping/key/aggregation forms reuse the same pure expression evaluator as `$[expression]` and `@if(expression)`.
- Collection operations can consume nested collection operations and remain typed until rendered; `@for` and `@join` consume these values directly. Direct rendering serializes arrays/objects as JSON, making the operations useful in generated JavaScript/JSON as well as HTML.
- `@slice(array, pos, length)` is zero-based and requires non-negative integer position/length. `@find` returns the first match or `null`; `@some`/`@every` short-circuit, with `@every` true for an empty collection. `@distinct` preserves first-occurrence order and `@reverse` returns a reversed copy. `@sum`/`@prod` are numeric; `@min`/`@max` accept homogeneous numbers or strings and reject empty collections.
- The collection surface intentionally has a functional-programming flavour—immutable values, pure transforms, composition and folds—without adding assignment statements, collection mutation, side-effecting callbacks, user-defined functions or a general query/runtime language.
- Contract tests were written before implementation in `tests/collection_ops_smoke.sh`; the independent regression suite mirrors this black-box contract.


## v4.0.4 diagnostic rendering follow-up (2026-08-20)

- Real Aeye/Nift website dogfooding exposed a source-diagnostic presentation bug: parser byte columns were correct, but a template line containing leading tabs could make the single `^` marker appear visually under unrelated HTML text because terminals expand tabs to display columns.
- `ProjectInfo::print_build_error()` now expands tabs in source excerpts before rendering and computes the marker position from display width rather than raw bytes. The diagnostic location (`file:line:column`) retains the source column while the visual marker tracks terminal columns.
- `Parser::fail()` now retains a bounded source span for errors that begin at Nift directives/calls or `$[...]` expressions. Diagnostics underline that span with `^~~~...`, making the offending construct visually unambiguous rather than pointing at one character only.
- TTY diagnostics now use a small Nift-aware lexer rather than `@path`-shaped special handling. The complete current `@function` surface is colourized in both diagnostic messages and source excerpts: `@content`, `@pathtopage`, collection helpers (`@filter`, `@map`, `@sort`, `@slice`, `@find`, `@some`, `@every`, `@distinct`, `@reverse`, `@sum`, `@prod`, `@min`, `@max`, `@reduce`), presentation/helpers (`@substr`, `@join`), filesystem/data functions (`@input`, `@path`, `@pathtofile`, `@getenv`, `@ent`, `@json`, `@dep`) and control/pagination tokens (`@if`, `@for`, `@item`, `@paginate`). `$[...]` expressions and Nift quoted values are also coloured; the offending span remains visually dominant. Redirected stderr remains plain and ANSI-free.
- The lexer uses an explicit current-function registry so ordinary at-sign syntax such as CSS `@media` and email-like text are not falsely coloured as Nift. HTML attribute quotes containing a Nift call no longer swallow the embedded directive: `href="@path('docs')"` highlights `@path` and its Nift argument independently.
- Maintained source-tree gates: `make test-console` covers display-width/tab expansion, every current `@function`, `$[...]`, quoted values, false-positive rejection for CSS/ordinary at-sign text, and explicit colour rendering; `make test-diagnostics` creates a real initialized project with a two-tab-indented invalid `@path` and verifies caret/underline alignment. Existing path-security, parser-content, requirements and control-flow smoke tests remain green.
- The independent `nift-regression-suite` now carries `contract/diagnostics_smoke.sh` for the black-box alignment/diagnostic contract; ANSI colouring stays implementation-level because redirected contract logs must not contain escape sequences.


### Init-target CI version invariant

The cross-platform init-target smoke test must not hard-code the last published Nift release version. Development `main` advances immediately after a release, so a release-number assertion becomes stale by design.

`scripts/init_targets_cross_platform.py` now reads `nift --version` from the binary under test and requires generated platform metadata (currently the Amplify deploy manifest's `framework.version`) to match that binary version. Release/tag workflows may separately assert that the binary version matches the release tag.
## v4.0.4 ternary string-literal regression follow-up (2026-08-20)

- Real OpenCode/DeepSeek website dogfooding exposed a lazy-ternary rendering defect: a selected quoted string branch such as `$[active ? ' active' : '']` was reparsed purely as Nift source and emitted its quote delimiters into HTML attributes.
- Quoted scalar string branches now render their decoded scalar value (without source delimiters). Non-literal selected branches are still parsed lazily as Nift source, preserving selected `@input(...)`/other directive behavior and keeping unselected dependency/requirement side effects inert.
- `tests/control_flow_smoke.sh` and the independent `nift-regression-suite/contract/control_flow_smoke.sh` protect full/shorthand true/false selection, single/double quotes, empty strings, escaped quotes, nested ternaries, inline attribute use, quoted text that resembles a directive, selected directives and unselected dependency side effects. Adjacent direct `$[...]`, `@if`, parameter-interpolation and collection-expression paths already use the scalar evaluator and were rerun as regression constraints.

## Battle Hardening campaign II — BH1 guarantee registry (2026-08-21)

The post-v4.0.4 hardening campaign now attacks **guarantee durability** rather than restarting generic hardening from zero. The provisional campaign contract and BH1–BH10 queue live in `docs/handover/BATTLE-HARDENING-2.md`.

BH1 adds the small machine-checked `docs/guarantees/registry.json` plus `scripts/check_guarantee_registry.py`. The registry maps significant guarantees/public reliability claims to evidence class, enforcement, platform scope, limitations and test-of-test status; existing guards without a demonstrated campaign red-run are marked `UNPROVEN` rather than treated as invalid. Known Battle Tested count, `ai-context.txt`, memory-SKIP and CI-enforcement discrepancies are seeded explicitly instead of being hidden by the inventory.

ChatGPT owns the BH1 implementation; DeepSeek owns independent review and reviewer-authored liveness proof. Until that review lands, the registry checker itself remains `PENDING_REVIEWER` and BH1 is not complete. Use `make test-guarantee-registry` for the repository-local structural check or `make bh1-guarantee-registry` when the sibling website/regression repositories are available.

## Nift v4.1 template-language campaign

The active v4.1 language campaign is specified and tracked in `docs/handover/V4.1-TEMPLATE-LANGUAGE.md`. Keep that ledger current at every checkpoint; do not silently change its frozen semantics during implementation.

## Independent v4.1 certification review (2026-09-15)

An independent review + adversarial certification campaign was run against the v4.1 implementation (review first, adversarial testing second, repair third, then rerun from scratch). The campaign treated the implementation as a candidate to challenge rather than something to approve. It found and fixed seven genuine v4.1 language defects (mutation-suppression scoping, conditional `@return`, `@for` loop-binding shadowing, undefined-callable errors, structured-binding array indexing, structured-literal callable/`validate()` arguments, and unbounded callable recursion), plus two historical JSON/minifier regressions introduced by the Jsonic++ v1.0.0 and Minify++ v1.1.3 imports (duplicate-key strictness and JS trailing-semicolon elision).

All fixes are committed in small reviewable commits on `main` and protected by `tests/v41_certification_adversarial.sh` and `v41_duplicate_key_smoke.sh` (mirrored in the independent regression suite). The complete native wall, the 32-module independent regression suite, ASan/UBSan/Valgrind walls, a 1300+ case v4.1 fuzz sweep, scenario 11, website dogfooding and the v4.1-vs-v4.0.13 performance comparison all pass; existing-template workloads show no material performance regression. The vendored Jsonic++ v1.0.0 and Minify++ v1.1.3 trees are verified byte-identical to their release tags by a release-tag-based synchronization check (the check compares against the sibling release tag for the declared vendored version, not sibling HEAD, so it stays green when the siblings advance to development heads). See `docs/handover/V4.1-TEMPLATE-LANGUAGE.md` (CP25) and `docs/evidence/v41-independent-certification.md` for the full record.

## Final v4.8 pre-freeze tranche

CP-F is CLOSED at `b11e48b44607bc96898a45c42e66b7a737af2630`: all applicable
hosted walls and pinned external NRS 93/PRS 12 passed. See
`docs/evidence/v48-cp-f-final.md` for scope and costs.

The final approved tranche adds shared migration/rewrite/redesign init machinery,
experimental distinct rewrite/redesign contracts, islands and performance gates,
and separate website pages with an October opinion/drift reconciliation. Keep
canonical workbooks in `tests/fixtures/` synchronized through
`scripts/gen_migration_content.py --check`; website mirrors are not authority.
After hosted closeout, the feature queue is CLOSED: stabilization and release
preparation follow; no further runtime-feature campaign is authorized here.
Release workflows, tags and release artifacts remain outside this tranche.

## v4.9 bounded performance campaign

The user accepted CP49-0/1/2 and authorized the bounded implementation campaign.
Six measured changes are retained: live numeric identity/index selectors, cached
exact glob ordering keys, owned map/filter moves, one JSON timer preflight, and
ordered group construction indexing. Parameter-scope reserve was rejected and
reverted. Broader typed dispatch, callable hoisting, root/path and loop redesign
remain deferred. See [campaign evidence](docs/evidence/cp49-campaign/report.md).
Version remains 4.9.0 and C ABI 1.3. Frozen `20261008-v480`, official workloads,
release identities and vendored Jsonic++ remain unchanged. No official rerun,
release, provisioning or architecture redesign is authorized by this campaign.
The first tranche is accepted and its local and hosted certification is green.
The user reopened local investigation as CP49-23 through CP49-50; see
[second-tranche evidence](docs/evidence/cp49-wave2/report.md). The intervening
official handoff was canceled before any measurements; its two new nodes were
deleted and independently verified absent. Official reruns remain deferred
until after the v4.9 release unless the user changes that decision.

Second local CP49 tranche complete: runtime `3c0a5b22c24da50f749e1f385d84d52ce1a4543d` retains seven measured
call/aggregate/key/provenance improvements. Native/binding, strict GCC/Clang,
ASan/UBSan/LSan, NRS 93/93 and PRS 12/12 pass; ABI 1.3 and all frozen hashes
remain unchanged. See [the final report](docs/evidence/cp49-wave2/report.md).
Stop before frame/storage/dispatch architecture decisions. Official reruns remain
deferred until after v4.9 release; the accepted closeout is now pushed and hosted green.

CP49 wave 2 is CLOSED: all ten relevant non-release hosted workflows are green
at `02e3793ccc8d378ce63382b28cb12a69b5ce683d` (runtime `3c0a5b2`).
[CP49-51–57 identity-sort investigation](docs/evidence/cp49-identity/report.md)
is complete with no production changes. Per-element factory/capture/frame and
retained-instance teardown dominate; the identity body is already prepared.
Global hoisting and syntax-only selective capture violate tested contracts.
Recommendation: a narrowly bounded insertion-cost follow-up, with key storage
measured separately; stop for review before plan/capture/lifetime architecture.

## v4.9 release freeze — 2026-10-09

The user accepted the CP49-51–57 investigation and explicitly declined a third
bounded performance tranche. FEATURE FREEZE is ACTIVE; the PERFORMANCE CAMPAIGN
is CLOSED. Capture insertion, owned sort keys, callable plan/instance or capture
redesign, frames/arenas, persistent slots/indexes, RuntimeValue/root-path/storage
redesign and VM/JIT are deferred until after v4.9. Only correctness/regression
fixes, release blockers, release documentation and packaging/process fixes are
authorized before release.

Investigation evidence `cc60913` was verified documentation-only and pushed
normally with a clean synchronized tree. Runtime remains `3c0a5b2`; the ten
normal hosted walls passed at `02e3793`. Canonical reviewed notes are
[release-notes-4.9.0.md](docs/evidence/release-4.9.0/release-notes-4.9.0.md).
Repeat exact-candidate local/hosted release readiness, then run only the
non-publishing Release artifacts workflow dispatch with version 4.9.0 and inspect
the actual four archives/checksums. STOP before tag/publication/Chocolatey.
Official post-v4.9 benchmarks remain deferred; frozen `20261008-v480` and Labs
remain untouched.


## Round 7–8 continuation (local session)

- Committed checkpoint remains `7685a015` plus uncommitted Round 7–8 changes in `dev` (TaskModel.cpp split, dependency modes, manifests/file hash cache, lockfile slices, stable splitTests, adapters, graph HTML, distributed hardening, Makefile strip + Linux executable trim).
- Tests: v4.26 608, v4.25 718, cross-platform 95, commands/config/version/jsonic pass.
- Reports updated: `docs/evidence/release-4.26.0/V426_ROUNDS_7_14_REPORT.md`, engineering/website reports, ReleaseNotes, docs/TASKS.md. Final evidence logs and `website_rss_paired_r7_final.json` / `website_regression_1000_r7.json` are in `docs/evidence/release-4.26.0/`.
- Blockers: no Linode token; no Windows/macOS/FreeBSD/ARM/32-bit runners; watch-persistent services, JUnit aggregation, hosted/cross-platform certification remain future work.


## Continuation 2 (Linode access + website/distributed hardening)

- Commits: `cf284e48` (rounds 7-8 checkpoint), `28214a60` (resource scheduling, coordinator persistence, Linux inotify watch, remote pack batching, task code-size/GC optimisation). Linode credentials loaded from `/home/nick/.bashrc`; never printed/committed.
- Four dedicated Linodes provisioned and **left running** for continuation: 115396770 (`nift-v426-r8-a`, 172.232.172.8), 115396774 (`b`, 172.238.33.10), 115396777 (`c`, 172.239.171.235), 115396781 (`d`, 172.238.35.233); all g6-dedicated-4 us-sea, tag `nift-v426-r8`.
- Dedicated Linode 1000-page website: output equal; full 113.98 vs 113.98 ms; targeted 15.64 vs 15.62; single edit 31.77 vs 31.78; noop ~15.5 vs 15.5 (40-pair); RSS mixed 8,624 vs 8,292 (+4.0%) / single regression 8,640 vs 8,976 (-3.7%) — final ≥30-pair RSS re-certification needed. Evidence `docs/evidence/release-4.26.0/website_regression_1000_linode_final.json`.
- Cross-machine distributed basic certification on a/c/d passed (lease renewal 2 s for 4 s tasks, output restore, worker source) `distributed_crossmachine_r8.json`; failure/restart/network/four-host tests still outstanding.
- Remote 20k tiny-file restore improved ~3.47 s -> ~2.79 s (chunk 10k + server buffering); still ~4× synthetic regeneration.
- Local task graph 50k listing 477 ms, dry-run 197 ms (targets <500/<250 met); 100k listing ~1.04 s; 500k listing ~4.92 s.
- Reports: `docs/evidence/release-4.26.0/V426_CONTINUATION_2.md`. Remaining: CERN route-context/HTML publication optimisations, broader lockfile/workspace/pruning/adapter/test-aggregation/watch-service/cross-platform/competitive/full certification work.


## Continuation 3 (CERN core optimisation + website regression update)

- Removed Linux executable-mapping trimming (`src/nift.cpp`); task code-size pragmas + GC retained, TaskModel parser -O2; executable text ~10.7 MB (v4.25 10.63 MB).
- Implemented JSON slow-string bulk copy/escape decode and fresh-output `write_direct_file` POSIX open/write/fchmod fast path + skip stale scans for newly created dirs + direct mkdir fast path.
- Actual CERN prepared-record fixture (31,494 record pages, ~700 MB): output SHA-256 identical to v4.25; local full publication candidate 6.19 s vs baseline 6.42 s (disk-noise range documented).
- Dedicated Linode 1000-page final candidate: full 113.96 vs 113.93 ms (CI 0.03%), targeted 15.64 vs 15.62 (CI 0.18%), single edit 31.72 vs 31.77 (CI 0.56%), noop raw 31.69 vs 31.67 (paired CI noisy/inconclusive), output identical, 16-pair RSS 8,714 vs 8,516 KiB (+2.33%).
- Tests: v4.26 608, v4.25 718, cross-platform 95, JSON/commands/config/version pass.
- Evidence: `docs/evidence/release-4.26.0/website_regression_1000_linode_candidate.json`, `V426_CERN_AND_REGRESSION_UPDATE.md`.
- Linodes `nift-v426-r8` a-d left running for further certification; no credentials committed.

## v4.26 completion continuation (final Linux-hosted campaign)

Implemented and committed completion features on `v4.26-infrastructure` on top of `81c2f604`: targeted filesystem fault tests and fixes (short/EINTR/ENOSPC/close errors, atomic write preservation, stale cached directory safety with read fast path), JSON adversarial coverage and move-conversion for inject values, full CERN 31,671-route reproduction and Linode certification (0 verification issues; byte-identical output; consistently faster than rebuilt v4.25; warm ~10 s on 4-vCPU Linode, local ~3.4 s), dedicated-host website 30/60-block wall/CPU/RSS certification (output equal; median CI <=3%; RSS +5–9% caveat), lockfile slices for npm/pnpm/Yarn/Bun/Cargo/Python/Go/.NET/Maven/Gradle, script adapters with cache, source-level boundaries, pnpm pruning and real npm prune/ci/build, distributed source distribution/isolated workspaces/capabilities/named resources/priority/critical path/restart/retry/idempotent completion, genuine multi-machine Linode scaling 7.17/5.10/4.20 s with 1/2/3 workers plus killed-worker and coordinator-restart recovery, persistent HTTP connection pooling with proxy proof and cross-machine 20k remote restore (7.29 s), JUnit/JSON test aggregation with failure attribution and duration-aware balanced sharding, CTest/GoogleTest/.NET discovery, retries, watch-persistent services/restart policies/dynamic inotify/polling/watch limits, heap-based scheduler fix (10k unchanged 18 s -> 0.52 s), and competitive benchmarks against pinned Make/Ninja/Just/Turborepo/Nx.

Verification: v4.26 task runner **890 checks**, v4.25 **718**, portable **95**, filesystem fault suite pass, JSON adversarial pass, commands/config/version guard pass. Evidence in `docs/evidence/release-4.26.0/` including `V426_COMPLETION_REPORT.md`, `V425_ARTIFACT_DISCREPANCY.md`, `website_cert_linode_final.json`, `verify-linode-final.json`, `dist_multi_results.json`, `remote_cross_machine.json`, `task_scaling_v426.json`, `competitive_*`.

Remaining external blockers: Windows/macOS/FreeBSD/ARM/32-bit build/native certification unavailable in this environment; independent external reviews not available; website RSS +5–9% and tiny-process startup overhead from code growth remain improvement items; CERN Linode <8 s stretch not reached (warm ~9.7–10.2 s). Windows persistent services remain explicit unsupported diagnostic. All v4.26-owned Linodes are deleted after evidence collection.


## v4.26 cache namespace audit and corrected candidate

During final certification of `e4eb1b8c`, a namespace-isolation defect was
confirmed in automatic cache-pruning accounting: the single
`v1/cache-dirty` / `v1/auto-prune-state` pair let one namespace's clean
maintenance clear another namespace's pending dirty state when limits matched,
allowing a namespace to remain over budget. The corrected implementation uses
namespace-specific dirty markers and versioned state files, conservative
fallback for legacy/corrupt/outdated state, global invalidation for
all-namespace prune/clean, atomic state updates under the existing maintenance
lock, and pre-publication dirty marking. Permanent regression coverage is in
`tests/v426_scalability.py`. The preceding certification campaign on
`e4eb1b8c` was cancelled; each executable-changing fix requires fresh
exact-binary website evidence. Round 20 website evidence is bound to the earlier
`638553cb`/`cb2e2755...` executable and is not reused for later candidates.
The supplementary local scaling and maintenance records are preserved under
`release-r20/reconciliation/` and `release-r22/reconciliation/`. Subsequent
adversarial review fixes (coordinator torn-tail journal recovery, worker unsafe
cwd termination, watch polling/new-directory detection, checkpoint/lease
durability fail-safe) require fresh final-candidate evidence and recertification.
Persistent HTTPS pooling/matched HTTP-HTTPS benchmarking, shared parsed
lockfiles/dependency-closure memoisation, overlapping fingerprint-set memoisation,
million-file watch testing, larger distributed campaigns and broad real-world
runner comparisons remain explicitly deferred in the roadmap.


## Final adversarial durability/scalability hardening (corrected candidate)

The final campaign confirmed and fixed additional release-blocking defects:
coordinator persistence failures are fail-closed with a sequenced journal,
checkpoint watermark, atomic replacement and explicit fail-safe; platform
matching uses registered worker platforms; native distributed/remote HTTP
clients distinguish 2xx, terminal errors and retryable failures; workers enforce
envMode and timeout contracts and discard lease-lost results; watch mode no
longer loses changes arriving during execution and avoids idle whole-tree
rescans; workspace boundary/task dependency resolution use indexes; remote pack
downloads stream chunks; coordinator pending scheduling and lease maintenance
avoid whole-table scans. Shared input fingerprinting uses shared snapshots,
large-set digests and a bounded exclusion-aware pattern cache.

All changes are covered by `tests/v426_scalability.py`,
`tests/v426_adversarial.py` and the existing suites. Benchmark evidence,
negative controls, randomized coordinator differential results and remaining
limitations are in `/home/nick/Repositories/nift/v426-work/release-r20/reconciliation/`
and will be consolidated in final release evidence. Future campaign proposals
(persistent daemon, hermetic execution, continuous self-improvement) remain in
`docs/handover/ROADMAP.md` and are not part of v4.26.


## R24 pre-certification hardening

Exclusive OS ownership locks prevent multiple coordinators sharing a storage
directory from losing acknowledged jobs; lease expiry is calculated inside the
critical section (verified with stale contention timestamps); watch mode
registers the root, external input roots and symlink target directories so
external/root-level/new-directory changes are noticed without unrelated events;
and all invocation cache identities use length-prefixed components. Permanent
coverage is in `tests/v426_adversarial.py` (11 guards) and
`tests/v426_scalability.py` (6 guards); correctness counts are v4.26 890,
v4.25 718, cross-platform 95. Remaining scale limitations and honest benchmark
methodology (watch benchmark measures startup/initial execution) are recorded
in external release evidence and the roadmap.


## R24 lease/ownership/watch hardening

Added exclusive interprocess coordinator ownership locking, injectable-clock
lease timing with sufficient-remaining-lifetime checks and durable requeue on
slow persistence, elapsed-time bounded deferred checkpoints, root/external/
symlink-target watch registration, and length-prefixed cache identities.
Adversarial guards are now 12 groups; randomized coordinator differential tests
passed 20 seeds x 3,000 operations with deterministic injected time.


## R24 final clock and heartbeat verification

Separate injectable wall/monotonic clocks drive lease/recovery timestamps and
monotonic checkpoint scheduling/backoff respectively. Sustained heartbeat-only
tests confirm bounded journal growth, checkpoint completion through multiple
cycles, rejection of expired lease renewals, and recovery from injected
checkpoint failures without per-heartbeat retry storms. Randomised differential
testing passed 20 seeds x 3,000 ops plus two 10,000-op seeds with deterministic
clock injection. Adversarial guards now total 13.


## R25 performance hardening

Coordinator eligibility-group priority heaps avoid O(n log n) rescanning of
ineligible jobs per poll. Single-positive-pattern input scans avoid redundant
pattern-map copies, reducing large-input/watch peak memory. Independent
wall/monotonic clock differential tests pass 20 x 3,000 operations plus 10,000-op
runs; adversarial guards remain 13/13.


## R26.1 final performance closure and certification hardening

R26.1 (on top of R26 candidate `fee56f76`) closes the remaining coordinator,
watch and task-state investigations without changing website generation
semantics. Coordinator eligibility queues now cache per-worker feasible group
sets, avoid candidate-list sorting and repeated eligibility-key reconstruction,
bound stale top-heap growth, remove the unused seen-group set, and initialize
journal event accounting from replay after restart. Checkpoint snapshots are
captured under the state lock but serialized one record at a time and written/
fsynced outside the lock; journal compaction retains sequence numbers newer
than the snapshot, so commits landing during snapshot I/O are preserved.
HTTP handler responses (including multi-megabyte job/worker JSON) are encoded
and written outside coordinator critical sections and client disconnects are
handled without traceback noise.

Task-state JSON construction was O(n²) because `json::Document::operator[]`
scans object vectors linearly; `write_task_state` now reserves and appends/
moves entries directly (O(n)), reducing a fresh 100k-input task run locally from
about 31.9 s to about 2.8 s and watch startup from about 34.4 s to roughly 3.2 s.
Shared-input exclusion checks skip the post-scan erase pass when no exclusions
exist and cached pattern merges use hinted insertion. Watch inotify registration
watches every `.nift` metadata directory (including nested workspace
`project.json`) without recursing into internal `.nift/tasks` state, preventing
self-generated rescan storms while preserving configuration detection.

Correctness: v4.26 task runner 890/890, v4.25 718/718, portable 95/95,
scalability 10/10, adversarial 15/15, manifest/filesystem/JSON/schema/warnings
gates pass; randomized coordinator differential campaign 80,000 operations over
22 seeds all pass. Two independent reviews (correctness/security and
performance/release integrity) were completed; their blocking findings
(nested `.nift` metadata watch, evidence/candidate binding, stale documentation,
website recertification requirement) were resolved in the frozen candidate and
external evidence. Remaining limitations: watch polling fallback (and locally
inotify-exhausted environments) still rescans at the configured interval; the
100k-file settled change latency and 92% idle CPU measured in that fallback are
documented rather than claimed solved; shared-fingerprint aspirational targets
(90% overlap and 100k/10k tasks <3 s on hosted hardware) remain unmet although
local and Linode measurements improved; checkpoint full-state serialization and
journal-compaction fsync still scale with retained coordinator jobs; broad
real-world runner comparisons and daemon/sandboxing/RSI work remain post-v4.26
roadmap items.
