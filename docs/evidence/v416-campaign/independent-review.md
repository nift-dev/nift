# Independent review record — v4.16.0 candidate

## Initial review (predecessor candidate `217589bb` / `88d6d22e`)

Verdict: **NOT READY**. The core hierarchy fix was assessed as sound, but the
review identified blockers/majors:

- POSIX headers unguarded in `ProjectInfo.cpp` and macOS `st_mtim` use in
  `ProjectRead.cpp`.
- Fast tracked parser bypassed lexical-normalisation/duplicate checks for
  non-simple names/template paths.
- Fast metadata parser accepted empty objects, did not validate `\uXXXX`
  hex/surrogate escapes, used locale-dependent `strtod`, and used the cached
  stat path for non-simple absent-path spellings.
- Sidecar cache accepted truncated records, could cache stat/opendir failures,
  had a non-atomic dirty flag, wrote on read-only `status`/`info`, and wrote
  before build ownership.
- Hierarchy fingerprint cache had an atomic-ready/non-atomic-string race.
- DAG worker dependency cache was not cleared for validation-only jobs.
- Benchmark equivalence could report equal after a failed/timed-out forced full
  rebuild and did not compare `.nift/public` metadata; report claimed checks
  that were not implemented.
- Report had stale source-tree provenance, RSS unit conversions, 500k median/cold
  handling, and missing closeout/profile/review artifacts.

## Resolution in hardening commits

- `550f220d` fixed the listed code, benchmark and report findings, added profile
  summaries and local equivalence evidence, and rebuilt the candidate.
- A second independent review of `550f220d` found two remaining issues:
  1. `ProjectInfo::observed_path_exists` called a POSIX-only helper
     unconditionally (Windows build failure).
  2. Generic-parser fallback for non-simple tracked names could still bypass
     lexical-normalisation uniqueness/template-conflict checks downstream.
- `2972c4db` guarded the observation fast path for non-POSIX builds, required
  simple tracked names for fast downstream paths, and re-ran generic
  normalisation/uniqueness for non-simple names. The non-simple duplicate
  rejection was verified manually (`a/./b` vs `a/b` rejected).

## Final review

Independent read-only review of commit `2972c4db`: **READY** (no remaining
concrete blockers/majors in the changed code). Official Linode timing/RSS
evidence remains from predecessor `217589bb`; final commit was verified with
local targeted gates/equivalence/profile runs, as stated in the report limits.
