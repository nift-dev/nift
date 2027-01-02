# Nift v4.26.0 — R26.1 final performance closure and certification report

This report records the R26.1 work performed on top of the R26 candidate
`fee56f760110f9fa8a3c9dac9e21994d2f0bd8ac`. Exact final candidate commit, Linux
executable/archive SHA-256 values, hosted workflow runs, independent review
sign-offs, website recertification, publication verification and cleanup are
recorded in the external R26.1 release evidence workspace keyed to the frozen
commit; retained R26/earlier evidence remains historical comparison data.

## Implemented changes

- **Heterogeneous coordinator scheduling.** `tools/distributed_coordinator.py`
  caches feasible eligibility-group sets per worker signature, scans only sparse
  feasible groups or uses a bounded global group-top heap for dense eligibility,
  selects the minimum without sorting all candidates, removes stale/empty groups
  eagerly, validates entries by cached job entry/group identity instead of
  reconstructing eligibility keys per poll, and bounds stale top-heap entries.
  The unused seen-group set was removed. Replayed journal events now initialize
  event-count checkpoint accounting after restart.
- **Deferred streamed checkpointing and response isolation.** Checkpoint
  capture remains under the coordinator lock for consistency, but JSON state is
  streamed one record at a time and written/fsynced outside the lock; journal
  compaction drops only records at or below the captured snapshot sequence, so
  concurrent durable commits survive. HTTP handler JSON responses (including
  multi-megabyte job/worker records) are serialized/written outside the state
  lock, and client disconnects are handled cleanly. Checkpoint failure/backoff
  and lease fencing semantics remain intact.
- **Task-state serialization and watch/fingerprint fixes.** `write_task_state`
  now reserves and appends/moves JSON object entries instead of repeated
  linear `Document::operator[]` key scans, removing an O(n²) state-save hot
  spot. `collect_inputs` skips the exclusion pass when there are no exclusion
  rules and uses hinted insertion when merging cached pattern maps. Watch inotify
  registration watches every `.nift` metadata directory (including nested
  workspace `project.json` metadata) without recursing into internal
  `.nift/tasks`/cache state, preventing self-generated rescan storms while
  preserving config/workspace detection.

## Verification completed locally

- v4.26 task runner: **890/890**; v4.25 backwards compatibility: **718/718**;
  portable cross-platform: **95/95**; scalability guards: **10/10**; adversarial
  guards: **15/15**; manifest differential/security, filesystem correctness,
  JSON/schema validation and GCC/Clang warning gates passed.
- Randomized coordinator differential: **80,000 operations** across 20 seeds x
  3,000 and 2 seeds x 10,000, all passing with deterministic injected clocks.
- New regression coverage: heterogeneous ordering/constraints and recreated
  groups, concurrent polling/no duplicate leases, slow HTTP consumer isolation,
  deferred checkpoint outside lock with concurrent journal retention, sustained
  multi-worker heartbeat checkpoint cycles, watch internal-state suppression,
  and nested workspace `.nift/project.json` watch detection.

## Performance evidence summary (external R26.1 workspace)

- Coordinator heterogeneous selection improves dramatically for sparse
  ineligible profiles and dense eligible profiles (for example local 100k-job,
  ~2k-profile medians from ~2.09 ms/poll to ~0.14 ms/poll all-eligible and
  from ~0.16 ms/poll to ~0.001 ms/poll mostly-ineligible; concurrent HTTP
  polling also improves). Selection benchmarks isolate scheduler/indexing from
  journal fsync; durable HTTP and randomized correctness evidence are separate.
- Slow-consumer contention: baseline coordinator blocked unrelated reads for
  ~1.5 s on a multi-megabyte response; R26.1 remains a few milliseconds.
  Large-state checkpoint concurrent read latency fell from ~475 ms baseline to
  single-digit milliseconds while preserving committed jobs across snapshot I/O.
- Sustained heartbeats were measured across 10/1,000, 100/10,000,
  100/100,000 and 1,000-simulated/100,000 active/historical combinations with
  multiple checkpoint cycles, bounded journals, no unexpected lease expiries,
  failure/backoff coverage, CPU/RSS/disk/recovery metrics.
- Fresh 100k-input task state save locally fell from ~31.9 s to ~2.8 s (the
  O(n²) state build was the watch startup bottleneck); watch startup fell from
  ~34.4 s to ~3.2 s locally. The R26 dedicated-host 100k watch result was
  23.36 s; exact R26.1 hosted recertification is retained externally.
- R26 website certification remains valid only for `fee56f76` / binary
  `b8cbef1a…` against certified v4.25 baseline `505eecf1…`: worst median wall
  −0.81%, CPU +0.75%, RSS +1.98%, max 95% CI half-width 1.95% ≤3%, all modes and
  output/state/mutation checks pass. Because R26.1 changes the executable,
  exact-candidate 3-mode modified/hash/hybrid recertification and CERN prepared
  workload reconciliation were rerun on the frozen candidate and recorded
  externally with fixture/measure-tool hashes and derived verification flags.

## Reviews and remaining limitations

Two independent reviews were performed (correctness/security and
performance/release integrity). Blocking findings — nested workspace `.nift`
metadata inotify coverage, evidence/candidate hash binding, stale release
documentation, and exact-new-executable website recertification — were resolved
before freeze; focused reviews and randomized checks found no remaining
coordinator ordering/durability defect. Remaining non-blocking limitations:
watch polling fallback (and environments where user inotify watches are
exhausted) rescans at the interval and can consume high idle CPU; 100k-file
settled change latency remains seconds; shared-fingerprint aspirational targets
(90% overlap and hosted 100k/10k <3 s) remain unmet though improved; coordinator
checkpoint full-state serialization and journal-compaction fsync still scale
with retained jobs and the triggering request waits for checkpoint completion;
worst-case half-feasible profile mixes do not improve asymptotically over a group
scan; broad real-world runner comparisons and the persistent daemon, hermetic
execution and continuous self-improvement campaigns remain post-v4.26 roadmap
work.
