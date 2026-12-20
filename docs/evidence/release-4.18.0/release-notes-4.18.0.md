# Nift v4.18.0 — Directory-heavy incremental reconciliation and sidecar-cache parallelism

Nift v4.18.0 is a targeted incremental-performance release following the
Art Institute of Chicago benchmark reconciliation. It reduces the serial
large-project open cost on directory-heavy sites by parallelising sidecar-cache
validation without allocating per-page lookup strings, replaces the compact
page-state payload checksum with a fast streaming 8-byte hash, and adds a
permanent directory-topology benchmark and CI smoke gate. Public language,
template, filesystem and Runtime 2.0 contracts remain unchanged.

## Historical Artic discrepancy

The previously published v4.16.0 Artic no-op results (4.1 s faithful / 3.5 s
agent) and the v4.17.0 campaign's remeasured 54.6 s / 51.0 s were both
revisited on fresh instances with the exact official binaries:

- A fresh g6-standard-4 Ubuntu 26.04 host reproduced warm v4.16.0 no-op in
  ~2.0 s faithful / ~2.9–4.8 s agent, and official v4.17.0 in ~1.41/1.45 s.
- Fresh g6-standard-4 Ubuntu 24.04 and g6-dedicated-4 Ubuntu 24.04 hosts
  measured official v4.17.0 at ~2.6 s and ~2.2 s respectively. The previous
  v4.17 campaign's 27–28 s Artic result therefore does not reproduce on fresh
  instances of the same plan/OS and was not a Nift regression or plan/OS limit.
- The prior slow host, like a current host after sustained multi-million-file
  write workloads, showed metadata read latency degradation correlated with
  I/O pressure/writeback state. Artic has ~166k unique output/content/metadata
  directories and performs ~1M metadata lookups per incremental check; when
  metadata latency degrades from warm-cache sub-microsecond values to tens of
  microseconds, the same work grows from ~1–2 s to tens of seconds. The
  previous campaign had run multiple multi-GB Fitzwilliam full builds on that
  host before Artic, without controlling writeback or checking
  `/proc/pressure/io`.
- Artic content placeholders are hardlinked empty files (observed link count
  64,999). Editing one in place changes the shared inode mtime and correctly
  invalidates every linked page; single/ten-page benchmark edits must use
  atomic replacement to model distinct edits. This was a benchmark-methodology
  pitfall, not a Nift bug.

ABBA full-build measurements on the fresh Ubuntu 26.04 host were v4.16.0
109.8/90.8 s, v4.17.0 95.5/84.2 s and v4.18.0 87.7/87.0 s (faithful/agent),
confirming no full-build regression from the v4.17 compact cache.

## What changed in v4.18.0

- `sidecar_cache_all_empty_unchanged` now validates large-project sidecar
  directory mtimes in parallel across hardware workers, uses a `string_view`
  lookup map into the loaded cache bytes and removes per-thread checked-string
  and pointer sets. Artic tracked-registry open/sidecar validation fell from
  ~0.56–0.58 s to ~0.18 s; total warm no-op fell from ~1.41 s to ~0.94 s on
  the Ubuntu 26.04 host, ~2.6 s to ~1.8 s on Ubuntu 24.04 standard and ~2.2 s
  to ~1.6 s on Ubuntu 24.04 dedicated.
- Directory-snapshot mismatch handling is now incremental: a changed parent
  directory records that parent rather than forcing a rescan of every tracked
  parent directory after an atomic-replace edit. Atomic single-page and ten-page
  edits on Artic dropped from ~4.9–6.4 s / ~2.8–4.0 s to **~1.9 s / ~1.9 s** on
  the fresh host, within the <3 s primary target.
- Compact page-state cache payload hashes use a streaming fast 64-bit word hash
  (format version 2); the loader remains compatible with v4.17 version-1 caches
  and verifies old payloads with the original hash, while append updates
  validate the old payload before extending it and recompute the new checksum.
- `benchmarks/directory_topology_benchmark.py` generates flat, shallow,
  sharded, deep, directory-heavy, Artic-like and Fitzwilliam-like fixtures with
  equivalent page/template/content complexity and records full, immediate
  post-full, warm no-op, status, single-edit, RSS and directory counts. It is
  wired into `test-directory-topology-smoke`, `test-large-site-performance` and
  the large-site performance workflow.

## Measured results

Artic/Artic-agent, 166,512 routes (faithful / agent):

| Metric | v4.17.0 official | v4.18.0 | Notes |
| --- | ---: | ---: | --- |
| Warm no-op, g6-standard-4 Ubuntu 26.04 | 1.41 / 1.45 s | **0.94 / 0.95 s** | ~149 MiB RSS; <1 s stretch on this host |
| Warm no-op, g6-standard-4 Ubuntu 24.04 | 2.59–2.82 s | **1.73–2.00 s** | <2 s primary target |
| Warm no-op, g6-dedicated-4 Ubuntu 24.04 | 2.16–2.22 s | **1.56–1.70 s** | fresh instance; not the prior anomalous host |
| Single-page atomic edit | — | **~1.89 s** | target <3 s met; <1.5 s stretch not met |
| Ten-page atomic edit | — | **~1.94 s** | target <3 s met; <1.5 s stretch not met |
| No-op peak RSS | ~149 MiB | **~150 MiB** | primary <150 MiB target met; <100 MiB stretch not met |
| Single/ten-edit peak RSS | — | **~225 MiB** | >150 MiB edit RSS target; reported gap |
| Faithful full build, fresh Ubuntu 26.04 | 95.5 s | **87.7 s** | ABBA host; v4.16 109.8 s; later write-heavy host states varied ~124–170 s |
| Agent full build, fresh Ubuntu 26.04 | 84.2 s | **87.0 s** | within host writeback variance |
| Derived compact caches | ~61 MiB | ~61 MiB | page cache ~46 MiB + tracked ~15 MiB |

Directory topology (fresh Ubuntu 26.04 host, equivalent 166,512-page fixtures,
NIFT_INFO_PACK_THRESHOLD=10): warm no-op was **0.337 s flat**, **0.376 s
Fitzwilliam-like**, **0.636 s directory-heavy** and **0.751 s Artic-like**;
RSS was 53/58/90/114 MiB. At 10,000 pages the equivalent values were
0.026/0.031/0.058/0.068 s. Directory count, not page count alone, is the
material topology variable; detailed results are in the campaign report and
`benchmark-directory-topology` JSON evidence.

## Certification and compatibility

- Linux release-certification aggregate: **27/27 passed**; GCC and Clang warning
  walls passed; ASan/UBSan cache-hardening, sidecar-cache, randomized
  incremental and large-site gates passed.
- Release rehearsal and tag release workflows cover Linux x86_64, macOS
  arm64/x86_64 and Windows x86_64 plus package-ecosystem and installer checks.
- Full historical evidence is preserved in the Artic, Artic-agent, Fitzwilliam
  and Lab repositories; the competitive eight-suite refresh is tracked as a
  separate ongoing publication task and is not claimed complete in these notes.
