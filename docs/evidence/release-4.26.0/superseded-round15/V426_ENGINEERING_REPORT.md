# Nift v4.26 — Expanded engineering report (Rounds 1–8)

## Functionality matrix

| Area | Status |
|---|---|
| v4.25 local orchestration/cache/exclusions/sets/external inputs/persistent toolchain probes/content deps | Implemented + tested |
| Workspaces, project overrides, `^task`, filters, JS adapter | Implemented + tested |
| Affected-task selection, automatic worktree sharing | Implemented + tested |
| Native remote cache, self-hosted server, policies, TLS/auth, signing, corruption repair | Implemented + tested; namespace-scoped grants added |
| Remote batch existence/query + packed upload/download, memoized existence, bounded parallel upload | Implemented + tested (20,000-object fixture) |
| Watch mode (dependency-aware foreground polling, debounce, dynamic files, config reload, output-loop prevention) | Implemented + tested |
| Persistent services (readiness, timeout, logs, process-tree cleanup, crash propagation, resources) | Implemented + tested (POSIX; Windows explicit unsupported) |
| Strict/passthrough/secret environment policies | Implemented + tested |
| `nift projects`/`graph`/`explain`, tags/visibility/boundary rules/cycle policy | Implemented + tested |
| Polyglot adapters (JS/Rust/Python/Go/CMake/.NET/Maven/Gradle/sbt/Sphinx/MkDocs/Doxygen) | Implemented + tested (Rust/Python/Go integration; manifest parsers for others) |
| Dynamic task expansion/test splitting (`expand.items`/`fromFiles`, aggregate) | Implemented + tested |
| Dependency-closed workspace pruning | Implemented + tested |
| Linux `strace` filesystem auditing and suggestion-only inference | Implemented + tested (Linux; other platforms diagnostic) |
| Toolchain `required`/`expect` validation | Implemented + tested |
| Self-hosted distributed coordinator + native worker, scoped tokens, lease fencing, artifacts, fallback | Implemented + tested locally (multi-worker, lease expiry, auth scopes) |
| Optional MCP stdio server (read-only tools, gated `nift_run`) | Implemented + tested |
| Profiling/trace, restore optimization, cache compatibility | Implemented + tested |
| Hosted Linode cross-machine/website certification | BLOCKED — no Linode credentials available this session |
| Cross-platform Windows/macOS/FreeBSD/ARM/32-bit certification | NOT RUN this session |
| Round 7–8: dependency modes/observed contracts, persistent file hashes, external manifests, lockfile slices, stable split ids/`splitTests`, JS lockfile pruning, Make/Ninja/Nift/custom adapters, graph HTML, changed-input diagnostics, distributed worker heartbeat/token binding/secret locality | Implemented + tested locally (see `V426_ROUNDS_7_14_REPORT.md`) |
| Independent external reviews | NOT PERFORMED (self-review/subagent review only) |

## Security hardening (independent review of Round 1 findings)

1. **Namespace-scoped authorisation confirmed missing in Round 1 server and fixed.** Both `tools/remote_cache_server.py` and `tools/distributed_coordinator.py` now support `--grant TOKEN:ROLE:PROJECT[,PROJECT...]` with role capabilities and fnmatch namespace patterns. Authorisation includes the request namespace; read/write separation is enforced. Tested: token scoped to team-a cannot read/write team-b (non-strict fallback and strict failure), read token cannot write, client token cannot register/poll workers, worker token cannot submit jobs, project-scoped tokens cannot cross projects.
2. **Unsigned remote artifacts bypassing required signing through local cache fixed.** Local cache manifest restoration now verifies signature when `task-remote-cache-sign-required` is set; local publication signs when required; unsigned local manifests are rejected as untrusted provenance; unsigned remote manifests rejected. Tested.
3. **Server-side signature verification added** (`--signing-key-env`, `--require-signature`) using matching HMAC-SHA256 canonical payload; wrong signing key rejected server-side and client-side.
4. **Credentials:** env-supplied tokens passed via mode-0600 curl config, redacted from transport diagnostics; URL userinfo rejected; tests assert tokens do not appear in JSON diagnostics/reports.
5. **TLS:** HTTPS certificate verification via curl/system CA or configured CA; wrong/no CA rejected (tested with self-signed certificate).
6. **Transfer safety:** object SHA-256 verified on upload and download; manifest schema/key/platform/command/config/output validation; unsafe/escaping/private output paths rejected; artifact and pack size limits; truncated/corrupt transfers rejected; packed objects individually digest-verified; atomic publication; conflicting manifests 409; stale coordinator leases 409; corruption repair verified.
7. **Local cache trust boundary:** cache objects immutable and never hardlinked; FICLONE COW reflinks only; local clean/prune never deletes remote data; remote administrative deletion not exposed.

## Correctness evidence

- v4.26 suite: **608 checks passed, 0 failures** (491 in the Round 1–6 checkpoint; see updated log) (`tests/v426_task_runner.py`, `make test-v426-task-runner`), covering Round 1 plus watch, services, strict env/secrets, queries, boundaries, adapters, expansion, pruning, audit, required/expect toolchains, distributed multi-worker/fallback/lease fencing/auth scoping and MCP.
- v4.25 suite: **718 checks passed, 0 failures**.
- Portable cross-platform suite: **95 checks passed, 0 failures** on Linux.
- `commands_smoke.sh`, `config_validation.sh`, version consistency: pass.
- Website correctness/state compatibility: pass (see website report).
- Legacy cache bidirectional compatibility: pass.
- Note: tests run sequentially as separate invocations; concurrent tests include 16/32 worktrees, remote concurrent publication/conflicts, service cleanup, cancellation and lease expiry.

## Real-world performance results (local host; not Linode-certified)

**Migration artifact inventories** (actual populated outputs from Disney campaign migration copies; full restore after deleting outputs/state; `round6_benchmarks.json`):

| Fixture | Files | v4.25 restore | v4.26 restore | v4.26 selective 1-file repair |
|---|---:|---:|---:|---:|
| Newton agent | 622 | 0.063 s | 0.046 s | 0.024 s |
| MaterialX agent | 729 | 0.058 s | 0.045 s | 0.030 s |
| Smithy4s agent | 155 | 0.027 s | 0.019 s | 0.014 s |
| Disney OSPO agent | 13 | 0.006 s | 0.009 s | 0.007 s |
| OpenUSD public tree (6948 files, 98 MB) | 6948 | 0.743 s | 0.374 s | 0.194 s |

**External fingerprinting + persistent toolchain workflow** (staged Python tree-hash script + repeated raw probe vs native `externalInputs` + persistent named toolchain on the same available fixture trees):

| Fixture | Files / bytes | v4.25 staging | v4.26 native cached hit | Ratio |
|---|---:|---:|---:|---:|
| Newton-like (OpenUSD guide tree) | 239 / 15.9 MB | 0.074 s | 0.023 s | 3.18× |
| MaterialX-like (`mx-v1396`) | 20 / 1.1 MB | 0.059 s | 0.008 s | 7.17× |
| OpenUSD-like (CERN ROOT sources) | 1706 / 30.8 MB | 0.122 s | 0.038 s | 3.19× |

Historical 4-vCPU Linode targets (Newton staging 5.7 s, OpenUSD restore 8.66 s, etc.) were not re-measured on equivalent dedicated hardware or full external datasets/venvs; these local results are not claimed as equivalent hosted certification. The migration repositories were not modified; full publish workflows require upstream `/data` Sphinx/USD/Warp environments unavailable in this session.

**CERN Open Data publication/verification (`dependsOnContent`)**: actual `cern-opendata-agent` copy + 27 MB compact corpus + docs fixture, candidate-built 31,671-page site, actual `scripts/verify.py` and deterministic publication digest:

| Scenario | Time | Verify task outcome |
|---|---:|---|
| v4.26 cold verify | 26.20 s | executed (24.18 s verify) |
| v4.26 digest command key changed, identical output | 1.96 s | verify **up-to-date** via `dependsOnContent` |
| v4.26 cached restore after deleting verify output/state | 2.01 s | verify **cache-hit**, 1 artifact restored |
| v4.25 cold verify | 26.44 s | executed (24.55 s) |
| v4.25 digest command key changed, identical output | 24.62 s | verify **executed** again (legacy `dependsOn`) |

Note: upstream `scripts/public_digest.py` uses parallel `xargs -P4` whose output order is nondeterministic; the local CERN benchmark used a deterministic sorted digest command in the isolated copy. The upstream migration repo was not modified.

**Task graph scaling** (`tasks --json` / single-root dry-run, candidate vs v4.25): 1/10/100/1,000/10,000/50,000 tasks — 50k list 6.99 s vs 6.30 s (more JSON fields), 50k dry-run 6.04 s vs 6.35 s; no algorithmic blowup.

**Remote packed transfers** (local loopback, one server, fresh local cache, 100/1,000/5,000/20,000 small files): cold publish 0.13/0.27/0.81/3.33 s; remote restore 0.037/0.147/0.777/3.53 s; 20,000 objects downloaded/verified in 3.53 s with zero command execution. Batch query/pack replaced 20,000 sequential HTTP requests with bounded requests; curl process-per-request remains (no persistent connection pool).

**Concurrent coding-agent worktrees** (shared auto worktree cache, 1/4/8/16/32 concurrent worktrees): wall 0.124/0.143/0.147/0.166/0.168 s, exactly one underlying execution in every case, all outputs valid.

**Competitive tools**: only GNU Make 4.4.1 and `/bin/sh` are installed; Ninja, Just, Turborepo and Nx are not installed and no pinned versions were fetched. Earlier local Make/sh comparison evidence is retained (`task_runner_v425_baseline_compare.json`); a full pinned Turborepo/Nx competitive refresh was not performed.

## Configuration/CLI reference

All keys/commands are documented in `docs/TASKS.md` (v4.26 sections) and the website Tasks documentation pages. Highlights: `--cache=local:rw,remote:r`, `--project/--projects/--all-projects`, `--affected`, `--profile/--trace`, `nift watch`, `nift projects`, `nift graph`, `nift explain`, `nift prune`, `nift worker`, `--audit-inputs/--audit-outputs/--infer-inputs`, `--distributed/--coordinator`, `task-environment-mode`, `task-coordinator-*`, `expand`, `boundaries`.

## Candidate commits and readiness

- Worktree: `/home/nick/Repositories/nift/v426-work/dev`, branch `v4.26-infrastructure`.
- Commits: `f95cba0e`, `5250a872`, `a3ec1787`, `5e410afc`, `114add25`, `43d6a086`, plus Round 2–6 docs/benchmark/evidence commit following `43d6a086`.
- Version metadata `4.26.0`; version consistency passes. No tag/push/merge/publication; installed v4.25 binary untouched.

## Remaining blockers/limitations

1. No Linode credentials (`~/.config/linode-cli` token empty); two-independent-machine remote certification and dedicated-host website 3% CI benchmarks remain outstanding. No cloud resources were created; no cleanup needed.
2. Windows/macOS/FreeBSD/ARM/32-bit compilation/packaging and cross-platform behavior of services/watch/distributed/audit not run; Windows persistent services explicitly unsupported, auditing Linux-only, distributed/remote require curl, reference servers require Python 3.
3. Independent architecture/security/website reviews by separate reviewers were not performed.
4. Watch mode is foreground polling (no OS event backend, services restart per cycle); distributed workers assume project source checkout and trusted hosts, no isolated per-task workspace sandbox, simple FIFO scheduling; no persistent HTTP connection pooling; lockfile slices/precise dependency invalidation, fingerprint manifests/Merkle acceleration and additional adapters remain future work.
5. Competitive Turborepo/Nx/Just/Ninja refresh not run; real Disney full publish/staging against original `/data` environments not run locally.


## Round 7–8 continuation addendum

- Test count updated: v4.26 suite **608 checks**, v4.25 suite 718, portable cross-platform 95; `test-jsonic` smoke/adversarial pass; commands/config/version checks pass.
- Implemented observed/audit/strict dependency modes, persistent file-hash cache, external fingerprint manifests and generator, package-lock v3 slice fingerprints, stable expanded identities/`expand.fromJson`, framework `splitTests`, JS lockfile/workspace pruning, Make/Ninja/Nift/custom declarative adapters, `graph --html`, changed-input diagnostics, and distributed worker scoping/token binding/lease heartbeats/secret-local enforcement.
- Website paired full-build time ratios remain ~1.00 (final 16-pair run 0.809 with host noise); final paired RSS evidence in `docs/evidence/release-4.26.0/website_rss_paired_r7_final.json`: baseline 9,276 KiB vs candidate 9,536 KiB (+2.8%). Release builds strip the CLI executable on GNU builds and trim speculative Linux executable mappings after trace initialization. Hosted Linode and cross-platform certification remain blocked; see `V426_ROUNDS_7_14_REPORT.md` for detailed limitations.
