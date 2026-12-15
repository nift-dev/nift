# Nift maintenance backlog

Non-blocking maintenance findings retained for future work. Items here do not
reopen the published v4.14.0 release or authorize runtime changes; they are
test/infrastructure follow-ups to address with normal review and CI.

## Open

- **`tests/runtime2/vm_mutation_gate.py` retired-mutant documentation** -
  the module docstring still lists retired VM mutants M10 (path-kind
  admission) and M12 (prepared-analysis outer binding) as live. `MUTANTS`
  correctly contains only live mutants 1-9 and 11. Update the docstring and
  record the M10 retirement rationale (the 2026-12-13 owner decision made a
  path argument an ordinary value read, so its hook became behaviorally
  identical to production).
- **R6 probe missing-probe guard** - `tests/runtime2/cp12c_probes.py` checks
  that every `B5_APPROVED` probe is present in the `src` corpus, but does not
  perform the same missing-probe check for `R6_APPROVED`. Add the equivalent
  check so deleting or renaming `f05_fn_local_upvalue` cannot silently remove
  the pinned R6 divergence.
- **CP01 helper error propagation** - `tests/runtime2/cp01/syscall_depth_control.sh`
  ignores the exit status of its `counts()` helper (a failure after the noop
  line could be missed), and `cp01_simplify.sh`'s `run_optional77` does not set
  `fail=1` when `mktemp` fails. Harden both without weakening the existing
  syscall and path-counter assertions.
- **Exact v4.8 R6 comparison output** - `tests/v48_comparison_parity.sh` checks
  the non-callable `same` shadow case with substring/line checks rather than
  exact stdout, stderr and exit-status comparison. Tighten it to the exact
  expected output while retaining the R6 semantics.
- **Retirement record location** - besides the docstring update above, keep a
  short pointer in the runtime-2 mutation/evidence documentation explaining
  why the live VM mutation gate has ten mutants (1-9 and 11) after the owner
  decision retired M10.
