# Cross-platform certification — 2026-12-14 (final)

Candidate: `dc35c43310566ea2c854ebe69ceef020996947db`
Tree: `2969da964eb3ed9df544516e2bcd8b0d21f0cdc6`
Branch: `runtime-2-diff-cert`

No merge, tag, release or public benchmark change was made.

## Hosted results

### Runtime 2.0 cross-platform VM subset — run `49234483923`

All three jobs succeeded on the exact candidate:

- **Linux**: platform subset PASS (96 run, 0 excluded, 0 failed, 0 partial);
  subset make targets and the required certification guard passed.
- **macOS**: platform subset PASS (93 run, 3 excluded with recorded reasons,
  0 failed, 0 partial); subset make targets and the Darwin address-space /
  equality memory probes passed.
- **Windows**: platform subset PASS (77 run, 19 excluded with recorded
  reasons, 0 failed, 0 partial); native named-task certification, the
  invocation contract, and the Windows subset make targets passed.

The exclusions are the documented platform boundaries in
`docs/runtime-2/platform-subsets.md`; none is counted as a pass.

### FreeBSD 14.5-RELEASE amd64 — run `49234472685`

- Guest status `0 0`.
- Build: PASS (279 s).
- Inherited regression (`NIFT_VM=0`): PASS 37, FAIL 0, NOT-VERIFIED 0. The one
  documented NOT RUN entry is `tests/v46_b5_cp14_final_certification.sh`, whose
  package dogfoods need native libraries and database services the job does not
  provision.
- Runtime 2.0 subset: **PASS 93, FAIL 0, NOT RUN 0, EXCLUDED 3, BLOCKED 0**
  (3 exclusions with recorded reasons).
- Independent make gates: `test-v45-embed-contracts`, `test-rt-value`,
  `test-runtime2-kind-bits`, `test-rt-source-map` and
  `test-runtime2-certification-guard` all PASS.
- Total guest time: 353 s.

## Defects found and repaired during qualification

The first FreeBSD attempt (`49183772353`, head `655fc400`) exposed four
findings, all fixed at `1817c31f`:

1. **CP22 SIGILL.** `check_cooperative_admission()` bound the `std::string`
   returned by `native_name()` to a `std::string_view`, leaving a dangling
   view. FreeBSD's hardened libc++ trapped it (`ud2`) when a blocking host
   builtin was refused. The name is now owned (`src/rt/compiler_coro_admit.cpp`).
2. **CP22 harness crash.** A missing/malformed VM statistics line produced a
   null result that the refuse branch dereferenced; the branch now reports a
   harness failure through `harness_problem(..., executed=False)`.
3. **Package-process 126/127.** The unprivileged CI user inherits root's PATH
   containing `/root/bin`, which `execve` reports as permission denied (126)
   for a missing command. The suite now keeps only searchable PATH
   directories, while a new file-level EACCES control proves an existing
   non-executable file still returns 126/launched=false.
4. **Obsolete CLI expectation.** `nift run` was reintroduced as the named-task
   runner after v4.5; the smoke test now asserts the task-runner behaviour and
   still proves the argument is not executed as a script.

The first cross-platform re-run (`49222254402`, head `1817c31f`) then failed
only on Windows `vm_adversarial/deeptree-parens`: legacy's 100,000-parenthesis
parse exceeded the 20 s retry on the loaded runner. At `dc35c433` the case is
classified with the other known-heavy programs (30 s base, 120 s retry); the
differential still requires both engines to complete with identical output.

## Prior accepted certification

- Linux/macOS/Windows were green at `49176799657` (head `26429f69`) before the
  FreeBSD repairs.
- The value-destruction defect was fixed and independently reviewed at
  `a3731594`; evidence: `evidence/value-destruction-20261214.md`.
- Windows native named tasks: `evidence/windows-named-tasks-20261214.md`.
