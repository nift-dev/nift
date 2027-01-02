# Nift release notes

## v4.26.0 — shared engineering infrastructure, workspaces and remote caching (development candidate)

Nift v4.26.0 extends the v4.25 task runner into shared engineering infrastructure for teams, polyglot monorepos, CI and concurrent coding agents while preserving website generation correctness and performance, Runtime 2.0 and backwards compatibility. Exact-candidate release certification evidence is maintained separately in the `v4.26-evidence` evidence branch and campaign evidence workspace; historical Round-15 evidence is retained under `docs/evidence/release-4.26.0/superseded-round15/`.

- Input and output exclusions (`!pattern`) with precedence, pruning, legacy-compatible keys and safe ownership boundaries.
- Reusable `inputSets`/`outputSets` with composition, cycle/unknown detection and validation.
- Explicit `externalInputs` with `${ENV}` resolution, logical portable identity, env inputs, allowMissing, shared directory/file fingerprints and invalidation on additions/deletions/renames/content/mode changes.
- Named reusable `toolchains`, persistent probe caching with explicitly declared project/external/env dependencies, failed-probe safety and single-flight deduplication of equivalent probes.
- `dependsOnContent` output-content dependency fingerprints (v2: paths, contents, types, permissions, symlink identities) distinct from legacy `dependsOn` identity-plus-output semantics.
- Language-independent workspace discovery (`workspace.projects` globs), project-local `.nift/project.json` overrides/dependencies, reusable task templates, `^task` corresponding-task dependencies, project filters (`--project`, `--projects`, `--all-projects`), overlap checks and an initial JavaScript metadata/package-script adapter.
- Native affected-task selection (`--affected`, `--base`, `--head`, `--staged`, `--unstaged`, `--changed-files`) with git rename/deletion/untracked handling, task-level input matching, dependant expansion, conservative fallbacks and machine-readable `nift tasks --affected --json`.
- Automatic opt-in Git worktree cache sharing (`task-cache-worktrees`) using Git common-dir discovery with explicit-override precedence and concurrent single-execution coordination.
- Native remote caching (HTTP protocol v1, namespace isolation, credential redaction, TLS via curl certificate verification, read/write policies, retries/timeouts, strict mode, conflict detection, HMAC-SHA256 manifest signing, corruption detection/repair, object dedupe/existence memoization, remote stats) plus the dependency-free self-hosted reference service `tools/remote_cache_server.py`.
- Independent cache policies via `--cache=BACKEND:MODE` (`local`, `project`, `shared`, `remote`; `off`/`ro`/`wo`/`rw`) preserving `--no-cache`/`--force` behaviour.
- Named capacity-constrained resources and exclusive resource scheduling with upfront capacity validation.
- Structured phase profiling (`--profile`), Chrome Trace-compatible export (`--trace`), JSON `schema_version: 2`, per-task timings/transfer counters, per-run remote stats and cumulative `cache status` diagnostics.
- Performance work: O(n) manifest overlap validation, parallel bounded artifact restoration (4 workers default), selective verification/repair of outputs, Linux copy-on-write clone restoration, shared input/external fingerprints within invocations, single-flight toolchain probes and persistent declared probes.
- Cache schema/key compatibility: v4.25 entries remain reusable in v4.26 and vice versa for legacy configurations; no destructive migration.
- Website generation isolation and performance gates: ordinary `nift build` is unaffected by task/workspace/remote configuration and makes no network connections; paired v4.25/v4.26 regression evidence is preserved in the campaign evidence directory.
- Test coverage: `tests/v426_task_runner.py` (**870 checks** across all new areas, adversarial remote/signing/TLS/conflict/corruption controls, distributed security/lease renewal, observed/audit/strict dependency modes, lockfile slices, adapters, HTML graph export, 16-worktree concurrency, resources, profiling, restore optimization, legacy cache compatibility and website isolation) registered as `make test-v426-task-runner`; existing v4.25 suite (718 POSIX + 95 portable checks) remains passing.

Round 2–6 additions (same v4.26 development candidate): namespace-scoped remote cache and coordinator credentials with server-side signature verification, packed/batched remote object upload and download with existence queries, dependency-aware foreground watch mode, persistent managed services with readiness/timeout/process-tree cleanup, strict/passthrough/secret environment policies, `nift projects`/`graph`/`explain` querying, project tags/visibility/boundary rules, polyglot adapters (JS/Rust/Python/Go/CMake/.NET/Maven/Gradle/sbt/Sphinx/MkDocs/Doxygen), dynamic task expansion/test splitting, dependency-closed workspace pruning, Linux filesystem dependency auditing/inference, self-hosted lease-based distributed execution with a reference coordinator and native worker, and an optional read-only-by-default MCP stdio server.

Round 7–8 additions: `dependencyMode` (`declared`/`audit`/`strict`/`observed`) with persisted observation contracts and fail-closed auditing, persistent ctime-aware file-hash cache, reusable external fingerprint manifests (`manifest`/`manifestTrust` + `nift external-manifest`), package-lock v3 slice fingerprints (`lockfileInputs`), stable expanded task ids (`task#slug`/collision hash), `expand.fromJson`, framework-aware `splitTests`, JS lockfile/workspace-aware pruning, Make/Ninja/Nift website and declarative custom adapters (`.nift/adapters/*.json`), `nift graph --html=FILE`, specific changed-input diagnostics, and distributed worker hardening (project-scoped tokens, token-bound worker ids, lease heartbeats/renewal, stale/duplicate completion rejection, secret-dependent tasks forced local, `distributed: false` opt-out). Large-object JSON duplicate-key rejection is O(1) without penalising small-object parsing; release builds strip the CLI executable on GNU builds and trim speculative executable page mappings on Linux after trace initialization; Round-15 paired 1000-page RSS evidence measured +2.8% over v4.25, superseded by Round-16 cold-code size reduction which restores website RSS to v4.25 parity while keeping CLI/task/JSON hot paths at full optimisation (exact-artifact dedicated-host evidence maintained separately).

R26.1 completion hardening: coordinator eligibility queues now use cached per-worker feasible group sets and bounded group-top indexing for heterogeneous 100k-job scheduling, checkpoint snapshots are streamed outside the coordinator state lock with sequence-retaining journal compaction, HTTP responses are encoded/written outside critical sections, task-state JSON construction is O(n) instead of O(n²), shared-input exclusion/hinted merge fast paths reduce scan copies, and watch inotify registration covers nested workspace metadata while ignoring internal task-state churn. Correctness adds coordinator concurrent-polling, slow-consumer, deferred-checkpoint, sustained-heartbeat and nested-workspace-watch guards (v4.26 890 checks, scalability 10 guards, adversarial 15 guards, 80,000-op randomized differential pass). Remaining watch polling-fallback idle cost, shared-fingerprint aspirational targets and full-state checkpoint cost are documented limitations, not v4.26 regressions.

Completion extensions add broader lockfile slicing (pnpm/Yarn/Bun/Cargo/Python/Go/.NET/Maven/Gradle), script adapters with content-hash caching, source-level boundary checks, distributed source archives and isolated per-job workspaces, worker capabilities/named resources/priority/critical-path scheduling, persistent HTTP connection pooling for HTTP remote caches, automatic CTest/GoogleTest/.NET test discovery, JUnit/JSON test aggregation with failure attribution, balanced duration-aware `--shard`, persistent services across watch cycles with restart policies, dynamic Linux inotify reconciliation, and duration-aware task scheduling. Targeted filesystem write/close fault tests, stale-directory read/stat correctness tests, process posix_spawn/fork contract tests and adversarial JSON parser tests were added. See [docs/TASKS.md](docs/TASKS.md).


## v4.25.0 — dependency-aware task runner, content-addressed caching and agentic workflows

Nift v4.25.0 expands Nift beyond website generation while preserving the
website generator's existing semantics, fast paths, incremental metadata,
cancellation/recovery and cross-platform behaviour. It adds a declarative,
dependency-aware and cache-aware task runner built on the existing `.nift/config.json`
task declarations and native scripting runtime:

- Structured task definitions (command or native script, dependencies, declared
  inputs and outputs, working directory, arguments, environment, toolchain
  fingerprints, portability and resource estimates) while preserving legacy
  command-string tasks and argument forwarding.
- Validated dependency graphs with cycle/unknown-task diagnostics, parallel
  scheduling, worker limits, fail-fast/keep-going, multiple roots and CPU/memory
  budgeting estimates.
- Deterministic local content-addressed result caching with verified SHA-256
  artifact objects and manifests, atomic publication/restoration, executable
  mode preservation, symlink/directory/empty-directory restoration, stale-output
  removal, outputless task caching, corruption detection/fallback and opt-in
  cache policy.
- Shared caches across Git worktrees with repository/root-derived namespace
  isolation, explicit cross-project namespaces, per-key in-flight deduplication,
  failure propagation, stale-lock recovery and maintenance coordination for
  `cache status`, `verify`, `prune` and `clean`.
- Parameterised tasks, structured JSON reports, `--dry-run`, `--explain`,
  `nift tasks --graph`, task-only projects (`nift init --tasks`) and
  cache/log-retention policy controls.
- Comprehensive POSIX task-runner integration, adversarial manifest/cache,
  multi-process/worktree, cancellation and scheduler regression coverage
  registered as `make test-v425-task-runner`.

Remote/distributed caching, OS-enforced resource limits, task watch mode and
critical-path scheduling are intentionally deferred. Ordinary website builds
do not initialise task scheduling/cache infrastructure, inspect task caches or
perform task-related filesystem work. See [docs/TASKS.md](docs/TASKS.md) and the
[v4.25.0 release notes](docs/evidence/release-4.25.0/release-notes-4.25.0.md).

## v4.24.0 — portability, targeted-scaling and safe-cancellation maintenance release

Nift v4.24.0 is a focused portability, reliability and scaling maintenance
release. It fixes
compilation on 32-bit architectures by making the Runtime 2.0 result-size limit
architecture-aware (`2^62` bytes on 64-bit, `2^30` on 32-bit), corrects a
related width-dependent shift in the heap-destruction resume state discovered
during the portability audit, and fixes a v4.23 targeted-build performance
regression in which refreshing the authoritative-fast sidecar materialised the
full consolidated page-cache by-name index. Targeted builds stay on the partial
tracked path again while v4.23's global incremental and tracking improvements
are retained. It also fixes a v4.23 full-build memory regression (removing unconditional
per-source status retention in modified/hash builds, keeping unique page bodies
in a per-page buffer instead of the build-wide source cache, avoiding full
page-cache scans when no per-page metadata files exist, and releasing worker
read caches before metadata consolidation), and adds safe Ctrl-C/SIGINT/SIGTERM
build cancellation: completed pages and metadata are preserved, unfinished pages
stay pending, the lock is released, and an ordinary `nift build` resumes
outstanding work; forced termination retains the conservative
`.unfinished`/`--repair` recovery. Permanent i386 compile/smoke,
targeted-architecture, memory-regression and cancellation/recovery CI guards
protect these changes. Public language, template, filesystem and
Runtime 2.0/VM default contracts are unchanged; the broad benchmark campaigns
are not reopened. See the
[v4.24.0 release notes](docs/evidence/release-4.24.0/release-notes-4.24.0.md).
Thanks to [@NuLL3rr0r](https://github.com/NuLL3rr0r) for reporting and fixing the
32-bit build issue ([#7](https://github.com/nift-dev/nift/pull/7)).

## v4.23.0 — Batch tracking scaling, VM configuration and mature hybrid

Nift v4.23.0 consolidates the experimental improvements from v4.22 and removes
batch-tracking scaling cliffs. Project-level `template-engine` configuration is
available (legacy remains the default), the metadata-filtered `hybrid` mode is
now standard with `hybrid-exp` as an alias, Smithsonian VM indentation is fixed,
and POSIX/FreeBSD whole-file reads are hardened. Public language, template,
filesystem, Runtime 2.0 default and C ABI contracts are unchanged. See the
[v4.23.0 release notes](docs/evidence/release-4.23.0/release-notes-4.23.0.md).


## v4.22.0 — Faster tracking, metadata validation and opt-in template VM

Nift v4.22.0 delivers large-project incremental and tracking improvements:
transactional indexed tracking mutations and `nift track --batch`, a V6
tracked cache with legacy V5 compatibility, source-validation and page-cache
witnesses, cheaper metadata hot paths, and an opt-in Runtime 2.0 bytecode
template renderer. The experimental `hybrid-exp` incremental mode is included
for evaluation and remains opt-in. Public language, template, filesystem and
C ABI contracts are unchanged; the legacy template renderer remains the
default. See the
[v4.22.0 release notes](docs/evidence/release-4.22.0/release-notes-4.22.0.md).

## v4.21.0 — Fast targeted builds for large projects

Nift v4.21.0 adds a lightweight indexed metadata fast path for targeted
modified, hash and hybrid builds on large projects: only requested pages are
materialised, a checksummed delta overlay records incremental results, and a
full source digest protects targeted reopen. Public language, template,
filesystem, Runtime 2.0 and C ABI contracts are unchanged. See the
[v4.21.0 release notes](docs/evidence/release-4.21.0/release-notes-4.21.0.md).

## v4.20.0 — Corrective release: directory-cache correctness and portability

Nift v4.20.0 is a corrective and stabilisation release incorporating fixes
identified after the v4.19.0 release: directory file-descriptor cache
validation for removed, recreated, renamed or replaced parent directories;
safe fallback when cached filesystem operations fail; the portable C++17
shared-ownership check replacing deprecated `std::shared_ptr::unique()`; and
the CP03 syscall-budget evidence update for the two intentional directory
scans. It inherits all v4.19 large-scale metadata and memory improvements.
There are no new language features or performance optimisations. See the
[v4.20.0 release notes](docs/evidence/release-4.20.0/release-notes-4.20.0.md).
## v4.19.0 — Consolidated incremental metadata, lower memory and hook safety

Nift v4.19.0 replaces per-page metadata files on large modified-mode projects
with an atomically published authoritative page-cache, reduces large-build and
incremental memory, and hardens metadata conversion, corruption recovery and
optional-content/hook race handling. See the
[v4.19.0 release notes](docs/evidence/release-4.19.0/release-notes-4.19.0.md).

## v4.16.0 — Large-scale website generation performance recovery

Nift v4.16.0 eliminates a longstanding quadratic hierarchy-fingerprint
recomputation from incremental builds and status checks, speeds up ordinary
incremental and full website generation, and makes large-site workflows
practical through 500,000 pages. See the
[v4.16.0 release notes](docs/evidence/release-4.16.0/release-notes-4.16.0.md).

## v4.15.0 — Performance recovery

Nift v4.15.0 recovers the principal performance and memory regressions
identified after v4.14.0 while preserving the Runtime 2.0 compatibility and
cross-platform contracts. See the
[v4.15.0 release notes](docs/evidence/release-4.15.0/release-notes-4.15.0.md).

## v4.14.0 — Compatibility repairs and developer experience

Nift v4.14.0 completes the Runtime 2.0 compatibility repair programme, adds
conventional script function declarations and general-purpose named project
tasks, and is certified on Linux, macOS, Windows and FreeBSD 14.5. See the
[v4.14.0 release notes](docs/evidence/release-4.14.0/release-notes-4.14.0.md).

## v4.13.0 — Runtime 2.0

Runtime 2.0 is the headline feature of Nift v4.13.0. See the
[v4.13.0 release notes](docs/evidence/release-4.13.0/release-notes-4.13.0.md).

## v4.12.0 — historical release

Nift v4.12 completes the transparent prepared-execution filesystem pipeline and
adds a Linux metadata fast path. Eligible filesystem traversal and build
workloads run faster with existing source code unchanged, on every platform.
C ABI remains **1.3**.

## Prepared filesystem pipeline (P4)

- Eligible filesystem traversal pipelines are now evaluated through a prepared
  entry pipeline: the walker is admitted once and the consumer executes against
  the prepared plan, dropping per-iteration parse and dispatch overhead.
- Real projects benefit automatically. Existing Nift source does not require
  modification, and public filesystem APIs are unchanged.
- Mechanisms remain transparent: when a program mutates selector or root
  bindings mid-run, the interpreter falls back to its normal path rather than
  using a stale prepared plan.

## Prepared execution improvements (P3C)

- Prepared numeric AST operator dispatch with canonical fallback reduces
  interpreter overhead for ordinary scripts.
- Restricted template loop bodies emit once with live value lookup.
- Representative measured walks/stats on the released fixtures are roughly
  2.5–3× faster than the pre-campaign baseline; per-workload results vary with
  fixture shape and are documented in the performance report.

## Linux metadata fast path

- On Linux, metadata acquisition now uses a single coherent `statx` snapshot
  (type and size together, following symlinks) instead of separate metadata
  calls, roughly halving metadata syscalls per file.
- Semantics are unchanged: each `stat` observes the current filesystem state,
  missing paths and permission failures classify as before, and on platforms or
  kernels without `statx` Nift uses its existing portable implementation, so
  behaviour does not vary by operating system.
- Measured on the released fixtures (walk 10k/100k, stat 10k/100k) the
  improvement over the previous pipelined build is roughly 6–9%; conditions and
  medians are in the benchmark report.

## Correctness and reliability

- Prepared and legacy iteration are protected against a use-after-free when the
  underlying collection shrinks during iteration: shrinking no longer invalidates
  the consumed iteration plan. Selector locations are preserved.
- Evaluated-operand expressions complete exactly once and readonly method
  entry/expression completion stays consistent.

## Compact sorting

- Single-selector `sort_by` uses compact Number keys, reducing build memory and
  instruction overhead for large ordinary sorts while preserving stable index
  order.

## Reliability and certification

- Native identity, sidecar and E3B certification now run against the ordinary
  native compilers and executables, including enforced Windows access-denial and
  readonly-oracle handling.
- Dependency status results are reused within dirty checks without duplicating
  path normalization, and returned subprocess results are exposed to integrity
  scans.
- Recursive captured callables share immutable lambda metadata across fresh
  instances.

## Experimental functionality cleanup

- The internal `__p4_oracle` debugging callable (scratch-only by design) was
  accidentally registered as a callable builtin. It is removed; Nift programs
  that reference it now report an undefined callable. No supported feature uses
  it.

## Compatibility

- Public filesystem APIs, fresh-observation semantics and project/root path
  authority are unchanged. The Linux optimisation carries portable fallbacks on
  other platforms.

## Deferred work

The following are **not** part of v4.12.0: generic prepared consumer lowering
(P5A), the `entries(path)` snapshot API (P5B2), and the native directory-FD
traversal backend. A historically published sorting benchmark does not
reproduce at its original magnitude on the current runtime; sorting performance
remains a separate future investigation.

## v4.11.0 — released 10 October 2026

Nift v4.11 improves incremental build correctness after targeted builds and
subprocess reliability across Linux, macOS and Windows. C ABI remains **1.3**.

## Incremental correctness

- Targeted builds no longer erase stale-state history for omitted consumers of
  shared dependencies. Hash and hybrid modes retain dependency snapshots per
  consumer, so rebuilding one page does not make another incorrectly appear fresh.
- Nift-native dependency reads snapshot the exact bytes consumed. Generated
  dependencies and targeted prerequisite closure retain their build ordering and
  invalidation behavior.
- Older v4.10 hash/hybrid metadata upgrades conservatively: affected consumers
  rebuild once to establish snapshots, then return to normal no-op behavior.
  Modified mode remains timestamp-based.

Inputs must remain stable while a consumer executes. Detectable changes to declared
inputs during opaque external builds reject certification; arbitrary external
change-and-restore (ABA) mutations during opaque reads are outside this contract.
FileValue reads require explicit dependency declarations to invalidate consumers.

## Process and shell hardening

- POSIX argument, environment and executable-search preparation occurs before
  `fork`, improving launch safety in multithreaded builds and scripts. Partial
  pipelines and job launches clean up started children and owned descriptors;
  capture setup failures remove temporary files. Close-on-exec protection and
  checked redirect setup prevent silent setup errors.
- Windows subprocess environment overrides use a child-specific Unicode block
  without changing the parent environment, including absent versus empty values.
  Explicit handle inheritance excludes unrelated inheritable handles.
- Failed redirects fail closed instead of silently using parent stdio. Shared
  stderr capture preserves pipeline output, including MSYS shell compatibility.
  Unicode executable, working-directory, environment and temporary capture paths
  have native regression coverage, with repeated partial-failure cleanup checks.

Windows interactive job control remains unsupported. Launch cleanup owns direct
children; it is not a universal descendant-process termination guarantee.

## Cross-platform reliability

Expanded native Linux/macOS/Windows process contracts, deterministic fault
injection and mutation guards protect the fixes. The independent Nift regression
suite passes **94/94 modules**, and the package regression suite passes **12/12**.
Incremental differential, migration, recovery and scaling guards protect the
per-consumer state model. These are scoped test results, not a formal safety proof.

## Trusted project code

Templates, scripts, packages, imports and hooks are trusted project code. Nift is
not a sandbox for hostile repositories. Filesystem/process controls restrict
selected Nift APIs; external commands and native FFI retain host capabilities.
Dependency hashes are change detectors, not cryptographic integrity checks.

No new official benchmark results, object-indexing architecture or Jsonic++
changes are included in this release.

## v4.10.0 (released 2026-10-10)

The accepted bounded performance campaign improves capture-heavy sort, traversal,
filesystem wrappers, large strings and FileValue ownership. Ordinary sort and tiny
save remain architecture targets; official benchmark series stay frozen.

Tracked items add `pre-build`, custom `build`, `post-build` and completion-order
`depends`. Canonical dotted sidecars are discovered; deprecated hyphenated pre/post
sidecars remain fallback with clear ambiguity diagnostics. Custom scripts replace
normal rendering, retain incremental dependency tracking, and must produce their
tracked output. Independent dependency branches run concurrently; existing
space-separated hooks keep their compatibility behavior.

`init --rewrite` and `init --redesign` can add missing transformation files inside
an existing project, preserving every existing file. Build Scripts documentation
and the documentation-link audit accompany these changes. C ABI remains **1.3**.

## v4.9.0 (released 2026-10-09)

Nift v4.9 is a performance and hardening release following v4.8.0. It reduces
shared scripting, collection, JSON-conversion and filesystem-ordering overhead
while preserving existing language behavior, callable identity, ownership and
original-source diagnostics. The C ABI remains **1.3**.

## Callback and collection performance

- Numeric identity callbacks use the canonical live binding directly when
  eligible. Bounded indexed selector plans also prepare supported array reads,
  such as `x => a[x]`, while resolving current bindings and copying results at
  each invocation. Unsupported shapes/types and failures retain compatibility
  evaluation and diagnostics.
- Numeric object-member selectors, such as `x => x.v` and supported arithmetic
  or comparisons on direct members, use bounded prepared plans. This improves
  aggregate sorting and grouping without introducing persistent member indexes
  or caching mutable runtime values. Missing members, structs, nonnumeric
  operands and unsupported shapes retain existing evaluation paths.
- Sort decoration moves private owned receiver snapshots after evaluating their
  keys, reserves known capacities and moves values into the result. Stable ties,
  multi-selector factory order, callback counts and source-array independence
  remain unchanged.
- Callback argument vectors are constructed directly, avoiding intermediate
  const initializer-list copies. Owned map/filter results also move into their
  output collections instead of being copied again. Aggregate parameters retain
  their existing binding/value semantics.
- Ordered `group_by` construction uses a temporary key-to-position index to
  avoid repeated scans of the growing output object. Insertion order, rendered
  key collisions and independent owned group values are preserved. The index
  adds bounded temporary memory; this is not an object-storage redesign.
- Prepared scalar map/set reads reuse their already-computed canonical key for
  special numeric handling instead of performing the same fingerprint work
  twice. Numeric equality, NaN handling and canonical compatibility fallbacks
  remain unchanged. The scalar indexes themselves were introduced in v4.8.

## Calls, JSON and filesystem work

- Ordinary bare value arguments avoid redundant argument-location parsing after
  live handle checks. Nested logical-location aliases retain canonical probing,
  and location scratch storage is created only when an actual location resolves.
- Named and native outcome dispatch transfers owned argument vectors when there
  is a sole consuming handler. Secondary-handler retries retain untouched
  arguments even if the primary consumes its copy and returns Unsupported.
- Prepared synchronous functions share an immutable owned defining path rather
  than repeatedly copying it into successful call contexts. Defining-file
  authority, source views and diagnostic origins are preserved; this is not
  borrowed source/path storage or a call-frame redesign.
- Runtime-to-JSON conversion performs one recursive timer-resource preflight at
  the public conversion boundary, rather than repeating it at every descendant.
  Unsupported/opaque resources remain rejected, and failure leaves the caller's
  output unchanged. This improves conversion/serialization of nested values;
  the vendored Jsonic++ parser is unchanged.
- Filesystem glob ordering computes each existing generic path key once and
  sorts by that exact key, avoiding repeated path serialization in comparisons.
  Ordering, absolute-path spelling, matching, symlink behavior and directory
  traversal restrictions remain unchanged. Temporary ordering keys consume
  bounded extra storage.

These are general runtime improvements with workload-dependent gains, not
portable speed guarantees. Independent local profiles and mixed-workload,
allocation and lifetime controls support the retained changes. They are not
new official release benchmark results. The historical workload called
`sort-index` uses `sort_by(x => x)`; it must not be confused with the indexed
selector `x => a[x]` or assigned that selector's measured gains.

The frozen official `20261008-v480` series remains unchanged. The official
post-v4.9 benchmark campaign is intentionally deferred until after release.

## Binding maintenance and compatibility

- Maintained Node and Python native wrappers now pass strict GCC/Clang
  warnings-as-errors checks without warning suppressions. Unused callback
  parameters, misleading control-flow formatting and Python type/module
  initialization were corrected without changing their public APIs.
- Maintained Go, C#, Node and Python binding tests and aggregate build gates
  remain green; Go/C# warning checks are also maintained. These are experimental
  wrappers. This release makes no new formal binding publication or support
  commitment.
- Public C headers/signatures and C ABI **1.3** are unchanged from v4.8.0.
  No command or language syntax is removed or deprecated by this delta, and no
  new major language feature is introduced.
- Callback evaluation order, fresh callable identity, live captures, aliases,
  logical root/path references, async/future behavior, module ownership and
  original-source diagnostics retain their existing contracts. Added parity,
  deterministic scaling, ownership and fallback controls protect the optimized
  paths across Linux, macOS and Windows (MinGW).

The v4.8 migration/rewrite/redesign workspaces remain available with their
existing contracts. Rewrite/redesign remain experimental; they are not new
v4.9 features or newly established production-maturity claims. Native resource
lifetimes and the absence of an explicit FFI buffer-release API are unchanged.

## Remaining costs and deferred work

Identity sorting still evaluates selector factories per element, creates fresh
callable instances and copies visible capture environments. Those costs have
been measured separately from its already-prepared numeric body. This release
does not claim to fix the remaining identity-sort architecture.

Capture-map insertion tuning, owned sort-key layout experiments, callable
plan/instance separation, capture-set or frame/arena redesign, persistent slot
or object indexes, RuntimeValue/storage changes and VM/JIT work are deferred
until after v4.9. None is a release blocker. Factories are not globally hoisted,
and apparently unused captures are not removed based only on syntactic
free-variable analysis.

## Certification and release boundary

The retained runtime passed native/binding walls, GCC/Clang first-party and native
wrapper warning gates, sanitizers, independent NRS 93/93 and pinned PRS 12/12,
deterministic performance guards and Linux/macOS/Windows hosted certification.
The release preparation repeats the authoritative local matrix and exact-SHA
hosted readiness checks before the non-publishing artifact rehearsal.

The canonical rehearsal stages four public archives: Linux x86_64, macOS ARM64,
macOS x86_64 and Windows x86_64, plus their SHA256SUMS manifest. Build-only Linux
ARM64 package evidence does not add a portable release archive. Installer
preflight, live-installer byte equality, extracted-archive smokes and exact-set
inspection remain release gates. These reviewed notes do not authorize a tag,
publication or Chocolatey submission; explicit final release authorization is
required after rehearsal and artifact inspection.

## v4.8.0 (released 2026-10-08)

Nift v4.8 adds agent-oriented transformation workspaces, improves scripting hot
paths, fixes prepared/ordinary evaluation parity, and reports diagnostics against
original source text. It follows v4.7.2; the C ABI remains 1.3.

## Language and correctness

- Added `warn(value)` in scripts and templates. It emits a non-fatal canonical
  warning to stderr, preserves ordinary/template output, continues execution,
  and returns `null`.
- Computed bytes indexes now work consistently in ordinary expressions,
  functions, arguments, prepared loops and templates. Existing bounds and type
  errors remain in force.
- Direct condition equality on arrays, objects, bytes and nested collections
  now uses the same deep equality as ordinary expressions and prepared bodies.
  Ordering comparisons remain restricted to numbers and strings.
- Named functions used as first-class values now retain parity when passed,
  assigned or returned inside prepared loops, bodies and templates. Callable
  identity, shadowing, argument checks and throw behavior are preserved.
- Fixed stale location-backed method receivers after a parent array reallocates
  or the referenced location is removed.
- Object-literal arguments containing commas are split correctly rather than
  being mistaken for multiple call arguments.

## Scripting performance

- Scalar-key map lookups/replacements and set membership use auxiliary indexes
  instead of repeatedly scanning successful hits. Authoritative ordered storage,
  iteration and replacement order are preserved. Reference-bearing/marked keys
  and non-injective numeric keys retain compatibility handling. Key removal and
  sorted-map mutation still require linear work; ordinary object member lookup
  is not redesigned. Indexes add some per-key memory overhead.
- Prepared object literals and supported collection method calls avoid repeated
  legacy expression parsing in loops and templates. Object member values retain
  left-to-right, exactly-once evaluation, ordering and duplicate-key rejection.
  Unsupported shapes continue through the compatibility evaluator.
- Plain identifiers resolve earlier through the canonical resolver, preserving
  named-callable precedence, references, receiver synchronization and errors.
- Bounded immutable lambda syntax and pure numeric expression plans reduce
  callback parsing work. Each invocation retains fresh closure identity, live
  captures and current bindings; factories are not hoisted. Unsupported syntax,
  operand types and deeper expressions keep existing evaluation paths. Numeric
  overflow, large-integer precision and error behavior remain protected.

These are workload-specific improvements, not a universal build-speed promise.
Existing measurements are scoped evidence; no new public benchmark campaign was
run for this release preparation. Retaining diagnostic provenance also has a
measurable time/memory cost on some workloads.

## Original-source diagnostics

Diagnostics now retain canonical original-source provenance through translated
syntax, prepared execution and legacy fallback. Errors in loops, expression
slices, callable definitions, imports, templates/includes, struct initializers
and worker execution point to the original file and source location rather than
normalized or generated evaluation text. Definition origins survive repeated
execution and worker transfer. Error codes, disposition and callback/error
boundaries remain unchanged; consumers should expect corrected locations and
source excerpts where earlier attribution was inaccurate.

## Migration, rewrite and redesign workspaces

- `nift init --migration` creates a parity-first workspace with canonical
  `MIGRATION.md`, managed `AGENTS.md`, `HANDOVER.md`, `README.md`, and resumable
  investigation records. It scaffolds a project; it does not automatically
  convert an upstream framework or complete a migration.
- New **experimental** `nift init --rewrite` preserves the product, design,
  content, routes and behavior while allowing a new implementation. Its
  `REWRITE.md` and investigation records freeze reference/design/behavior
  contracts rather than copying the old architecture.
- New **experimental** `nift init --redesign` treats the old project as
  requirements and content evidence. Its `REDESIGN.md`, design brief and route
  map require explicit decisions for changed design, functionality and routes.
- `--migration-existing`, `--rewrite-existing` and `--redesign-existing` accept
  `error|keep|append|replace`. Canonical conflicts fail closed by default;
  unrelated AGENTS content is preserved. Cross-mode contracts, malformed
  managed markers, mismatched policies and mutually exclusive modes are rejected
  before scaffold writes. Repeated managed-block replacement no longer
  accumulates owned blank lines. Ordinary init and handover behavior are retained.
- Transformation intent is independent of authored, rendered or hybrid source
  models. React, Vue, Svelte, Solid, Web Components and vanilla JavaScript islands
  may coexist with Nift-generated pages. Browser bundles are prepared separately;
  Nift does not claim to compile every client framework natively.
- All three workbooks require complete transformation and acceptance, a measured
  performance campaign, full revalidation, final production-pipeline benchmarks,
  clean-checkout proof and handover. Changed redesign workloads require qualified
  comparisons rather than artificial parity or speed claims.

Migration has production-corpus dogfooding evidence. Rewrite/redesign are
experimental agent workflows and do not have that same evidence base. Internal
production-scale hardening does not establish widespread independent production
operation or long-running live-traffic maturity.

## FFI, embedding and compatibility

- FFI buffer lifetime is documented explicitly: storage belongs to the active
  Parser; an embedded Engine retains its script Parser across calls. Dropping
  a script handle, leaving a function or destroying a result does not release
  the buffer. Reuse fixed-size buffers for repeated native work where practical.
- Buffer/pointer addresses require the owning Parser/Engine to remain alive.
  Assignment and `deepcopy` retain opaque identity; copying a result or marker
  does not extend native resource lifetime. Failed import rollback may invalidate
  newly created resources. `ffi_close` closes a library, not its buffers.
- There is **no explicit buffer-release API** in v4.8. Reclamation/API redesign
  remains deferred. Existing callback, ownership and native-library boundaries
  are preserved.
- **C ABI remains 1.3**, with no public C header/signature changes from v4.7.2.
  No existing command or language surface is removed or deprecated by this delta.
  The new `warn` primitive and init flags are additions; evaluation parity fixes
  intentionally correct earlier inconsistent behavior.

For upgrades, review newly corrected diagnostic coordinates, use the workbook
matching the intended transformation contract, and choose existing-file policies
explicitly when adding guidance to user-owned files. Treat rewrite/redesign as
experimental. Native integrations must obey Parser/Engine resource lifetimes.

## Certification and release status

The frozen implementation passed Linux/macOS/Windows (MinGW) certification,
GCC/Clang first-party core and embedding warnings-as-errors, sanitizer and
parity/scaling gates, 93 independent Nift contract modules, and 12 pinned package
contract modules. Package ecosystem compatibility is release-blocking; package
sources and certification identities are recorded rather than inferred from a
successful build. The installer smoke now deterministically corrupts negative
checksums, including digests whose first byte is `00`.

v4.8.0 was published after the accepted rehearsal and explicit authorization.
See `docs/evidence/release-4.8.0/release-verification.md` for final verification.
The existing fail-closed reviewed-notes requirement is retained.

## v4.7.2 (released 2026-10-06)

Nift v4.7.2 is a maintenance patch fixing a prepared-execution regression present
in v4.7.1.

- Fixes argument-taking native method calls executed through prepared loop/body
  execution. Calls such as `string.encode("utf-8")`, `bytes.decode("utf-8")` and
  `bytes.slice(...)` now receive the same arguments and behave the same inside
  prepared execution as they do in ordinary expression evaluation.
- The fix applies to the generic prepared member-call path rather than
  special-casing encode/decode, preserving prepared execution and its
  performance benefits.
- Adds implementation and external-contract coverage for prepared method-call
  argument parity, including valid/invalid UTF-8 handling and multibyte data.

No language semantics, runtime API, package API, or C ABI changes.
C ABI remains 1.3.

## v4.7.1 (released 2026-10-06)

Nift v4.7.1 is a maintenance patch following v4.7.0.

- Removes the four first-party compiler warnings present in v4.7.0: two
  misleading-indentation sites and an obsolete, now-unused parser helper
  (`find_binary`) in `ParserExpression.cpp`, plus a Clang
  `-Wtautological-compare` in the Unix epoch range guard in `ParserHelpers.cpp`.
  No parser, language or runtime behavior changed.
- Makes first-party compiler warnings a release-blocking invariant: every
  Nift-owned `src/` translation unit must compile clean under
  `-Wall -Wextra -pedantic -Werror` with both GCC and Clang before a candidate
  can pass the release rehearsal or be published. The gate is a job in the
  release workflow (required by both the rehearsal and publication jobs) and in
  the Deep guards workflow, closing the process hole that let a warning-bearing
  v4.7.0 candidate reach release.

No language semantics, runtime API, package API, or C ABI changes.
C ABI remains 1.3.

## v4.7.0 (released 2026-10-06)

Nift v4.7.0 is a runtime-performance and robustness release. It expands prepared
execution so ordinary script loops stop re-running the legacy string evaluator
on every iteration, hardens the expression parser against very large generated
inputs, and fixes a prepared-loop `return` regression. Language semantics are
unchanged and the C ABI remains 1.3.

### Performance

- **Faster scripting hot paths.** Prepared execution now covers plain
  user-function call statements and collection/map method operations executed
  inside script loops, removing repeated legacy-evaluator and string-processing
  work per iteration. On Nift's tracked scripting microbenchmarks the final
  v4.7.0 build compares to v4.5.0 as follows (callgrind instruction counts;
  lower is better):

  | workload | vs v4.5.0 |
  |---|---|
  | `fn_empty` (empty function calls) | ~ -95.9% |
  | `fn_args` (one-argument calls) | ~ -94.1% |
  | `lambda` (lambda calls) | ~ -37.4% |
  | `map_set_new` (map insertion) | ~ -93.1% |
  | `map_iterate` (map iteration) | ~ -91.1% |
  | `numeric_loop` | faster than v4.5.0 |
  | `array_push_index` | faster than v4.5.0 |
  | `map_get` | faster than v4.5.0 |
  | `map_contains` | faster than v4.5.0 |

  These are the specific tracked scripting microbenchmarks, not a claim that
  every Nift workload is ~90% faster. Website build performance is unchanged.

### Expression parser robustness

- **Very large flat expressions no longer crash.** Flat binary and logical
  chains (`1 + 1 + ...`, `true && ...`, `... || ...`) and deeply parenthesized
  expressions are now handled without C++ stack growth proportional to their
  length. Expressions with **64,000+** terms parse and evaluate; previously,
  sufficiently long chains (roughly 1,000-2,000 operators) could exhaust the
  parser stack and crash.
- **Controlled diagnostics for pathological nesting.** Genuinely recursive
  syntactic nesting (unary, call, index/member) is bounded by an intentional
  resource limit and reports `expression nesting exceeds parser limit`, with
  nesting up to 64 supported and covered by the external contract suite.
  Pathological input never produces a segmentation fault or abort.
- **Callable recursion** remains bounded at **64**, and sanitized builds now
  enforce that documented limit with a controlled diagnostic instead of
  exhausting the instrumented stack first.

### Bug fixes

- **`return` inside a prepared `@for`.** A v4.6 regression could make a
  `return` from within a prepared array `@for` body continue iterating and yield
  the wrong element instead of propagating the return. v4.7.0 restores the
  documented (v4.5) behavior.

### Certification and hardening

- Added a dedicated **deep-capable** ASan/UBSan sanitizer profile that can
  exercise Nift's real recursion and nesting limits, and a separate **lifetime**
  ASan/UBSan profile that retains stack-use-after-scope detection; a small
  canary proves the two profiles genuinely differ.

### Compatibility

- **Language semantics are unchanged.**
- **C ABI remains 1.3.**

## v4.6.0 (released 2026-10-05)

Nift v4.6 adds first-class immutable `bytes` and byte I/O, recoverable
operational errors with structured diagnostics, filesystem type inspection,
exact-number semantics, stream operators, native time/random utilities,
execution-scoped stdout/stderr sinks, deterministic package graph resolution,
relative-import ownership, and an additive C ABI 1.3.

- Native `epoch()` returns the current Unix epoch as an integer number of
  milliseconds. `sleep(ms)` blocks the current script execution thread for a
  non-negative signed 64-bit integer duration and returns `null`.
- `timer()` provides an opaque, identity-preserving monotonic stopwatch with
  start, pause/resume, stop, reset, elapsed-millisecond, and state operations.
  Timer handles remain Parser-local and are rejected at rendering, embedding,
  serialization, and thread/future transfer boundaries.
- `secure_random_bytes(n)` returns up to 10,000,000 bytes from the operating
  system CSPRNG, with no fallback pseudorandom generator.
- Runtime output now uses execution-scoped stdout and stderr sinks. `err(value)`
  writes one atomic line to stderr with the same value rules as `print(value)`,
  while embedding results capture both channels separately from values,
  diagnostics, and rendered content. The additive C ABI is now 1.3.
- Relative imports are now owned by their defining source module. Exported
  package functions, methods, lambdas, callbacks, nested modules, and
  transitive re-exports retain that owner, and a missing package-local sibling
  no longer falls through to a consumer-project decoy. Bare package imports
  and absolute/non-relative paths keep their distinct behavior. Package-relative
  paths are canonically confined; module environments retain frozen lock
  provenance and delayed imports use short validation locks, rejecting stale
  replaced ownership without deadlocking synchronous child package commands.
  Worker parsers deep-copy module graphs so nested worker imports cannot mutate
  parent or sibling state.
- New `module_path()` / `module_path(relative)` and `package_path()` /
  `package_path(relative)` APIs expose explicit absolute normalized resource
  paths without changing existing filesystem resolution. They retain CP8 module
  ownership across exported callables, methods, lambdas, callbacks, re-exports,
  and workers; reject empty, rooted, and escaping arguments; canonically confine
  package-owned results; and report controlled errors when no file or package
  owner exists instead of falling back to the process CWD. Filesystem authority
  is canonicalized once per parser/invocation and copied to workers, so relative
  `--fs-root` values remain anchored across `cd()`; package-owned path checks use
  scoped provenance validation and return path strings without a lasting lease.

### Language and runtime

- **First-class immutable `bytes`.** `bytes(...)` constructs an immutable,
  shared-backed byte value from an array of byte integers; `length`/`size`,
  `empty`, integer indexing (`b[i]` / `b?[i]`), `slice`, `+` concatenation and
  `==`/`!=` equality are supported, with strict UTF-8 `decode("utf-8")`
  (`encode("utf-8")` on strings) and controlled errors for invalid UTF-8,
  out-of-range indexing, non-byte elements, and non-byte operations. Bytes
  preserve shared identity across assignment, copy/deepcopy, closures, nested
  aggregates, mutexes, threads and async transfer. Text/value serialization and
  JSON reject bytes; conversion is explicit.
- **Byte I/O.** `open_bytes(path)` / stream and managed-file byte reads plus
  exact raw byte writes are additive; existing text I/O is unchanged.
- **Recoverable operational errors.** External/operational failures now
  propagate to a caller that deliberately handles them: FFI loader and symbol
  lookup failures, import-source acquisition failures, approved filesystem and
  `FileValue` backend failures, stream backend failures, and JSON parse/schema
  rejections are recoverable, while programmer/invariant/policy failures remain
  fatal. This is a runtime error-handling contract, not a general exception
  system.
- **Structured diagnostic outcomes.** Failures carry structured diagnostic
  outcomes (code, disposition, source origin, frames) instead of only a message
  string, improving error reporting across script, template, import and
  embedding paths.
- **Filesystem type inspection primitives.** `exists(path)`, `is_file(path)`,
  `is_dir(path)`, and `stat(path)` are available; symlinks are followed, missing
  paths return `false`, and permission/metadata failures return a controlled
  recoverable error rather than a wrong answer.
- **Exact-number (StrNumber) semantics.** Runtime numeric values retain an exact
  decimal spelling when conversion to `double` would lose its JSON-number
  semantics, so large integers and exact decimals round-trip and compare
  correctly.
- **Stream insertion and extraction operators.** `<<`/`>>` style insertion and
  extraction for the supported stream surface, with recoverable backend
  failures and a complete stream lifecycle API.

### Packages, imports and modules

- **Deterministic package graph.** A v2 package-graph lock representation, a
  deterministic transitive graph resolver, and package inspection/certification
  commands; the resolved graph is reproducible and inspectable.
- Relative import ownership (above) and explicit module/package resource paths
  (above) round out the import/module behavior.

### Concurrency

- **Worker/concurrency hardening.** Worker parsers deep-copy module graphs so
  nested worker imports cannot mutate parent or sibling state; concurrency and
  worker behavior were re-certified.

### Embedding / C ABI

- The C ABI is now **1.3** (1.2 added copied Engine/Context byte inputs and
  result-owned top-level immutable byte views; 1.3 added the execution-scoped
  output sinks). Checked JSON extraction is lazy and synchronized.

### Bug fixes and hardening

- Diagnostics for very long (generated/minified) source lines now render a
  bounded excerpt with the true `file:line:column`, instead of emitting the
  whole line and a caret padded to the original column.
- Windows process spawn now quotes empty-string arguments correctly; MSVC
  portability for recoverable-error origin sources; Windows reparse containment.
- Parser robustness: object literals with embedded unescaped quotes,
  object-literal string-concat values evaluated as expressions, bytes-index
  binding in loop bodies, and struct-method dispatch via the instance's own
  definition (including exported module struct types).
- Package integrity: strict package-metadata validation, transactional package
  updates, v2 graph-lock recovery, package self-cycle rejection, and package
  import frame labels pinned to the attempted package root.
- Error persistence boundary closed (Error values cannot be persisted); timer
  transfer boundaries preserved; script resource rollback scoping; HTML comment
  state preserved across template parsing; REPL executable paths may contain `(`.

## v4.5.0 (released 2026-09-27)

Nift v4.5 promotes the native language into a reusable scripting/runtime layer while preserving Nift's website-generation core. Independent review, sanitizer and cross-platform certification, the release-artifacts rehearsal, and final publication gates passed before release.

- Unified script invocation: plain `nift` is the persistent REPL, `nift file.f` executes scripts directly, and the old `nift run` / `nift sh` wrappers are removed.
- `-e` / `-c` inline programs, `-i` interactive continuation, stdin source via `nift -`, shebang execution, and stable script `cmd` / `args`.
- Runtime introspection and configuration through `env()`, `os()`, `arch()` and runtime-owned `platform()` values, selected explicitly with `--platform=<id>` while `init --target=<provider>` retains its deployment-provider meaning.
- Bash-style POSIX job control with real process groups and terminal handoff: background `&`, `jobs`, `fg`, `bg` and `wait`.
- Real native concurrency: `thread(...)`, replayable `join`, `hardware_concurrency()`, mutex-backed explicitly shared state, sequentially-consistent `atomic<int>` / `atomic<bool>` scalar references with atomic assignment and integer `++`, `--`, `+=`, `-=`, `&=`, `|=`, `^=` and `%=`, and async functions/futures on a bounded native worker pool with `await future` / `await async_fn(...)` and nested-await progress guarantees.
- C-ABI FFI through dynamic libraries, typed scalar calls, Nift-owned native buffers/struct layouts and bounded synchronous callbacks, with unsupported signatures rejected explicitly.
- Supported embedding runtime: persistent `nift::Engine` script execution/evaluation alongside templating, isolated Engine instances, host values/functions, C ABI 1.1, staged C/C++ artifacts, and maintained Go/Python/Node/C# binding surfaces.
- Direct script/package/FFI/concurrency/job-control integration dogfood, expanded independent v4.5 contract coverage, adversarial lifecycle tests, website documentation, and reproducible runtime/embedding performance evidence.

The completed certification and immutable release evidence are recorded in
`docs/evidence/release-4.5.0/release-verification.md`.

## v4.4.0 (development)

Nift v4.4 turns the v4.3 native language into a coherent execution environment: variadics, spread, wildcards, a real cross-platform shell, process interoperability, native build/project scripting, lifecycle hooks, opt-in restrictions, and a Git-native Nift package ecosystem with the first `sqlite` package.

- Variadic user functions and lambdas (`...args` bound as an ordinary array) and call-site spread (`fn(...xs)`), with generalized native `min`/`max` and multi-source `copy`/`move`/`remove`.
- Deterministic filesystem wildcards (`*`, `?`, `**`) across `ls`/`cp`/`mv`/`rm` and external-command glob expansion, plus scoped object-key wildcards for `pick`/`omit`.
- Block lambdas can render markup values, so `filter(...).map(row => { ... }).join("")` generates content.
- Direct process execution with structured results (`run()`), the streaming `cmd(...).pipe(...).run()` pipeline API with redirection/append/cwd/env, and no implicit shell.
- The persistent interactive shell (now entered with plain `nift`): Bash-compatible command syntax, pipelines/redirections/`&&`/`||`/`;`, environment assignment, `$[...]` command interpolation, `niftrc`, persistent history, and an interactive TAB-completion editor with arrow-key history on Unix.
- Native project/build automation from scripts (`build`, `build_all`, `build_names`, `build_repair`, `track`, `untrack`, `status`, `tracked`, `project_root`) driving Nift's own machinery with structured results.
- Project-wide and per-file build hooks (`pre build`, `post build`, and the `-all`/`--auto`/`--repair` mode-specific forms) executed as native Nift scripts with the agreed lifecycle and failure propagation.
- Opt-in restrictions: `--no-process` across run/sh/eval/build (including build hooks) and the `--fs-root` Nift-native filesystem confinement; explicitly not an OS sandbox.
- A Git-native package system (`nift add`/`remove`/`install`/`update`, `manifest.json`, exact-commit lockfiles, `latest`/`latest-tag`/explicit refs, isolated `@import` with package-private callable context), and the first package: `nift-packages/sqlite` (a backend-neutral SQLite API backed by the `sqlite3` CLI).

## v4.3.0 (development)

Nift v4.3 expands the native v4 language without restoring the v3 LuaJIT runtime.

- Signed 64-bit integer semantics with `double` floating-point values and mixed numeric comparison.
- Compound assignment (`+=`, `-=`, `*=`, `/=`, `%=`) and prefix/postfix `++` / `--`.
- Mutable arrays with `push`, `pop`, `insert`, `remove`, `clear`, `first`, `last`, `indexOf`, `contains`, `size`, and `empty`.
- Native `stack`, `queue`, `prique`, insertion-ordered `map`/`set`, and `sorted_map`/`sorted_set`.
- Structural equality for data values, identity equality for callables and identity-bearing objects, plus explicit `same(a, b)`.
- First-class named callables, expression/block lambdas, and lexical closures that capture bindings and can safely escape their declaring frame.
- Higher-order collection operations: `map`, `filter`, `reduce`, `any`, `all`, `find`, `count`, plus stable mutable array `sort` with an optional comparator.
- Object and collection querying/transformation additions including `keys`, `values`, `entries`, `has`, `get`, non-mutating `merge`, `find_index`, `sort_by`, `reverse`, `unique`, `flatten`, `sum`, `min`, `max`, and `group_by`.
- Standalone `nift eval` expression evaluation with deterministic `--json` output and machine-readable capability discovery for scripts and coding agents.
- Read-only `project` introspection in templates and `nift eval`, including tracked files, schemas, typed content, and taxonomies.
- Conventional YAML front matter plus one optional external front-matter source per tracked file; multiple front-matter sources and conflicting content types are hard errors.
- Project-loaded `.schema` files with native `@schema(...)` declarations, typed-content validation/discovery, and `.tax` files with first-class `@taxonomy(...)`, automatic terms, reverse content indexes, and hierarchical taxonomy support.

## v4.2.0

The v4.2 template-language campaign, following the v4.1.0 release. It separates
template grammar from a dedicated `@fn` function-program grammar and adds
first-class `null`, while preserving v4.1 compatibility.

- First-class `null`: equality/inequality with `null` are valid; ordering is
  rejected. No-value function returns and function fallthrough produce `null`.
- `@fn` function-program grammar: declarations, assignments, function calls,
  `if` / `else if` / `else`, `for`, `while`, `break`, `continue`, and
  `return` / bare `return`. `return expr` is the canonical v4.2 return form;
  legacy `@return(...)` remains accepted inside `@fn` for v4.1 compatibility
  and is not the recommended new syntax.
- Template control flow gains `@while`, and fragments gain a bare value-less
  `return` (early return without rollback).
- `break` and `continue` target the innermost `@for`/`@while` within the
  current callable boundary and cannot escape a function/fragment call.
- Structs: fixed stable fields, construction, methods, `this`, private
  fields/methods, reference semantics (aliasing), `copy()` (shallow) and
  `deepcopy()` (recursive, graph-sharing preserving). Struct member paths
  compose with the expression evaluator (`a.v + 1`, member assignment
  arithmetic).
- Numeric source literals are typed by lexical form: integer spellings
  (`0`, `8`) infer `int`; fractional/exponent spellings (`0.0`, `8.0`, `8.5`,
  `1e3`) infer `double` even when integral. An arithmetic expression with any
  `double` operand is `double`. Parsed JSON numbers retain their established
  Jsonic++ representation.
- Incremental builds treat an equal dependency/metadata timestamp as
  potentially stale, so an immediate source edit is never silently skipped.
- Correctness improvements from the certification campaign: unknown struct
  field reads fail rather than rendering literally, struct reference values
  never leak into output, and legacy v4.1 function bodies parse directly
  (template-grammar statements pass through function-program translation).

Deferred (not in this release): general collection mutation
(`push`/`pop`/`append`/`remove`, array/object element or member assignment),
structs stored in arrays/objects, struct array-field indexing (`a.v[0]`),
nullable typed struct fields, inheritance/interfaces/generics, dynamic struct
fields, and new `copy`/`deepcopy` semantics.

## v4.1.0

Adds the v4.1 template-language surface as optional advanced templating
(lexical `:=` declarations and `=` assignment, `const`/`immut`, multiline
`@:=`, `inject()`, `validate()`, `@fn`/`@fragment`, live loops and stable
inferred types), embeds the released Jsonic++ v1.0.0 and Minify++ v1.1.3,
restores Nift's historical duplicate-key strictness, and ships the
independently certified v4.1 template-language campaign. Full notes:
`docs/evidence/release-4.1.0/release-notes-4.1.0.md`.

## v4.0.13

Development in progress following the public v4.0.12 release.

## v4.0.12

Development in progress following the public v4.0.11 release.

- Added `@path(...)` as the canonical spelling for checked project-aware paths.
  It uses the same parser path, interpolation, escaping, tracked-output lookup,
  project-boundary validation, requirement registration and incremental
  invalidation behavior as the retained `@pathto(...)` compatibility spelling.
- Migrated Nift's maintained fixtures, generated handover, examples, regression
  mirrors, cross-platform scenarios and dogfood website to `@path(...)`, with a
  focused compatibility contract proving old `@pathto(...)` projects retain
  byte-identical rendering and `reqs` behavior.
- Synchronized the embedded Minify++ development tree with the standalone
  conformance-hardened implementation, including the HTML/JavaScript and JSX
  correctness fixes and their smoke-test coverage.

## v4.0.11

Nift 4.0.11 is a correctness and release-hardening maintenance release driven
by an adversarial WPT-based review of the embedded Minify++ minifier. It
standardizes Nift source comments on opaque forms, syncs WPT-derived Minify++
correctness fixes (including a CSS escape-whitespace defect found only after the
independent conformance oracle was strengthened), and decouples Snap Store
promotion from the GitHub release workflow.

- Standardized Nift source comments on familiar opaque forms: `@//` for
  single-line comments and `@/* ... */` for multiline comments. Comment bodies
  are skipped without parsing or executing Nift syntax, and `@#` is ordinary
  output text rather than comment syntax.
- Synchronized the embedded Minify++ CSS correctness fixes found through the
  WPT conformance harness, including browser-style EOF recovery for strings and
  comments, bad-string newline handling, and token-boundary preservation for
  nesting selectors, escaped `::part()` identifiers, and attribute-selector
  namespace whitespace.
- Synchronized the embedded Minify++ CSS escape-whitespace fix: whitespace runs
  following CSS hex escapes or escaped whitespace are preserved so that
  `@counter-style` and other escape-separated identifier lists cannot be merged
  into a single identifier by minification.
- Decoupled Snap Store promotion from the GitHub release workflow. Release runs
  now perform only non-publishing Snap validation; completed connected builds
  are promoted later through the manual `Promote completed Snap builds` workflow.
- Strengthened the independent Minify++ conformance harness so its CSSOM oracle
  inspects `@counter-style`/`@property`/`@font-palette-values` descriptors and
  `@import`/`@charset`, closing a blind spot that previously let the
  escape-whitespace bug class compare as passing.

## v4.0.10

Nift 4.0.10 embeds the approved Markup++ converter and its vendored cmark
engine, adds the `@markup` directive for Markdown, AsciiDoc and
reStructuredText, and reworks `@json` around six name-first forms with inline
JSON bodies and named schemas.

- Embedded the approved Markup++ library and its vendored cmark engine. The new
  `@markup(format){...}` and `@markup(format, path)` directives render Markdown,
  AsciiDoc or reStructuredText after evaluating Nift template syntax, then append
  the resulting HTML without reparsing it as a template. File sources and
  host-resolved AsciiDoc/RST includes are project-bound tracked dependencies.
- Reworked `@json` around name-first file forms and added inline JSON bodies:
  `@json(name, path)`, `@json(name, schema, path)`, `@json(name){...}` and
  `@json(name, schema){...}`. A schema argument may be a project path or an
  earlier JSON binding, allowing reusable inline named schemas. In the schema
  position a bare identifier is a schema binding name that must already exist;
  a quoted string is a schema path, and a missing bare schema name is an error
  rather than a fallback to a same-named file.
- `@markup` include resolution participates in input-loop tracking, so cycles
  that close through a nested `@markup` directive are reported as cycles.
  Inline `@markup`/`@json` brace counting ignores quoted strings, comments and
  backtick code spans/fences; reStructuredText `raw` directives fail the build
  closed rather than emitting raw HTML.
- Added a maintained 41-file standalone/embedded Markup++ synchronization gate
  and focused conversion, templating, validation, path-safety and incremental
  dependency coverage.

## v4.0.9

Nift 4.0.9 gives ordinary CSS and JavaScript direct ownership in the output
tree, makes build and status output consistently file-oriented, fixes a CLI
read-integrity defect that could silently render unreadable sources as empty,
and hardens Snap publication with honest rollback reporting and guarded
per-revision stable releases.

- **Direct asset ownership.** `nift init` creates the empty starter `style.css`
  and `script.js` directly under the output directory's `assets/css/` and
  `assets/js/` directories, no longer creates a default `content/assets/`
  directory, and no longer records those static files in `.nift/tracked.json`.
  They are ordinary user-owned assets (neither copied nor rewritten); explicit
  tracking remains available for generated or minified assets.
- **File-oriented terminology.** `nift build` and `nift status` output now
  consistently speaks about tracked files rather than pages.
- **Read-integrity fix.** A tracked content file, `@input` source, or template
  that exists but cannot be read now fails the build with a clear
  `… is not readable` diagnostic and leaves the previously successful output
  intact, instead of silently rendering empty content and reporting success.
  This fixes a latent CLI regression that also affected v4.0.7 and v4.0.8. An
  empty but readable file remains a valid, distinct state.
- **Snap publication hardening.** Snap stable publication uses guarded
  per-revision `latest/stable` releases rather than whole-channel promotion,
  and rollback reporting classifies any target-version stable entry as
  non-recoverable so a partial publication is reported honestly and a rerun
  preserves already-correct assignments.

## v4.0.8

Nift 4.0.8 fixes the build-progress output ordering so final summaries are
never interleaved with an active progress line, replaces the progress
presentation with a restrained green Braille spinner, and adds automated
all-architecture Snap release coordination.

- **Deterministic progress shutdown.** A long build can no longer print its
  final "files built successfully" line on top of a half-drawn progress frame.
  The renderer now stops, joins, erases the complete transient line and flushes
  before any permanent output. Per-page build errors are buffered and emitted
  only after progress has stopped, so diagnostics and summaries always land on
  clean lines. Full-line ANSI erasure clears every transition, including a
  resized terminal or a shorter frame following a longer one.
- **Green Braille spinner.** Interactive progress now shows a restrained green
  Aeye-style spinner (`⠋ ⠙ ⠹ ⠸ ⠼ ⠴ ⠦ ⠧ ⠇ ⠏`) in front of the stable
  `building N/M  P%` text. Only the spinner is coloured; the counts and
  percentage keep the terminal default colour, the text stays at a fixed
  position and width, and `NO_COLOR`/redirected output stays free of animation
  sequences.
- **Short builds stay quiet.** The existing 200 ms display delay is retained, so
  builds that finish almost instantly show no animation at all.
- **Lifecycle/race regression coverage.** Deterministic tests prove the renderer
  is fully stopped before the summary, no stale prefix survives, no frame is
  written after shutdown, wide-to-narrow transitions clear fully, and success,
  failure, interruption and `NO_COLOR` paths all behave cleanly.
- **Snap release automation.** Publication is coordinated for all six declared
  Snap architectures (amd64, arm64, armhf, ppc64el, riscv64, s390x) from the
  connected build service's `latest/edge` revisions: wait for the complete
  exact-version set, release exactly those revisions to `latest/candidate`,
  verify candidate strictly, run the amd64 candidate confinement smoke, promote
  to `latest/stable`, and verify stable. Legacy `i386` entries are ignored and
  reported in edge/stable and block candidate promotion rather than being
  promoted. A validated previous-stable rollback snapshot is required before
  promotion, the Snapcraft toolchain is pinned to an immutable revision with a
  non-publishing preflight, and `--dry-run` rehearses the whole transaction.
  The Snap automation is implemented and covered by offline contract tests; it
  is exercised in rehearsal before any public publication.
- **Persistent project lock.** Every project now has a persistent `.nift/.lock`
  file, Nift's normal concurrency infrastructure: it exists so simultaneous
  Nift commands serialize safely and it stays after every build. Its presence
  does not mean a build is active or failed and never requires repair. New
  projects create it during `nift init`; older projects, including legacy
  `.ownership-gate` projects, acquire it automatically. It is ignored by Git.
  `.nift/.unfinished` remains the separate indicator that a mutating operation
  failed, was interrupted, or otherwise was not proven to finish and requires
  `nift build --repair`.

## v4.0.7

Nift 4.0.7 is a CLI-only release that unifies the build and inspection command
grammar and adds an explicit repair path for interrupted builds.

- **Unified `build` grammar.** `nift build [names...]` performs an incremental
  build, or builds the named pages explicitly; `nift build --all` builds every
  tracked page; `nift build --auto` runs the continuous watch build; and
  `nift build --repair` reconstructs derived build state. The historical verbs
  `build-all`, `build-updated`, `build-names` and `build-auto` are removed;
  invoking them now reports an error with the replacement spelling.
- **Unified `info` grammar.** `nift info [names...]`, `nift info --all`,
  `nift info --names`, `nift info --tracking` and `nift info --watching` replace
  the removed `info-all`, `info-names`, `info-tracking` and `info-watching`
  verbs.
- **`-n`/`-s` removed.** The historical display flags on `build` and `status`
  are rejected as unknown options; `-p` remains for full per-page detail.
- **Interrupted-build repair protocol.** A build that does not complete
  successfully leaves an `.unfinished` marker; the next build refuses with a
  clear diagnostic, and `nift build --repair` reconstructs the derived build
  state.

## v4.0.6

Nift 4.0.6 is the first release with intentional user-facing changes since
v4.0.4. It adds a generated project handover for AI-assisted and
human-directed development, preserves executable permissions on generated
outputs, hardens `@path` semantics for 404 documents, and rejects unknown
project configuration instead of silently ignoring it.

- **`nift init --handover`.** `nift init` accepts `--handover` to write a
  project-root `HANDOVER.md` alongside the normal scaffold — never under the
  output directory. The file is a byte-for-byte copy of the canonical Nift
  handover (https://nift.dev/HANDOVER.md) embedded in the binary, so it is
  generated offline and identical to the live canonical version. It is written
  during project creation, before the initial build, so a project created with
  `--handover` contains the handover even if the first build fails. All
  compatible named init options remain order-independent, and the embedded /
  vendored / generated / live copies are pinned to each other by regression
  tests.
- **Generated outputs preserve source permissions.** A tracked page output now
  inherits its source content file's permission bits instead of being forced
  read-only. Executable script outputs (for example tracked `.sh` files) stay
  executable across rebuilds, while ordinary content keeps its normal mode.
  Build metadata (`.nift/public/*.info.json`) remains read-only, and deletion of
  owned read-only artifacts remains portable across platforms.
- **`@path` on a tracked page named `404`.** When rendering the tracked page
  named `404`, `@path(...)` emits root-absolute web paths, because a deployed
  404 document is served at arbitrary request depth and has no meaningful
  relative location. Existence and dependency checking is unchanged; only the
  path representation differs.
- **Unknown configuration keys are rejected.** `.nift/config.json` keys outside
  the documented set now fail loudly instead of being silently ignored,
  preventing typos and invented fields from drifting into projects.

Cross-platform hardening accompanies the new behavior: the `init --handover`
pre-build-ordering proof and the portable read-only-output deletion contract
no longer depend on Unix-only permission semantics.

## v4.0.5

Nift 4.0.5 focuses on reliability and release hardening. There are no
intentional user-facing semantic changes in this release. It incorporates the
results of Nift's completed battle-hardening campaign, strengthening regression
enforcement, recovery and filesystem validation, cross-platform evidence, and
the checks that keep Nift's public reliability claims tied to retained
evidence.

- **Test-integrity and enforcement architecture.** The integrity scanner rejects
  false-green guard patterns (silent SKIP-as-pass, swallowed subprocess
  failures, masked shell pipelines) and the enforcement checker structurally
  validates every registered CI/release gate — trigger existence, job
  executability, cross-platform breadth, and GitHub `paths:` coverage that
  cannot silently collapse into unrestricted triggers. The guarantee registry
  now maps every public reliability claim to retained evidence, with the
  boundaries of what static checking can and cannot establish recorded rather
  than implied.
- **Curated guard mutation and test-of-test.** Representative mutations were
  applied to the executable guards (stub, crashing, hanging, stale-output and
  corrupted-render implementations) to prove each guard goes red on a broken
  tool and stays green on real Nift. Guards for incremental state transitions,
  parser/value composition, init scaffolding, crash recovery, change-proportional
  builds and filesystem containment now run in CI.
- **Recovery and filesystem validation.** SIGKILL-during-build crash recovery,
  transactional-write recovery bounded to one directory scan per parent per
  build pass, and output containment under adversarial path names are all
  continuously guarded.
- **Cross-platform evidence.** The portable behavioural corpus remains
  validated across Linux, macOS and Windows, with platform-specific filesystem
  behavior classified separately rather than conflated with portability.
- **Public-truth reconciliation.** Stale website claims were corrected against
  measured evidence (for example the maintained minifier semantic corpus count
  and the Checkpoint 8 filesystem corpus size), and the generated site was
  rebuilt and republished in the documented order.
- **No product changes.** No Nift source behavior changed in this release; the
  changes are entirely in test/enforcement machinery, retained evidence, and
  the public documentation that describes what is established.

## v4.0.4

Nift 4.0.4 is a bounded reliability release that fixes the Checkpoint 8
transactional-writer performance regression and hardens transactional recovery
semantics, alongside the diagnostic and ternary rendering refinements carried
from the v4.0.3→v4.0.4 development cycle.

- Fixed the Checkpoint 8 transactional-writer performance regression that made large flat full builds O(n²), restored repeated 10,000-page full-build performance to the retained historical range, and added changed-output scaling guards in both the source tree and independent regression suite. Stale-temporary recovery is now epoch-scoped: each touched parent is scanned at most once per build pass, live-owner temporaries are preserved, and long-running `build-auto` sessions recover dead-owner temporaries on the next relevant build activity without requiring a restart. Added a direct scan-count guard plus a black-box test demonstrated to fail the previous once-per-process recovery implementation.
- Fixed lazy ternary rendering of quoted string-literal branches. Expressions such as `class="card$[active ? ' active' : '']"` now render the selected string value without leaking its source quote delimiters, while non-literal selected branches still retain lazy Nift-source semantics and may contain directives such as `@input(...)`. Added mirrored source-tree and independent regression coverage for full/shorthand ternaries, true/false branches, empty strings, both quote styles, escaped quotes, nested ternaries, attribute embedding, literal directive text, selected directives and unselected dependency side effects.
- Improved parser/build diagnostics: source excerpts now expand tabs deterministically before marker placement, underline the full offending Nift expression/call, syntax-highlight the complete current `@function` surface (including `@content`, `@input`, `@path`, control-flow, collection and data helpers), colour `$[...]` expressions and quoted Nift values, and accent the offending syntax/value when stderr is a TTY. The highlighter distinguishes Nift functions from unrelated at-sign syntax such as CSS `@media`; redirected/plain diagnostics remain ANSI-free.
- Fixed init-target CI to validate generated framework metadata against the running Nift binary version instead of a hard-coded previous release version.

## v4.0.3

Nift 4.0.3 is a bounded post-4.0.2 language, pagination and distribution/DX refinement developed contract-first rather than as a return to the old general scripting surface.

### Template and condition contracts

- Templated tracked items must execute exactly one `@content` across the rendered template/`@input` graph. Zero or duplicate executed insertions fail; template-less tracked items remain the direct-source alternative.
- Added short-circuit `&&` / `||` while retaining `!`, ordinary precedence and parentheses in the shared condition evaluator.
- Added lazy `$[condition ? true-branch : false-branch]` rendering. Only the selected branch is parsed as ordinary Nift source, so the unselected branch cannot register dependencies/requirements or fail through unused directives.
- Added `@join(array, separator)` for scalar-array presentation and UTF-8/code-point-safe `@substr(value, pos, length)` with zero-based, length-based semantics.

### Modern pagination

- Added opt-in tracked pagination through `paginate.items-per-page`, with optional explicit pagination-template/separator paths and conventional `<content-stem>.paginate.html` / `<content-stem>.separator.html` fallbacks.
- Added `@item{...}`, exactly-one `@paginate`, `$[paginate.items]`, `$[paginate.current]`, `$[paginate.total]`, `$[paginate.first]`, `$[paginate.last]`, `$[paginate.previous]`, `$[paginate.next]`, and `@pathtopage(n)`.
- Pagination output naming is deterministic (`blog.html`, `blog-2.html`, ...; index-style names use `blog/index.html`, `blog/2.html`, ...). Zero items still produce the primary page.
- The complete pagination set is one tracked dependency/invalidation unit. Stale secondary outputs are reconciled from persisted successful state, failed replacements preserve the previous successful page set, and pages within a large set may render concurrently.
- Added 18 focused incremental-vs-clean pagination comparisons across modified/hash/hybrid modes plus compact ASan/UBSan and TSan pagination gates.

### Requirements and distribution UX

- Refined `@path` requirement semantics for tracked targets: a referring page no longer becomes stale merely because another currently tracked page has not produced its output yet or its build fails. The tracked producer owns its own build result, while concrete project-path requirements retain the existing missing-path rebuild/error behavior. This removes misleading first-build `required path missing` noise without introducing transitive build failure.
- Added a small verified POSIX installer intended for `curl -fsSL https://nift.dev/install | bash`: it detects supported Linux/macOS architectures, downloads the official release archive and SHA256SUMS, verifies the archive, defaults to `~/.local/bin`, and does not silently invoke sudo or edit shell profiles.
- Migrated the Snap package to strict confinement with the `home` interface. A real Store-built edge revision was installed and validated successfully against an ordinary project, including project-local `.nift/` state, so the 4.0.3 Snap no longer requires classic confinement or the `--classic` install flag.

## v4.0.2

Nift 4.0.2 simplifies project initialization and adds explicit hosting-platform presets without turning Nift into a deployment/account-management tool.

### Project initialization

- `nift init` now has one obvious default: create and build the standard HTML starter.
- Added `--ext=.ext` for generic projects. HTML/HTM/PHP use the HTML-family starter (including Nift `$[title]` metadata); other extensions use a format-neutral direct-content starter. The selected extension remains the default content and output extension for the new project.
- Removed the old positional extension form (`nift init .html`) and the `init-html` command. Both now fail with explicit migration diagnostics rather than remaining compatibility aliases.

### Platform targets

- Added `--target=<platform>` with initial targets for `vercel`, `netlify`, `amplify`, `azure`, `firebase`, `render`, `cloudflare`, `github-pages`, and `supabase`.
- Target presets currently accept `.html` and `.htm` and reject runtime-oriented combinations such as `--target=vercel --ext=.php` rather than producing a misleading static artifact. Generic `nift init --ext=.php` remains supported for PHP-capable hosting.
- Vercel emits the static Build Output API layout under `.vercel/output/static/` with `config.json`; Amplify emits its static deployment bundle under `.amplify-hosting/static/` with `deploy-manifest.json`. The other targets retain `public/` and add only useful provider configuration. GitHub Pages deliberately requires no provider file, while Supabase is an integration-only target that keeps ordinary Nift output because Supabase supplies backend services rather than a static frontend artifact.
- Target initialization does not authenticate, create provider projects, provision runtime services, configure DNS, or choose how remote CI installs Nift. Provider functions/APIs remain ordinary platform features beside Nift's build-time output.
- Added focused local init-target coverage and a native Linux/macOS/Windows GitHub Actions matrix; the completed 4.0.2 initializer/target contract is green on all three runner families. The independent `nift-regression-suite` carries the matching externally observable initializer contract and is green as well. This proves the generated project/scaffold contract across those environments; it does not claim every provider has been end-to-end deployed before release.

### Documentation

- Added a maintained target matrix in `docs/PLATFORM-TARGETS.md` and provider-specific website guides covering generated files, deployment boundaries, functions/runtime options and official platform configuration.
- Migrated maintained hardening/regression harnesses to the new zero-argument HTML initializer while retaining tests for the deliberate removal diagnostics.

## v4.0.1

Nift 4.0.1 strengthens the v4 model of checked, dependency-aware website composition. The headline addition is project contracts: project-wide JSON-backed values that use the existing `$[...]` syntax while participating in Nift's dependency and incremental-build guarantees. The release also removes unnecessary template boilerplate for tracked files that do not need a separate template.

### Project contracts

- Added config-declared project contracts. `config.contracts` maps stable project-wide namespaces to JSON sources, so a project can declare a contract such as `routes` once and use values such as `$[routes.users.list]` throughout templates.
- Contract sources are loaded lazily through Nift's existing immutable JSON machinery. An output that references a contract tracks both the contract source and `.nift/config.json`, so edits and contract remapping participate in incremental invalidation.
- Contract namespaces are reserved project-wide. `@json`, loop variables, and other bindings cannot shadow or overload a configured contract name; ambiguous precedence is rejected instead.
- Missing or malformed contract sources, missing members, invalid declarations, namespace collisions, and unsafe contract paths fail with controlled diagnostics.
- Added focused and standalone behavioral-contract coverage for lazy loading, source/config invalidation, remapping, parameter interpolation, control flow, collision rules, path safety, and failure behavior.

### Simpler tracked entries

- Tracked entries may now omit `template`. Nift then parses the content file itself as the top-level source, which is useful for CSS, JavaScript, standalone HTML, and other files that do not benefit from an identity template.
- Historical `"template": ""` entries remain compatible, and ordinary `@content`-based templates are unchanged.
- New project scaffolds no longer create unnecessary identity CSS/JavaScript templates.
- Added focused compatibility coverage for omitted templates, explicit empty templates, switching between real and template-less entries, and dependency cleanup.

### Reliability and development evidence

- Project contracts were developed as explicit behavioral guarantees rather than only happy-path examples, with regression/adversarial coverage for the failure and incremental-build semantics above.
- Nift's checkpoint process now explicitly requires relevant handover material and public Battle Tested/reliability claims to be reconciled when protected behavior or testing evidence changes.
- The public documentation now separates the general contract philosophy, generic Project Contracts mechanism, and route-contract pattern, while keeping Nift route contracts distinct from deployment/runtime routing systems such as Vercel routes.

## v1.0.42

- Textual directive parameters now support single-pass `$[...]` interpolation for `@input`, `@dep`, `@path`/`@pathtofile`, `@json` source/schema paths, `@getenv`, and `@ent`. Binding names and control-flow grammar remain static; substituted `@...` or `$[...]` text is data and is never recursively parsed.
- Dynamic parameter-selected inputs, dependencies, requirements, and JSON sources participate in the existing incremental and transactional contracts.
- Added an independent 73-check parameter-interpolation contract covering scalar types, escaping, lexical scope, injection boundaries, path safety, A-to-B dependency replacement, and failed-build recovery.

- Renamed the embedded standalone minifier project to **Minify++**. Its standalone executable is `minify`; Nift's opt-in `minify-exts`/`minify` build contract is unchanged.

- Memory-performance checkpoint for large tracked projects.
- Replaced the three node-based `unordered_set<string>` validation tables used while loading `tracked.json` with compact post-parse sorted validation. Duplicate names and derived content/output collisions remain rejected, while temporary validation memory is substantially lower.
- Releases the raw `tracked.json` source buffer before derived-path uniqueness validation so the two largest temporary allocations do not overlap.
- On the deterministic 10,000-page modified-mode fixture, peak RSS fell from roughly 13 MiB in v1.0.41 to roughly 10.5–11.5 MiB depending on the build case, bringing the rewrite back to the retained stripped-Nift 10k memory range.
- Added `benchmark-memory-10k`, with a deliberately conservative 16 MiB peak-RSS regression guard on Linux.

## v1.0.41

- Continued the 10,000-page performance recovery after the v1.0.40 O(n²) tracking-loader fix. Incremental metadata containment checks now cache canonical safety at the parent-directory level and perform the expensive full canonical check only for symlink leaves. This preserves the symlink-retargeting safety invariant while avoiding repeated canonicalisation of every ordinary content/template file.
- Reused each page-info modification timestamp while checking its dependencies instead of restatting the same page-info file for every dependency.
- Added `benchmark-10k`, a reproducible full/no-op/single-page/shared-template benchmark fixture alongside the existing tracked-loader scaling guard.
- Embedded Minify++ is synchronized to standalone Minify++ 1.0.5; the Nift integration still consumes it only through the public Minify++ API and remains opt-in through configured minification extensions.
- On the development host, the 10k modified-mode checkpoint measured roughly 0.21–0.26 s median full builds, 0.09–0.10 s no-op incremental checks, 0.09–0.11 s single-page updates and 0.31–0.35 s rebuilds after a shared-template change across the final profiling runs. These are checkpoint measurements, not portable guarantees.

## v1.0.40

- Restored near-linear tracked-project loading by replacing repeated duplicate/collision scans in `load_tracking()` with indexed `unordered_set` validation for names, derived content paths and derived output paths. This fixes the 10,000-page O(n²) regression introduced by safety validation.
- Added `test-tracking-scaling`, a synthetic 2k/10k project-open benchmark with a scaling-ratio guard so quadratic tracking validation cannot silently return.
- Began a dedicated incremental-performance pass. The remaining no-op/single-page gap is now isolated from project loading and points primarily at per-page metadata/dependency validation.

## v1.0.39

- Embedded Minify++ updated exactly to standalone Minify++ 1.0.3, including its new non-JS idempotence gate and larger JavaScript/JSX adversarial corpora.
- Nift integration continues to consume Minify++ only through the public `<minify/Minify.h>` API.
- Website dark-mode palette rebalanced from residual navy/teal surfaces toward near-black graphite cards/chrome with brighter emerald/lime Nift accents.

## v1.0.38

- Continued embedding Minify++ through its standalone public API; embedded transformation behavior remains aligned with Minify++ 1.0.1.
- Nift documentation now delegates detailed minifier correctness evidence to Minify++ while retaining integration/config/incremental safety coverage.
- No change to the safe `nift minify` contract: sibling `.min.*` output by default, explicit `-i` / `--in-place` replacement.

## v1.0.37

- Renamed the independent embedded minifier project to **Minify++**. The embedded project now lives under `minifypp/`, exposes `<minify/Minify.h>`, uses the `minify` namespace, and builds the standalone `minify` CLI.
- Nift continues to expose `nift minify` as a convenience command while consuming Minify++ only through its public library API.
- Minify++ remains non-destructive by default (`file.js` -> `file.min.js`) with explicit `-i` / `--in-place` replacement.
- Expanded Minify++'s generated executable JavaScript semantic corpus to 7,407 programs and JSX/TSX syntax/idempotence corpus to 140 programs.
- Fixed JSX-expression recognition of TSX generic arrows such as `<T,>(x:T) => ...`, which could otherwise be mistaken for nested JSX.

## v1.0.36

- Re-architected the minifier as a self-contained embedded subproject under `minifypp/`, with its own public include tree, implementation, private JSON parser, standalone CLI, Makefile and test entry points. Nift now consumes the minifier only through its public library API.
- Changed `nift minify file.ext` to the safe default `file.min.ext`; added `-i` / `--in-place` for explicit source overwrite.
- Added standalone CLI regression coverage for default sibling output, in-place mode, malformed transactional failure and unknown options.
- Expanded the executable JavaScript semantic differential matrix from 3,363 to 4,705 programs.
- Expanded the generated JSX/TSX syntax/idempotence corpus from 90 to 110 programs.
- Added `ARCHITECTURE_RULES.md` as a concrete design-review checklist for the stripped rewrite.
- Minifier format remains 1.0.

## v1.0.35

- Continued hostile minifier testing; minifier format remains 1.0.
- Expanded the executable JavaScript semantic differential matrix from 1,707 to 3,363 programs.
- Expanded the generated JSX/TSX syntax/idempotence corpus from 67 to 90 programs.
- Fixed generic JSX tags whose type arguments contain function types such as `<Comp<(x:number)=>string> ... />`; the `>` in `=>` is no longer mistaken for a generic closer.
- Added deeper async/generator/class-returned JSX, generic type arguments, regex-heavy expressions and modern JavaScript statement/regex combinations.
- All 19 focused Nift source-tree targets remain green.

## v1.0.34

- Continued hostile minifier testing while keeping minifier format version 1.0.
- Reworked the generated JavaScript semantic harness to batch Node execution while still minifying every source independently.
- Expanded executable JavaScript semantic coverage from 783 to 1,707 programs.
- Expanded the generated JSX syntax/idempotence corpus from 44 to 67 programs.
- Added modern CSS container/layer/:has()/nesting coverage, HTML template/textarea/raw-module-script coverage, and additional XML/SVG namespace/entity/CDATA/text preservation cases.
- Kept all existing JavaScript, JSX, HTML, CSS, JSON, XML and SVG minifier gates green.

## v1.0.33

- Continued hostile minifier testing; minifier format remains 1.0.
- Expanded the executable JavaScript semantic differential matrix from 591 to 783 programs.
- Expanded the generated JSX syntax/idempotence corpus from 24 to 44 programs.
- Fixed JSX-root detection when regular-expression character classes contain `<` or `>` characters.
- Added harder generic JSX component types, nested JSX-returning functions/classes, nullish/optional-call boundaries, regex-heavy expressions and nested attribute objects.

## v1.0.32

- Continued hostile minifier testing while keeping minifier format version 1.0.
- Added a generated JSX syntax/idempotence corpus validated against `tsc --noCheck --jsx preserve`.
- Fixed nested JSX after expression-prefix keywords such as `return` inside JSX expression blocks.
- Fixed generic JSX component tags such as `<Component<number> ... />`, whose generic `>` previously terminated the tag scan early.
- The JavaScript executable semantic matrix remains green at 591 programs.

## v1.0.31

- Continued hostile JavaScript minifier semantic testing; minifier format remains 1.0.
- Fixed regex classification after labelled blocks nested directly beneath control statements such as `if (x) label: {}`.
- Expanded the generated executable JavaScript semantic matrix to 591 programs while retaining division counter-cases.

## v1.0.30

- Continued hostile semantic testing while keeping minifier format version 1.0.
- Fixed direct function-expression and async-function-expression division being mistaken for regex syntax after the function body.
- Fixed regex-statement detection after `catch { ... }` without a catch binding.
- Expanded the generated Node semantic matrix from 222 to 379 executable programs with harder Unicode/escaped regexes, catch-without-binding, static blocks, labelled loops and function-expression counter-cases.

## v1.0.29

- Continued hostile semantic testing of the integrated minifier; minifier format remains 1.0.
- Expanded the generated JavaScript before/after semantic matrix from 143 to 222 executable programs.
- Fixed regex-literal detection after labelled blocks without biasing ternary/object-literal braces toward regex parsing.
- Added permanent labelled-block regex and ternary-object division counter-regressions.

## v1.0.28

- Continued hostile semantic minifier testing; no new minifier defect was found in this pass and minifier format remains 1.0.
- Expanded the generated Node differential matrix across do/while, try/finally, async and generator function declarations, default/derived class declarations, nested class declarations, and matching function/class-expression division counter-cases.

## v1.0.27

- Continued semantic stress testing of the integrated minifier; minifier format remains 1.0.
- Fixed the mirror-image JavaScript class ambiguity: regex literals after class declarations and division after class expressions now remain distinct.
- Added direct and Node differential regressions for anonymous/named class-expression division while retaining class-declaration regex coverage.

## v1.0.26

- Continued hostile semantic testing of the integrated minifier while keeping minifier format version 1.0.
- Fixed JavaScript regex-statement detection after class declarations without breaking object-literal division after `}`.
- Added a generated Node semantic corpus that combines block/class/function/control-flow endings with several regex literal forms and explicit division counter-cases.
- Expanded permanent minifier regressions for class-declaration regexes, including regex character classes that contain comment-looking characters.

## v1.0.25

- Continued hostile minifier semantic testing while keeping the minifier format version at 1.0.
- Fixed JavaScript regex-statement detection after statement blocks, function declarations and try/catch blocks, plus `for await (...)` control parentheses.
- Added direct and Node semantic differential regressions for those regex-vs-division boundaries, including object-expression division to guard the opposite interpretation.
- Expanded JSX/JavaScript hostile coverage without changing the public minification configuration.

## v1.0.24

- Kept the minifier format version at 1 (documented as 1.0) while pre-release hardening continues.
- Fixed JSX expressions containing nested JSX (including JSX-valued attributes) being routed through the plain JavaScript scanner and rejected. Nested JSX regions are now balanced and recursively handled by the JSX-aware path.
- Added permanent nested-JSX regression coverage and an executable JavaScript semantic-differential smoke test against Node when Node is available.

## v1.0.23

- Hardened the standalone/integrated minifier after another hostile semantic pass.
- Fixed JSX root detection misclassifying compact JavaScript comparisons such as `a<b&&c>d` and generic-looking expressions such as `foo<Bar>(x)` as JSX.
- Preserved required token boundaries around non-ASCII JavaScript/CSS identifiers such as `const π = 3`.
- Fixed HTML raw/preformatted close-tag matching so prefixes such as `</scriptx>` and `</prex>` do not terminate `<script>`/`<pre>` regions.
- Preserved XML processing-instruction data verbatim because PI whitespace is application-defined.
- Replaced naive JSX `{...}` brace matching with a JS-aware scanner that skips strings/templates, line/block comments and regular-expression literals, preventing braces inside those constructs from terminating JSX expressions.
- Hardened persisted minifier semantics while keeping the pre-release minifier format version at 1.0.
- Added Node differential execution checks during the hostile pass across ASI, regex/division, Unicode identifiers, templates, optional chaining, private fields, BigInt, labels and empty statements.

## v1.0.22

- Integrated the standalone minifier into tracked builds. Project-wide `config.json` may define `"minify-exts": [".html", ...]`; tracked entries may override that decision with `"minify": true` or `"minify": false`.
- Added project-independent `nift minify <files...>` for in-place minification of supported files anywhere the process can read/write.
- Supported minifier formats are final web artifacts: HTML/HTM, CSS, JavaScript (JS/MJS/CJS), JSX, JSON, XML and SVG. TypeScript/TSX/SCSS remain intentionally outside the minifier.
- Minification is transactional with rendering: a minifier error occurs before output/page-info are committed, preserving the last successful build.
- Page metadata now records effective minification state and a minifier format version so changes to configuration or future minifier semantics can invalidate incremental output safely.
- Added focused persistence/concurrency/failed-build-state coverage and integrated-minification coverage, plus additional ruthless black-box regressions.
- Hardened JSX attribute scanning for comparisons and nested expressions inside `{...}`.

## v1.0.21

- Ruthless post-feature hardening pass across JSON Schema, JSON bindings, control flow, sorting, loop metadata, internal `reqs`, and path/dependency handling.
- Fixed `@dep(...)` accepting parent-traversal paths outside the Nift project. `@dep` now applies the same project-containment boundary expected of project-local build inputs and stores the normalized project-relative dependency.
- Tightened concrete `@path(...)` path handling to reject paths outside the Nift project, matching its documented project-local contract.
- Expanded direct JSON Schema smoke coverage for supported shape validation, bounds, type unions, composition edge cases, boolean subschemas, local JSON Pointer escaping, invalid schema shapes, and bounded recursive references.
- Expanded parser/integration coverage for JSON Schema edge cases, empty/nested/sorted loops, scalar truthiness, object-key sorting, malformed sort clauses, corrupted/legacy `reqs` metadata, missing tracked-output requirements, and repair-on-rebuild semantics.
- UBSan build plus the ruthless adversarial extension completes without sanitizer findings.


## v1.0.20

- Added internal page `reqs` metadata populated automatically by ordinary `@path(...)`. Incremental/status checks treat a missing required path as a rebuild reason, but do not treat modification of a requirement as a rebuild reason. A missing req never aborts before rendering: `build-updated` runs the normal page build, allowing changed source to remove/fix the reference; if the reference remains invalid, the ordinary `@path` parser error is reported.
- Reqs have no public directive or sidecar format: they are an implementation detail of project-aware path correctness.

## v1.0.18

- Added optional JSON Schema validation to `@json(path, binding, schema)` using a documented Draft 2020-12-compatible subset. Schema files are project-bound, cached like other JSON inputs, and automatically participate in dependency-aware rebuilds.
- Added lexical `loop` metadata for `@for`: `$[loop.index]`, `$[loop.index0]`, `$[loop.first]`, `$[loop.last]`, and `$[loop.length]`. The name `loop` is reserved so user bindings cannot collide with the built-in metadata object; nested loops restore the outer metadata on exit.
- Added stable, non-mutating loop ordering with `@for(item : items by item.field asc)` and `desc`. Sort keys must be consistently numeric or consistently string-valued; invalid/missing/mixed keys fail explicitly rather than coercing.
- Added a dedicated JSON Schema C++ smoke suite and expanded JSON-binding, control-flow, and adversarial regression coverage for schema dependencies, validation failures, sorting, metadata scoping, and reserved-name collisions.

## v1.0.17

- Added `<`, `<=`, `>` and `>=` to `@if` conditions. Numbers use numeric ordering and strings use lexicographic ordering. Ordering requires both operands to have the same comparable type; Nift does not coerce between JSON types.
- Expanded control-flow tests for all four ordering operators, path-to-path ordering, operator text inside quoted strings, and invalid mixed/non-orderable comparisons.

## v1.0.16

A focused control-flow indentation correction.

- Multiline `@for` and `@if` block bodies now treat indentation inside `{...}` as source formatting rather than extra output indentation.
- Rendered block content aligns to the directive insertion point, matching `@input`/`@content` indentation semantics.
- Nested control flow composes indentation from the current insertion point while preserving relative indentation inside the block.
- Inline control-flow directives align repeated multiline output to the actual insertion column.
- Added direct control-flow smoke coverage plus regression/adversarial coverage for loops, conditions, `else`, nested blocks and `@input` inside loops.

## v1.0.15

A ruthless regression/source-audit release focused on correctness under hostile state and incremental edge cases.

- Hardened tracking/path validation, including duplicate derived output/content collisions.
- Prevented destructive `track`, `cp` and `mv` collisions with existing untracked files.
- Made user dependency sidecars participate correctly in invalidation and page lifecycle operations.
- Upgraded dependency hashing from 32-bit to 64-bit FNV-1a after constructing a real 32-bit collision reproducer.
- Preserved sub-second filesystem timestamps for modified-mode incremental checks.
- Rebuild when tracked metadata such as title/template/content/output mapping changes.
- Hardened watch reconciliation for missing directories, corrupt state and name collisions.
- Added lexical scoping for JSON bindings declared inside control-flow blocks.
- Tightened JSON grammar/Unicode handling and duplicate-key rejection.
- Tightened config/tracking validation and CLI command arity.
- Added compiler-generated header dependencies to the Makefile.
- Expanded adversarial regression coverage substantially.

## v1.0.14

### Structured JSON control flow

- Added `@if(condition){...}` with ordinary `else if (...) {...}` and `else {...}` chains.
- Added `@for(item : array){...}` for JSON array iteration.
- Added `@for((key, val) : object){...}` for JSON object iteration.
- Conditions support JSON/page-metadata truthiness, `!value`, `==` and `!=` scalar comparisons.
- Loop values remain full JSON documents, so member/index access can be chained arbitrarily with `$[...]`.
- Loop bindings are lexical to the loop body and nested loops can safely shadow and restore JSON bindings.
- Loop variables cannot use built-in metadata names such as `title` or `name`.
- Object iteration preserves the JSON document's stored member order.
- Unselected `@if` branches are not parsed, so build-time effects such as `@input`/`@dep` occur only in the selected branch.
- Control flow driven by `@json` remains dependency-aware because the JSON source file is already recorded as a page dependency.

### JSON/cache lifecycle

- Site-wide JSON documents loaded with `@json` remain immutable and shared through the per-build JSON cache across page workers.
- Project config and tracking state remain loaded once into native project structures rather than being reparsed/exposed as implicit template JSON bindings.
- Previous page-info JSON is intentionally not preloaded into template scope because it is build-state that may be absent or stale before rendering.
- Expanded the black-box regression baseline to 363 assertions/tests, including adversarial structured-control-flow coverage.

## v1.0.13

### Structured JSON data in templates

- Added `@json(path, name)` to bind a project JSON file to a page-scoped name.
- Added arbitrary chained JSON access through metadata-style expressions such as `$[site.example[3].deep.items[0].name]`.
- JSON bindings are visible through nested `@input(...)` calls because inputs share the current page render context.
- Strings, numbers, booleans and null values render directly; rendering an object or array without selecting a member/element is an informative build error.
- Missing members, invalid/out-of-range indices, malformed JSON, invalid/duplicate aliases, missing files and project-path traversal produce source-aware errors.
- `@json` files are recorded automatically as page dependencies and participate normally in modified, hash and hybrid incremental builds.
- Parsed JSON documents are cached once per build and shared immutably across page workers.
- Expanded the deep regression suite from 279 to 304 assertions/tests; full suite passes.

## v1.0.12

### Simplified comments

- Removed parsed block comments from the language.
- `@#-- ... --#` is no longer recognized as a special parsed-comment form.
- Nift comments are now consistently non-executing: `<#-- ... --#>` for raw multiline comments and `@# ...` / `@// ...` for raw single-line comments.
- Normal HTML `<!-- ... -->` comments remain part of generated HTML.
- This removes surprising “commented text still executes” behaviour and simplifies the parser.

## v1.0.11

### Preformatted indentation compatibility

- Fixed indentation leaking from an `@content`/`@input` insertion point into `<pre*>` block contents.
- Insertion now preserves stripped Nift's rule: normal lines inherit the caller's indentation, while newlines inside a preformatted block do not receive template indentation.
- The fix applies equally to tracked content and recursively parsed input files.
- Added focused regression coverage for `<pre class="...">` and ordinary `<pre>` blocks through both `@content` and `@input`.

## v1.0.10

### Parsed tracked content compatibility fix

- Fixed a fundamental parser regression where `@content` appended tracked content as raw text instead of parsing it as Nift source.
- Nift expressions inside tracked content now work as intended, including `@path(...)`, `@input(...)`, `$[...]`, `@getenv(...)`, `@ent(...)` and `@dep(...)`.
- Tracked content now participates in the parser input stack so content/input recursion is detected cleanly.
- Added focused regression coverage for expressions and nested inputs inside tracked content.

## v1.0.9

### Installation and Makefile portability

- Added `make install` and `make uninstall`.
- Added conventional `PREFIX`, `BINDIR` and `DESTDIR` overrides for Unix packaging and custom installs.
- Unix-like systems install to `/usr/local/bin` by default.
- Windows GNU Make builds use an `.exe` target and default to a per-user Nift directory under `%LOCALAPPDATA%`.
- Removed the hard-coded `/tmp` path from the standalone JSON test; test binaries now live under the local `.build/` directory and are removed by `make clean`.

This file records the development history of the current C++ implementation. It began as a clean implementation of stripped Nift behaviour and progressively became the primary replacement candidate.

## v1.0.8

### Presentation and repository polish

- Replaced the development-oriented README with a public-facing GitHub README covering Nift's purpose, quick start, templating model, incremental builds, commands, project structure, performance, testing and contribution guidance.
- Redesigned `nift about` as a proper project introduction with terminal colour, a compact Nift wordmark, a short description and the official `https://nift.dev` address.
- Added `about` to `nift commands`.
- Added this release history.

## v1.0.7

### Performance replacement-candidate pass

- Parallelised incremental `build_reasons` analysis used by `build-updated` and `status`.
- Replaced expensive filesystem-resolving relative-path operations on hot project paths with lexical path operations.
- Added bounded dependency-hash caching and per-build hash refresh deduplication.
- Reduced repeated hashing/writing of shared dependencies.
- Optimised hot page-info JSON serialization.
- Improved renderer hot paths and shared raw-source file reads without caching rendered partial output.
- Restored negative `build-threads` multiplier semantics.
- Ruthlessly optimised the standalone JSON implementation:
  - compact flat object storage instead of allocation-heavy tree maps;
  - faster common string parsing;
  - lower successful-parse diagnostic overhead;
  - streaming loading for large `tracked.json` arrays;
  - fewer temporary allocations.
- Reduced peak memory substantially on the 10,000-page development fixture.
- Reached parity with or outperformed stripped v0.9 across the principal 10,000-page modified/hash benchmarks used during development.
- Kept the deep regression suite green.

## v1.0.6

### Plain `build-auto` logs

- Added an explicit scoped plain-output mode to the console layer.
- Removed ANSI colour sequences from `.nift/build-auto.log`, including output emitted by build worker threads.
- Preserved normal colour in the interactive `build-auto` control banner.

## v1.0.5

### Quieter `build-auto`

- Removed empty `not-tracking` output from successful `info` queries.
- Redesigned `build-auto` as a quiet continuous mode.
- Added immediate `q` to quit on interactive terminals.
- Added `.nift/build-auto.log` for meaningful build output.
- Changed the log writer to overwrite the file only when its contents actually change.
- Kept non-interactive `build-auto` suitable for CI/test harnesses.

## v1.0.4

### Status and inspection output

- Limited elapsed-time output to finite build commands instead of printing it for every command.
- Redesigned `status` as a dry-run incremental analysis similar in spirit to `git status`.
- `status` now reports which pages need rebuilding and why without modifying outputs or page metadata.
- Added compact grouping for large fan-out status results.
- Redesigned `info`, `info-all`, `info-names`, `info-tracking` and `info-watching` around structured JSON-style output.
- Added syntax colouring for interactive JSON output.
- Made redirected inspection output strict plain JSON for scripting.

## v1.0.3

### Safer project creation

- Prevented `nift init` from running inside an existing Nift project.
- Moved the existing-project check before all filesystem mutations.
- Preserved support for initialising Nift inside an ordinary non-empty directory.

## v1.0.2

### Build summaries and explanations

- Added accurate built/up-to-date/failed result accounting.
- Added rebuild-reason reporting to `build-updated`.
- Added concise successful page counts to full and targeted builds.
- Added elapsed-time summaries to finite build commands.
- Added anti-spam grouping for large rebuild sets.
- Reserved the 📦 emoji for the single final successful build summary instead of printing it per page.
- Changed incremental builds to queue only pages that actually need rebuilding.

## v1.0.1

### Real-project compatibility fixes

- Allowed bare parameterised function names such as prose `@input` to remain literal text while preserving errors for malformed actual calls.
- Fixed compatibility with read-only `.info.json` files produced by stripped Nift by making metadata writable only when required and restoring its read-only state.
- Verified the rewrite against an early real Nift documentation-site redesign.

## v1.0.0

### Initial architecture-compatible rewrite

- Reimplemented stripped Nift in modern C++17 while retaining a familiar multi-file architecture.
- Added separate project, parser, watch, filesystem, CLI and build-progress components rather than a single translation unit.
- Added a standalone human-readable JSON implementation with `Document& operator[]` and explicit JSON value types.
- Implemented multithreaded builds.
- Implemented modified, hash and hybrid incremental modes.
- Implemented tracked pages, user dependencies, recursive directory dependencies and watch state.
- Implemented the stripped templating surface including `@content`, `@input`, `@path`, `@dep`, `@getenv` and `@ent`.
- Added structured parser/build diagnostics with tracked name, source path, line/column and source context where available.
- Added TTY-aware colour and cleaner command output.
- Added delayed build-progress reporting so fast builds remain silent while longer builds show progress.
- Reached full compatibility with the then-current 280-assertion deep regression suite.

---

The rewrite version is intentionally separate from Nift's public product version while the replacement implementation is being evaluated.
