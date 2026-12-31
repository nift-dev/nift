# Nift v4.26 — Rounds 7–14 report (advanced dependency intelligence, hardening and certification status)

## Scope delivered in this continuation

| Requirement | Status |
|---|---|
| Observed dependency modes (`declared`/`audit`/`strict`/`observed`), observation contracts, strict/audit validation, observed input invalidation | Implemented + tested on Linux (`strace`); unsupported platforms fail safely with explicit diagnostics |
| Persistent file-hash cache (ctime/change-time aware) | Implemented + tested |
| External fingerprint manifests (`manifest`/`manifestTrust`, generator command) | Implemented + tested (`validate`, `declared`, corrupt/tampered rejection) |
| Lockfile slice fingerprints (`lockfileInputs`, package-lock v3 workspace/dependency closure) | Implemented + tested (unrelated lockfile edits preserve other projects) |
| Stable expanded task identities (`task#slug`, collision hash), `expand.fromJson` | Implemented + tested |
| Framework-aware `splitTests` (pytest/jest/vitest/playwright/cargo defaults; explicit items for ctest/gtest/dotnet) | Implemented + tested (pytest split equivalence) |
| Workspace pruning: JS `package.json` workspaces + `package-lock.json` closure filtering, Cargo/pyproject/go.work selected-project rewrite | Implemented + tested for JS closure; metadata rewrite implemented |
| Adapter expansion: Make/Ninja/Nift website defaults, lint/fmt/docs/package scripts, custom declarative adapters | Implemented + tested |
| Graph HTML export (`nift graph --html=FILE`) and specific changed-input diagnostics | Implemented + tested |
| Distributed security: worker project scoping, token-bound worker identity, lease heartbeats/renewal, stale/duplicate completion rejection, secret-dependent tasks forced local, `distributed: false` opt-out | Implemented + tested locally |
| JSON duplicate-key rejection O(1) for large objects while keeping small-object parsing cheap | Implemented + tested; 50k-task graph scaling improved from ~7 s to <1 s (local) |
| Remote cache restore optimization | Packed/batched transfers retained; direct install rename optimization added; 20k tiny-file restore trade-off documented below |
| Website regression/correctness after parser/runner changes | Pass; paired benchmark and RSS evidence refreshed |
| Independent reviews, hosted Linode certification, cross-platform matrix | Blocked/not available (see limitations) |

## Correctness evidence

- `tests/v426_task_runner.py`: **608 checks passed, 0 failures** (includes new Round 7 distributed security/secrets, fingerprints/observed/splitting, lockfiles/adapters/HTML tests).
- `tests/v425_task_runner.py`: **718 checks passed, 0 failures**.
- `tests/v425_task_runner_crossplatform.py`: **95 checks passed, 0 failures**.
- `tests/commands_smoke.sh`, `tests/config_validation.sh`, `make test-version-consistency`: pass.
- `make test-jsonic`: JSON smoke + adversarial tests pass.
- Website 1000-page fixture: output tree equality true; paired full-build time ratio 0.809 in the final 16-pair run and ~0.99–1.00 in earlier series (host time-slice quantisation causes 32/65 ms median jumps). Final paired RSS evidence (`website_rss_paired_r7_final.json`): baseline median 9,276 KiB, candidate 9,536 KiB (**+2.8%**, within the 3% target). Earlier runs with unstripped/larger executable mappings were +3.4–10%; release builds now strip the CLI executable on GNU builds and trim speculative Linux executable mappings after trace-descriptor initialization. The website remains functionally isolated; ordinary builds make no network connections and do not initialize task infrastructure.

## Performance notes

- 50,000-task JSON listing/dry-run: custom flat hash duplicate-key detection avoids O(n²) rejection while small objects stay allocation-free; local measurements dropped from ~6.99 s to ~0.79 s (`tasks --json`) and ~6.04 s to ~0.47 s (single-root dry run). The benchmark is local-host evidence, not a hosted certification.
- Remote 20,000 tiny-file restore remains slower than local regeneration on the synthetic fixture (packed transfer ~3.5 s vs ~0.7 s regeneration); this is a documented trade-off of integrity-verified per-object restoration and local cache population. Medium/large artifact populations and local-cache hits benefit; packed download avoids per-object HTTP requests.
- Website generation uses the existing fast paths; the JSON parser optimization and task-runner additions do not initialize task infrastructure for website builds.

## Security/reliability fixes in this continuation

1. Coordinator worker tokens are restricted to granted projects; worker ids are bound to token digests; cross-token poll/complete/register attempts fail; stale and duplicate lease completion returns 409.
2. Worker lease heartbeat/renewal keeps long-running jobs owned; lost lease prevents publication.
3. Secret-dependent tasks are never dispatched to workers (`distributed-local-secret`); `distributed: false` provides explicit local-only opt-out.
4. External manifests reject unsafe/escaping paths and validate manifest digests; observed/strict/audit modes fail closed when tracing is unavailable or incomplete.
5. File hash cache records ctime/change-time, mode, device and inode (Windows change time/attributes) so same-size/mtime-preserving edits invalidate; saves use unique temp files and generation tracking to avoid concurrent clobbering; cache remains disposable derived state.
6. Lockfile slice hashing includes a deterministic missing marker and validates declared lockfile paths.
7. Custom adapters validate schema/name/keys and task definitions; unknown adapter names fail explicitly; workspace pruning validates output paths and filters dependency closure (nested package-lock resolution, root workspaces metadata, anchored Cargo/pyproject members, preserved go.work directives).
8. Review fixes: coordinator worker inventory no longer returns token hashes and is namespace-scoped; worker cwd/output patterns are confined; strict/observed/audit dependency modes run locally rather than bypassing auditing; external non-system file accesses make audit incomplete (strict/observed fail, audit uncacheable); graph HTML JSON/HTML is escaped and built with textContent; changed-input diagnostics include envInputs; external manifest hashes are validated as lowercase hex; splitTests enforces exactly one command/script and preserves explicit cache:false; workspace/project splitTests-only tasks and patterns are handled consistently; expanded ids hash colliding slugs deterministically; `expand.fromJson` accepts bare arrays or `{items:[...]}` with strings/objects and records the manifest as an input; Linux executable trim runs after trace-descriptor initialization.

## Remaining limitations / blockers

- **Hosted Linode certification**: no credentials (`~/.config/linode-cli` token empty); independent two-machine distributed/remote certification and dedicated-host website 3% CI benchmarks were not run. No cloud resources created.
- **Cross-platform**: Windows/macOS/FreeBSD/ARM/32-bit builds and tests not available; Linux `strace` audit/observed mode; Windows persistent services explicit unsupported; remote/distributed require curl + Python 3 reference servers.
- **Independent external review**: not available; structured self-review and local tests only.
- **Watch/services**: foreground polling only; persistent services restart per cycle (watch-persistent services and restart policies remain v4.27 work).
- **Distributed isolation**: workers assume trusted checkouts; no per-task sandbox/source transfer; FIFO scheduling; no persistent HTTP connection pool.
- **Test frameworks**: ctest/gtest/dotnet require explicit `splitTests.items`; JUnit result aggregation is not implemented.
- **Competitive tools**: Ninja/Just/Turborepo/Nx not installed; only Make/sh local comparisons available.
