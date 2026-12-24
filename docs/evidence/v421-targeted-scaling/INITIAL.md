# v4.21 targeted-build campaign — initial candidate (2026-12-24)

Branch: `v4.21-campaign`, based on released v4.20.0 source commit `5e64ee87`.

Implemented lightweight native targeted builds for large authoritative-metadata
projects:

- CLI `build <names>` pre-scan opens through `ProjectInfo::open_targeted`.
- Tracked cache v3 adds source stat stamp, record offsets, sorted name-hash
  index and per-record checksums for mmap random access.
- Targeted metadata updates persist via a checksummed page-cache delta overlay
  bound to the base page-cache identity; full builds fold/remove it.
- Lazy render-time tracked lookups avoid full materialisation for `@path` and
  intrinsic page members; full materialisation keeps retired storage alive for
  in-flight job pointers.
- Build-reason fast paths reuse relative-path buffers and memoise parent
  snapshot checks per worker.

Initial local paired results (synthetic, warm filesystem):

- 1,000,000 pages: single targeted build 1.18-1.29 s / 279 MiB -> 0.16-0.23 s /
  19.7 MiB; 1,000 targets 0.657 s / 20.3 MiB; status/no-op neutral.
- 200,000 pages: single targeted build 0.19-0.22 s / 58 MiB -> 0.04 s / 11 MiB.
- Correctness: `tests/v421_targeted_scaling.py` (46 checks), v419 consolidated
  metadata (153), v417 cache hardening/large-cache/hierarchy, build recovery
  (996), randomized differential, pagination equivalence and adversarial
  dependency tests.

Trade-off: tracked-cache v3 adds ~24 bytes per tracked page (~165 MiB at 7.2M).

Not yet completed: Linode/real-migration validation, hash/hybrid targeted fast
path, large delta stress, global dependency-scan breakthrough, portability and
cross-platform certification. Not released.
