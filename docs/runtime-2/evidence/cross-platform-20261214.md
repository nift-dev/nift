# Cross-platform certification — 2026-12-14 (final)

Candidate: `49dff6dd18fb39d9f681d0f4883ee00ae35699e8`
Tree: `678d4b594df90c4fee84f9f9da701f2917f35d9d`
Branch: `runtime-2-diff-cert`

No merge, tag, release or public benchmark change was made.

## Hosted results

### Runtime 2.0 cross-platform VM subset — run `49269797167`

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

### FreeBSD 14.5-RELEASE amd64 — run `49280678562`

- Guest status `0 0`.
- Inherited regression (`NIFT_VM=0`): PASS 37, FAIL 0, NOT-VERIFIED 0. The one
  documented NOT RUN entry is `tests/v46_b5_cp14_final_certification.sh`, whose
  package dogfoods need native libraries and database services the job does not
  provision.
- Runtime 2.0 subset: **PASS 93, FAIL 0, NOT RUN 0, EXCLUDED 3, BLOCKED 0**
  (3 exclusions with recorded reasons).
- Independent make gates: `test-v45-embed-contracts`, `test-rt-value`,
  `test-runtime2-kind-bits`, `test-rt-source-map` and
  `test-runtime2-certification-guard` all PASS.

An immediately preceding FreeBSD run of the same candidate (`49269784580`)
failed only `vm_host_memory/stdin-50m-refused` at a measured 74,320 KiB against
the 72 MiB ceiling (the refusal itself was correct); the re-run above passed.
This is the known borderline FreeBSD RSS measurement, not a semantic
regression.

### Non-publishing release rehearsal — run `49293141021`

The release workflow succeeded on `2e0d3425` (documentation on top of the
certified production candidate; the earlier rehearsal `49269809907` on
`49dff6dd` passed the same gates):

- version consistency (`executable=4.14.0`, Snap metadata `4.14.0`);
- first-party GCC and Clang warnings as errors;
- package ecosystem contract (PRS `1da43659`, 12/12 modules, clean package
  sources recorded in `package-sources.json`);
- Linux, macOS arm64 and macOS x86-64 archive builds and extracted-archive
  smokes; Windows archive build;
- installer and public-installer preflights;
- non-publishing rehearsal of the four release archives.

Exact archive hashes (also `SHA256SUMS` in the rehearsal artifact):

```text
6a70c2585775c3122964f9c007e82b9a28d2edc6ea31f0a0eb2f67b500de3b3a  nift-4.14.0-linux-x86_64.tar.gz
0c58b3c9568a497177a6219259d429f0d2dcdf96153f3bbfeab6c42fe583d547  nift-4.14.0-macos-arm64.tar.gz
0429f0e8f69094acc7345d7cfaf3aa41ce7e694f26bbe74fa18628401f102024  nift-4.14.0-macos-x86_64.tar.gz
5be8ba1fe01112eb3e6bde0ccc90d35bdfb1801ca544b8cebfebf51bf961a6f0  nift-4.14.0-windows-x86_64.zip
```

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

The first release rehearsal (`49247299933`, head `b1fee5ff`) added release
findings, fixed before the final candidate:

- first-party GCC/Clang warnings (unused locals/parameters/functions,
  misleading indentation, forward-declaration tag mismatch);
- the current curl facade's mixed object/map `headers.get(...)` receiver
  (admission now dispatches the run-time family's own `get`; this is the only
  cross-group redirect);
- the B5 `u6` session goldens and the safety `k_map_get_object_param`
  transcript, reconciled to the current shared-reference/session semantics
  after confirming the behaviour predates the release edits.

External contracts: PRS `1da43659` passes 12/12. NRS `6da99128` shares the
published v4.13.0's environmental failures on this host; its historical v4.6
assertion that `run` and `sh` are removed needs the v4.14.0 update (keep `sh`
and script-wrapper `run` removed, allow `nift run` as the named-task command)
before publication.

## Prior accepted certification

- Linux/macOS/Windows were green at `49176799657` (head `26429f69`) before the
  FreeBSD repairs.
- The value-destruction defect was fixed and independently reviewed at
  `a3731594`; evidence: `evidence/value-destruction-20261214.md`.
- Windows native named tasks: `evidence/windows-named-tasks-20261214.md`.
