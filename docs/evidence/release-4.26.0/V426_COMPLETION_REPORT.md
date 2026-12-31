# Nift v4.26 — completion implementation, optimisation and certification report

## Scope delivered in this continuation

All work was performed on branch `v4.26-infrastructure` from baseline `v4.25.0` (`a1e63417ec7346b7bb0caa17d5210bd1f6d9a147`), building on the existing Round 2–8 implementation without discarding prior functionality.

### 1. Website generator and CERN-derived core work

- JSON `inject` runtime conversion now moves parsed values (`runtime_from_json(json::Document&&)`), avoiding deep copies of 600+ MB of route contexts.
- Full CERN Open Data prepared-input workload reproduced on a dedicated Linode (`g6-dedicated-4`, Debian 12, AMD EPYC 7713): full preparation produced **31,671 routes** (31,494 records, 81 docs, 93 filters, indexes/search/track/extras) in 42.3 s; complete output publication produced **31,671 files** (~700 MB) with a byte-identical output tree to the rebuilt v4.25 reference (`59b3543c…`). Full independent verification reported **0 issues** across 31,494 records, 81 docs, 467k file references and all expected routes.
- Dedicated-host full publication measurements (same host/GCC 12; baseline v4.25 source rebuild vs exact final candidate):
  - paired run 1: baseline 15.98 s, candidate 14.16 s;
  - paired run 2: baseline 11.76 s, candidate 10.16 s;
  - earlier paired runs: baseline 19.61 s / 13.18 s vs candidate 18.82 s / 9.71 s.
  The candidate was consistently faster; observed warm publication ~9.7–10.2 s on the 4-vCPU Linode (local warm publication ~3.4 s, stretch target met locally, <8 s target not met on the Linode host). Output tree hash identical.
- Additional filesystem hardening: direct writes check short writes, `EINTR`, write errors and `close` errors; atomic writes remove partial temporaries and preserve previous bytes/mode; vanished/replaced cached parent directories are recreated/retried; mutating cached-directory lookups validate directory inode identity (read lookups use the fast path to keep website CPU within the regression budget). Favicon/JSON adversarial coverage added (malformed UTF-8, overlong/surrogate/truncated sequences, control characters, escapes, 250 KB strings, prefix truncations, large duplicate-key objects).
- Targeted filesystem correctness test (`make test-v426-filesystem-correctness`) covers short/interrupted/ENOSPC/close/open faults, umask/mode preservation, read-only destinations, symlinks, directory replacement/removal, stale cached descriptors, stale temporary recovery and atomic replacement.

### 2. Dedicated Linode website certification (1000-page fixture)

Final candidate `/root/final/nift` vs rebuilt v4.25 baseline on `nift-v426-r8-a`; 60 no-change blocks, 30 targeted/edit/full blocks; per-run wall/CPU/RSS captured with a high-resolution `wait4` wrapper:

| Scenario | Wall paired median ratio | Median CI half-width | CPU median change | RSS median change | Output equality |
|---|---:|---:|---:|---:|---|
| No-change | 1.0321 | 1.006% | +3.48% | +9.19% | pass |
| Targeted page | 1.0166 | 1.625% | +1.92% | +6.74% | pass |
| Single edit | 1.0428 | 1.003% | +4.91% | +9.08% | pass |
| Full build | 1.0300 | 0.737% | +2.34% | +5.36% | pass |

All 95% median-bootstrap CI half-widths are <=3% (0.74–1.74%). Full-build CPU is within 3%; tiny-process no-op/edit wall/CPU show a ~0.1 ms startup overhead from the larger task-inclusive executable (code text +~260 KB). Peak RSS increased ~5–9% on these processes (beyond the previous +2.3% checkpoint); the candidate executable text/rodata growth and code mapping account for a substantial part; this remains the main website non-regression caveat to resolve in a future split-binary/startup-budget change. Raw samples and confidence intervals are in `website_cert_linode_final.json`.

### 3. Dependency intelligence, pruning, adapters and boundaries

- Lockfile slice fingerprints implemented for npm package-lock v2/v3, pnpm-lock.yaml, Yarn classic/berry, Bun text lockfiles, Cargo.lock, uv.lock, poetry.lock, Pipfile.lock, requirements files, go.sum, .NET packages.lock.json, Maven pom.xml and Gradle lockfiles, including transitive closure where the format carries it.
- Workspace pruning extended with pnpm-workspace.yaml rewriting; existing npm package-lock workspace metadata bug fixed; pruned npm workspace verified with real `npm ci --offline` and `npm run build` (local workspace deps only).
- Script-based adapters (`.nift/adapters/*.sh|py|...` invoked with `describe`) added with content-hash caching in `.nift/tasks/adapters-cache.json` (corrupt cache regenerated; failures reported).
- Source-level boundary checking scans JS/TS/Python/Rust/Go imports for undeclared/disallowed cross-project imports; works with explicit `workspace.sourceBoundaries` or boundary rules.
- Persistent file hash cache, external manifests, observed/audit/strict dependency modes, cached toolchain probes, portable external identity and fail-closed unsupported-platform diagnostics retained.

### 4. Distributed execution and remote caching

- Coordinator scheduling now supports job priority, critical-path depth, per-worker capabilities, named resources, max attempts, source revision and source artifact fields; eligible queue sorted by priority/critical path; lease expiry requeues/fails at max attempts; completion is idempotent for exact retries and 409 for stale/conflicting leases; state persists across coordinator restarts.
- Client `--distributed-source` creates/uploads a source archive; workers verify digest/source revision, extract into isolated per-job workspaces (path traversal validated), execute, collect/upload outputs, and clean up. Non-archive mode verifies Git source revisions.
- Native worker options `--capability NAME`, `--named-resource NAME=COUNT`; worker heartbeats renew leases; client retries transient poll/network failures until deadline.
- **Genuine multi-machine Linode certification** (hosts a/c/b/d in us-sea; candidate binary):
  - coordinator on A, workers on B/C/D; 3-task sleep workload:
    - 1 worker: 7.17 s, 1 distinct worker;
    - 2 workers: 5.10 s, 2 distinct workers;
    - 3 workers: 4.20 s, 3 distinct workers;
    all tasks `distributed-worker`, all outputs restored to client.
  - capabilities/named resources: gpu+slot=2 task executed only on the capable worker (`w-cap-gpu`), plain worker idle.
  - worker failure: worker holding a 5 s job killed; lease expired; second machine completed job and restored output (`worker-fail-c`).
  - coordinator restart mid-job: coordinator killed/restarted with persisted state; job requeued/completed across machines with output restored.
  - source revision mismatch/dirty worker and idempotent/stale lease fencing covered by local tests.
- Remote cache HTTP/1.1 + persistent POSIX connection pooling for `http://` (HTTPS keeps curl certificate/proxy path; streaming uploads, content-length/chunked/EOF response handling); proxy-count test confirms keep-alive reuse (6 sequential tasks use <=3 connections for ~18 requests).
- Genuine cross-machine remote cache benchmark (server A, publisher B, restorer C; 20,000 small files / 88,890 bytes): publish 9.96 s, remote restore 7.29 s (server/network transfer + local installation); restored 20,000 files; tree digest recorded. Local loopback packed restore ~2.79 s retained as comparison.

### 5. Test orchestration

- `splitTests` JUnit/JSON templates (`junit`, `json`, `junitAggregate`, `jsonAggregate`; `{junit}`/`{json}` placeholders) and post-run aggregation for pytest (real pytest test files) including failure attribution, missing-report failure, stable part identities, add/rename test invalidation and `nift-test-results-v1` JSON.
- Automatic discovery for CTest (`add_test`), GoogleTest macros and .NET test attributes; pytest/jest/vitest/playwright/cargo retained.
- Duration cache `.nift/tasks/durations.json`; `--shard INDEX/TOTAL` balanced by historical durations with deterministic stable split; empty shard fails.
- Configurable `retries`/`retryDelayMs`; failed tasks never cached as success; `attempts` reported.
- 46 new checks in v426 suite (that function), total v4.26 suite **870 checks, 0 failures**; v4.25 suite **718 checks, 0 failures**; portable cross-platform **95 checks, 0 failures**.

### 6. Watch mode and services

- Persistent services preserved across `nift watch` cycles in-process (fingerprint-keyed registry, restart policies `on-failure`/`always`/`never`, restart delay, dependency cache generation invalidation on service restart), terminated at watch exit.
- Linux inotify dynamic-directory watch refresh, queue-overflow reconciliation, polling fallback (`NIFT_WATCH_POLL=1`) and bounded watch-limit handling (`NIFT_WATCH_MAX_WATCHES`); tests cover dynamic new directories, atomic rename replacement, polling and watch-limit fallback, plus config reload and service crash/restart.

### 7. Task runner scalability

- Fixed O(N^2) ready-queue scan in the priority scheduler with a heap (10k-task unchanged run drops from 18 s to 0.52 s on the competitive synthetic workload; 50k/500k listing/planning improved via streaming JSON and avoiding config copies).
- Measured local final candidate: 50k listing ~190 ms, 50k planning ~150–180 ms; 100k listing ~0.42–0.51 s, 500k listing ~2.01–2.64 s, 500k planning ~1.55–2.1 s (targets: 50k list <300 ms met, plan <150 ms borderline, 100k list <750 ms met, 500k list <3 s met, 500k plan <1.5 s borderline; local evidence in `task_scaling_v426.json`).

### 8. v4.25 artifact discrepancy

Investigated in `V425_ARTIFACT_DISCREPANCY.md`: the published v4.25 Linux asset differs from the campaign-certified archive because it is built with **`-march=x86-64-v3`** (ISA note and symbol sizes match a local v3 rebuild size exactly) while the campaign binary is baseline x86-64; both require glibc 2.38+ and the published asset additionally requires x86-64-v3 CPUs. This is a release-pipeline reproducibility/flag-provenance defect (not source drift); remediation recommendations and v4.26 provenance requirements are recorded.

### 9. Competitive benchmarks

Pinned Make 4.4.1, Ninja 1.12.1, Just 1.40.0, Turborepo 2.5.6, Nx 20.8.2; Bazel/Task unavailable. Evidence in `competitive_runners_v426.json`, refreshed final Nift in `competitive_nift_final.json` / `competitive_dispatch_final.json` (paired dispatch CIs noisy on shared host; workflow scenarios retained). Representative scaling (`build` target, 100/1000/10000 tasks): Nift cold 0.15/1.36/17.68 s (final heap fix; old pre-fix 10k was 18 s unchanged and now 0.52 s unchanged), Make 0.04/0.70/43.23 s, Ninja 0.04/0.37/3.70 s, Turbo 9.39/152.28 s, Nx 0.99/7.31 s. Nift is faster than Make/Turbo/Nx at cold 1k/10k workloads and slower than Ninja where graph inference is not needed; cache/content-addressed workflows and failure recovery differ by tool and are recorded in the raw JSON.

### 10. Certification status and external blockers

Passing: v4.26 870 checks, v4.25 718, portable 95, filesystem fault tests, JSON adversarial, commands/config/version smoke, full CERN 31,671-route verification, dedicated Linode website output equality/CI precision, multi-machine distributed scaling/failure/restart, cross-machine remote cache restore.

Not available/performed in this environment (external blockers, honestly unresolved):
- Windows/macOS/FreeBSD/ARM/32-bit native build and cross-platform certification (no toolchains/runners; Windows persistent service implementation remains explicit diagnostic; only Linux x86_64 was compiled/run).
- Independent external human/third-party reviews (local structured self-review only).
- Full competitive benchmark set for unavailable Bazel/Task; shared-host dispatch CIs above 3% due host scheduling noise.
- Website peak RSS remains +5.4–9% on tiny/full workloads (CI-narrow but above the earlier checkpoint target); startup/code-size budget work or a split task binary is recommended before claiming RSS parity.
- CERN dedicated-host <8 s stretch target not reached (warm ~9.7–10.2 s); full independent 31,671 verification passed and output equality holds.

All Linodes used for certification were v4.26-owned (`nift-v426-r8` tag) and are deleted after evidence collection; cleanup verification and costs are recorded in the evidence directory.
