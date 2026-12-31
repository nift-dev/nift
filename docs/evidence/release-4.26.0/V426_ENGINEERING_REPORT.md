# Nift v4.26 — Engineering report (development candidate)

## Delivered functionality

| Feature | Status |
|---|---|
| Input/output exclusions (`!pattern`), pruning, exclusion precedence, legacy-compatible keys | Implemented + tested |
| Reusable `inputSets`/`outputSets`, composition, cycle/unknown validation | Implemented + tested |
| External input fingerprints (`${ENV}`, portable identity, exclusions, envInputs, allowMissing, shared scans) | Implemented + tested |
| Named reusable toolchains, persistent probes gated by declared dependencies, single-flight probe deduplication, failed-probe safety | Implemented + tested |
| `dependsOnContent` output-content fingerprint v2 (contents/types/modes/symlinks), legacy `dependsOn` preserved | Implemented + tested |
| Language-independent workspaces, project overrides, `^task` dependencies, filters, overlap checks, JS adapter + package scripts | Implemented + tested |
| Native affected-task selection (git base/head/staged/unstaged/untracked/rename, changed-files, conservative fallbacks, JSON list) | Implemented + tested |
| Automatic opt-in Git worktree shared cache (2/16 worktree concurrency tested) | Implemented + tested |
| Native remote HTTP cache v1 + self-hosted reference service, namespaces, auth, TLS verification, policies, strict/non-strict, conflict detection, HMAC-SHA256 signing, corruption repair, dedupe/memoization, stats | Implemented + tested locally |
| Independent backend cache policies (`--cache=local/project/shared/remote:off/ro/wo/rw`) | Implemented + tested |
| Named capacity and exclusive resources with upfront validation | Implemented + tested |
| Profiling JSON + Chrome Trace export, `schema_version: 2`, phase timings and remote byte stats | Implemented + tested |
| Restore optimization: O(n) manifest validation, parallel bounded workers, selective repair, reflink fallback, shared fingerprints | Implemented + tested |
| v4.25 cache/key/state compatibility (both directions) | Implemented + tested |
| Website isolation, docs, website task docs sync | Implemented + tested |
| Watch mode, persistent services | Deferred to v4.27 (design continuation below) |
| Distributed execution / cross-machine cache leases | Deferred (explicit scope boundary) |
| Fingerprint manifests / Merkle acceleration / further ecosystem adapters | Deferred (documented limitation) |

## Security and trust model

- Remote URL accepts only `http://`/`https://`; userinfo rejected; env-var credentials supplied to curl through a 0600 temporary config and redacted from captured diagnostics.
- HTTPS uses curl certificate verification (system trust store or configured CA bundle); TLS failure is reported and strict mode fails.
- Objects are SHA-256 verified on upload (server) and download (client) before entering local storage; manifests validate schema, key, task, platform, command/config hashes, declared outputs and referenced objects. Unsafe/escaping paths, duplicates and private paths are rejected; server size bounds apply.
- Manifest HMAC-SHA256 signing uses the vetted SHA-256 implementation; required mode rejects unsigned/wrongly signed manifests. Content hashes prove integrity relative to a trusted manifest, not publisher trust: untrusted PRs must use read-only or separately scoped writable namespaces.
- Local `cache clean`/`prune` never touch remote objects. No remote administrative delete API is exposed.
- Remote failures non-strict fall back safely to local execution; conflicts always fail publication explicitly rather than overwriting.

## Verification evidence

- `v426_task_runner.log`: **356 checks passed, 0 failures** (exclusions/sets, external inputs/toolchains, content deps, workspaces/JS adapter, affected selection, 16-worktree concurrency, resources/profiling, selective/parallel restore, remote auth/TLS/signing/conflict/corruption/oversize/path-traversal controls, cache policies, website isolation, legacy cache compatibility).
- `v425_task_runner.log`: **718 checks passed, 0 failures**.
- `v425_crossplatform.log`: **95 checks passed, 0 failures** (Linux portable subset).
- `website_modes_correctness.json`: byte-identical output trees across modified/hash/hybrid and bidirectional state reuse.
- `website_regression_1000.json`, website reports: see `V426_WEBSITE_GENERATION_CERTIFICATION.md`.

## Performance evidence (shared host, not Linode)

- 20 tasks sharing an 8 MiB input: cold 0.184 s vs 0.291 s baseline; settled no-change 0.0106 s vs 0.1047 s.
- Persistent named toolchain probe (`sleep 0.15`): first 0.169 s, second 0.0062 s (`up-to-date`); baseline repeated raw probe second 0.169 s.
- 20,000 small artifact restoration: baseline full restore 2.121 s; candidate full restore 0.518 s (~4.1x faster, default 4 workers); selective one-missing repair 0.377 s total (157 ms inside restore path), restoring one artifact.
- Concurrency single-execution and remote transfer paths verified locally; no hosted Linode cross-machine run or competitive Turborepo/Nx benchmark was performed in this session.

## Cache schema and compatibility

v1 manifests/state and `nift-task-key-v1` are preserved for legacy configs; new fields only extend config/key digests when used. Alternating v4.25/v4.26 cache reuse passed in both directions. No destructive migration is performed.

## Repository commits and candidate revision

- Branch: `v4.26-infrastructure` in `/home/nick/Repositories/nift/v426-work/dev`.
- Implementation commits: `f95cba0e`, `5250a872`, `a3ec1787`, `5e410afc` (this evidence/report commit follows; see `git log --oneline`).
- Baseline tag verification: `a1e63417ec7346b7bb0caa17d5210bd1f6d9a147`.
- Version metadata updated to 4.26.0 (CLI, Snap metadata, guarantee registry); version consistency self-test passes. No tag, push, merge, packaging publication or installed v4.25 binary replacement performed.

## Outstanding release gates / limitations

1. Dedicated Linode paired website benchmarks (3% CI) and cross-machine (two independent machines) remote cache certification were not run; local two-checkout/loopback HTTP/TLS tests passed.
2. Windows/macOS/FreeBSD/32-bit builds and packaging matrices were not re-run in this session. New code uses portable repo APIs, curl transport, and existing FileLock/Proc primitives, but cross-platform compilation/certification remains required. `tools/remote_cache_server.py` requires Python 3; remote client requires `curl` at runtime when enabled.
3. Independent architecture/security/website reviews were not performed by separate reviewers.
4. Watch mode and persistent services were deliberately not half-implemented. v4.27 continuation: foreground `nift watch` reusing the validated graph with debounced dynamic input sets and no overlapping executions; task-scoped services with readiness probes, startup timeout, exclusive/named resource integration, graceful process-tree cleanup and explicit non-caching; both need cancellation/race certification. Distributed cache-miss leases require robust failure recovery and cross-machine correctness before implementation.
5. Fingerprint manifests (`manifest` supplied externally), Merkle-tree acceleration, artifact packing/compression for thousands of small remote objects, and additional ecosystem adapters remain future work.
6. Remote administrative deletion is intentionally absent; local clean/prune are local-only.

## Configuration/CLI quick reference

```bash
nift run test --affected --base origin/main
nift run build --project parser --cache=local:rw,remote:r
nift run test --cache=local:off,remote:r
nift tasks --affected --json
nift run build --profile=profile.json --trace=trace.json --json
python3 tools/remote_cache_server.py --root /srv/nift-cache --token "$TOKEN"
```

Configuration keys and full semantics are documented in `docs/TASKS.md` and the synced website Tasks documentation under `nift-dev.github.io/content/docs/tasks/`.
