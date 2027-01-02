# R26.1 final-freeze executable reconciliation (v4.26.0)

The initial R26.1 freeze `1cf151e1e385562f5eabfac958c0cacfd935c00f` passed all
local Linux gates, independent reviews and dedicated-host website certification
(executable `8fa0813d26dfb22eb33158642a14be311cec9f2fd0f798fc67a47815c2568a92`,
archive `25227c7ec2258d05ebd611b04e371ed9ead7d7678ba1a3fc3e90e1ea1d1b9509`).

Two follow-up source-only freezes occurred during hosted exact-artifact
certification:

1. `0b01075ecb554e8a9374e22e86da35ad74818ac6` added `[[maybe_unused]]`
   annotations to two platform-specific variables to fix hosted Gate 6A-R
   cross-platform warnings-check failures. Its pinned build produced the
   byte-identical executable `8fa0813d…`.
2. `86f6f24477ebdf94b378d325f58d14f22b21318f` (tree
   `d1bd515048f3dd1a31697ac8f107aa37dc9bcb51`) fixed a dangling
   `string_view` temporary in `match_pattern_with_ancestors` (exclusion
   matching undefined behaviour exposed by the macOS exact-artifact suite).
   This genuine executable change produced the final executable
   `27d2530f4a462866eeee7a99652aba7cbfe24e44e4373c0658887d915aedb426`
   (x86-64-baseline, glibc 2.38, GCC 15.2.0) and archive
   `cfa310694ed8c0c8a7f6c2913db82e11071123990b751d58538d72ec27f2b326`.

For the final freeze `86f6f244…`, the full exact-candidate website certification
(modified/hash/hybrid), watch, fingerprint, distributed execution, task-runner
performance, CERN prepared-input, distribution rehearsal and local correctness
suites were rerun against executable `27d2530f…`. The coordinator service source
is byte-identical (`322433b1df0bbd97cbdf432ac2059b74a07f473a3e04fe955103add0f9c97ad1`)
to the reviewed R26.1 source, so the coordinator heterogeneous scheduling,
sustained heartbeat, lock-contention and 80,000-operation randomized
differential measurements remain valid for this final freeze. Independent
reviews were updated for the final commit/tree/artifacts before evidence
publication.
