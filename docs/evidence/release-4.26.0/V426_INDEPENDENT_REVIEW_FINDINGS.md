# Independent Review Findings (v4.26 Round 15)

Two read-only fresh-context reviews were performed on the candidate/evidence.

## Review A — release engineering and provenance
Verdict: PASS WITH FINDINGS after corrections.
- P0: workflow changes were uncommitted at review time, so certified revision did not contain release gates → corrected by committing workflow/provenance/gate code; candidate manifest regenerated from final source.
- P0: evidence could be self-asserted without artifact/executable binding → `release_candidate.py` now binds exact-artifact evidence to archive and executable hashes and binds CPU evidence to the Linux executable hash; tag resolution verification option added to publish/verify-published workflow.
- P1: tag/source integrity → publish/verify-published use exact tag/commit/tree checks; local rehearsal is explicitly labelled non-tagged simulated release.
- P1: contract/ISA validation gaps → libffi and C flags pinned; Windows MSYS host detection fixed; source date epoch sanitised; architecture host check added; Linux ELF note re-validated for release artifacts; macOS/Windows ISA baseline enforced by pinned flags/provenance and documented as non-ELF-note boundary.
- P1: package/language provenance → native packaging uses pinned build environment; language package source build boundary documented; channels not published.
- P1/P2: negative-control breadth → controls cover archive/executable modification, checksum, source/tree, candidate substitution, expiry, failed/old evidence, missing platform/evidence, v3 ISA, tag mismatch, stale manifest; a real v3 probe is run by CPU gate.
- Remaining limitations: four-platform manifest needs hosted CI run; independent reviews not yet embedded as signed workflow artifacts (local review records retained here).

## Review B — correctness, performance, methodology
Verdict: PASS WITH FINDINGS after corrections.
- P0: old dedicated-Linode noop/edit benchmark ran bare binary → corrected harness and final local evidence supersede old table; report labels old evidence superseded and does not use it for claims.
- P0: mixed binary hashes/revisions in evidence → final website/large/CERN/task/remote/CPU evidence regenerated for candidate `0d9825…` / source `02a7026c`; provenance and checksums package them together.
- P1: task graph O(N²) dependency dedup exposed by 100k planning → replaced linear scans with hash-set dedup; planning/cache-hit 100k re-measured in final task evidence.
- P1: 1M evidence unverified due harness default → fixed verification default and reran; all final 1M workloads report `all_verified: true` (counts verified; 100k uses full byte-equivalence manifests; 1M limitation documented).
- P1: posix_spawn semantics (chdir/relative redirect order, PATH, ENOEXEC) → restricted fast path to path-based programs (TaskRunner uses `/bin/sh` or resolved executable), chdir action registered before redirects; process-hardening tests use fork path; limitations documented.
- P1: stale read directory-fd fast path remains a documented performance/correctness boundary; writes bypass/validate and stale-write tests pass. Not changed because it caused the historical website startup regression and matches v4.25 read behaviour.
- P2: task recursion ancestor diagnostics less detailed → duplicate task identity still blocks recursion; test passes; documented.
- P2: harness block-order reverse comment miscount → raw samples retained; report uses paired ratios with honest CI caveats.

No production release was created; release eligibility of the full multi-platform candidate remains conditional on hosted certification and final review artifacts.
