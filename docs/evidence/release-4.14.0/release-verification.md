# Nift v4.14.0 release verification

Candidate: `49dff6dd18fb39d9f681d0f4883ee00ae35699e8`
Tree: `678d4b594df90c4fee84f9f9da701f2917f35d9d`
Branch: `runtime-2-diff-cert`
Version: `4.14.0` (executable and Snap metadata)
C ABI: `1.4` (unchanged)

This candidate is a release candidate. No merge, tag, publication or public
benchmark update was performed.

The certified production candidate is `49dff6dd`. Any later commits in this
record are documentation/evidence only; they do not change the executable,
archives or archive hashes below.

## Certification

All four platforms are green on the exact candidate:

- Cross-platform run `49269797167` (Linux/macOS/Windows): all jobs success.
  Subsets: Linux 96/0 failed, macOS 93 run/3 excluded/0 failed, Windows 77
  run/19 excluded/0 failed; Windows native named tasks, invocation contract and
  subset make targets passed.
- FreeBSD 14.5-RELEASE amd64 run `49280678562`: guest status `0 0`; inherited
  regression PASS 37/FAIL 0; Runtime 2.0 subset PASS 93/FAIL 0/EXCLUDED 3; all
  five independent make gates passed.
- Full evidence: `docs/runtime-2/evidence/cross-platform-20261214.md`.
- Value destruction: `test-rt-value` property/sanitizer/build-allocation
  sweeps pass; repair `a3731594`, independently reviewed.
- Windows native named tasks: `docs/runtime-2/evidence/windows-named-tasks-20261214.md`.

An earlier FreeBSD run of the same candidate (`49269784580`) failed only the
borderline 72 MiB `vm_host_memory/stdin-50m-refused` RSS ceiling (the refusal
was correct); the re-run passed. This is recorded as a measurement boundary,
not a semantic failure.

## Local certification gates

On the candidate tree, run as the ordinary user with a clean worktree:

- `make test-rt-vm` — integrated Runtime 2.0 suite passed.
- `make test-rt-value` and `make test-rt-value-sanitize` — value layer,
  destruction and allocation-failure gates passed.
- `make test-embed`, `make test-v45-ffi` — embedding and FFI gates passed.
- `make test-runtime2-certification-guard` — passed without the full-campaign
  preflight environment.
- `make test-runtime2-packages` — 831 checks, 0 failed.
- `make test-runtime2-b5` — 141 fixtures passed after reconciling the 14 stale
  `u6` session transcripts (shared-reference/session semantics).
- `make test-runtime2-safety` and the safety mutants — 1163 cases, 0 failures
  after reconciling `k_map_get_object_param`.
- `make test-warnings` — zero first-party GCC and Clang warnings.
- `make test-rt-op-admission-unit` — 5227 checks, 0 failures.
- PRS `1da43659`: 12/12 package regression modules passed locally, including
  the curl facade and sqlite combined path.
- NRS `6da99128` on the legacy channel (`NIFT_VM=0`): on this host it has the
  same environmental baseline as the published v4.13.0 (traversal/template
  fixtures that also fail on v4.13.0), plus the historical v4.6 `run`/`sh`
  assertions. Those assertions conflict with the v4.14.0 named-task runner. The
  NRS contract must be updated in both v45 and v46 (allow `nift run` as the
  task command; keep `sh` and script-wrapper `run` removed) before publication.
  With the default Runtime 2.0 VM the unmodified NRS has many
  VM-unsupported-program failures; it is a legacy-channel contract for this
  release. This is an external-suite release action, not a Nift runtime defect.

## Non-publishing release rehearsal — run `49269809907`

All jobs succeeded:

- version consistency: executable `4.14.0`, Snap metadata `4.14.0`;
- first-party warnings as errors (GCC and Clang);
- package ecosystem contract (12/12) against the recorded clean package
  sources;
- Linux x86-64, macOS arm64, macOS x86-64 archive builds and extracted-archive
  smokes;
- Windows x86-64 archive build;
- installer and public-installer preflights;
- non-publishing rehearsal of the four archives.

Recorded package sources (`package-sources.json` artifact) pin the 19 official
package repositories to the commits used by the rehearsal; the curl facade is
`nift-packages/curl@1d615772e887255c3d93cec13143609bab4f6d09`.

### Archive hashes

```text
73be03c8b012ccee90a3a46b7eebf377aa99992152287ec70d047856123b9975  nift-4.14.0-linux-x86_64.tar.gz
298f11625b3b248943d4a2310e935ca9cdfb481817963c11b065b383953d42c1  nift-4.14.0-macos-arm64.tar.gz
307ae62befe5d5e45146c70c63c791717f355416de7af0ef567694fa3522e54b  nift-4.14.0-macos-x86_64.tar.gz
12481c9ac5c652e220e10d8613e8fdff3750464b9a56f37b630d867f0395f586  nift-4.14.0-windows-x86_64.zip
```

## Release blockers and limitations

- No merge to `main`, tag, GitHub release, Snap promotion, Chocolatey
  submission, Homebrew check or public benchmark publication is authorized by
  this report. Stop for owner authorization.
- The NRS external contract needs the v4.14.0 `run` update described above.
- The FreeBSD `vm_host_memory` stdin case is a measured 72 MiB RSS boundary
  with a documented re-run; no runtime memory change is claimed.
- No new numerical performance claims. The established performance acceptance,
  including the 389-instruction array-set reference, is unchanged.
- Windows named-task argument restrictions remain as documented (embedded
  double quotes, `%`, `!` and line breaks are refused); no unrestricted
  forwarding is claimed.
