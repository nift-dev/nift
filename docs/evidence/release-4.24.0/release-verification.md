# Nift v4.24.0 release verification

Status: **release certification in progress**; the exact final candidate commit
and tag are recorded by the annotated tag and in the post-release closeout
below. The published release before this one is v4.23.0. This release is a
focused portability and maintenance release incorporating PR #7.

## Candidate identity and contribution

- Public version: `Nift v4.24.0` (`src/CLI.cpp`, `snap/snapcraft.yaml`,
  `docs/guarantees/registry.json`).
- Contributor: **Mamadou Babaei ([@NuLL3rr0r](https://github.com/NuLL3rr0r))**,
  commit `af2e1e637efba08d54f0e1834124dec177f1b149`
  (`fix: support building on 32-bit architectures`, Signed-off-by retained,
  GPG signature/author preserved) merged through GitHub PR
  [#7](https://github.com/nift-dev/nift/pull/7) in merge commit
  `d7a04d09506b2789046289739887a6e9c8d02158` (state: MERGED).
- Follow-up portability commits on top of the merge:
  - `e7c498c2` — avoid width-dependent shifts in Runtime 2.0 heap-destruction
    resume state (`src/rt/value.cpp`).
  - `1a022a96` — width-independent native budget test, permanent i386
    compile/smoke CI job, and `tests/rt/i386_smoke.py`.
  - `45f4569c` — v4.24.0 version metadata, README, release notes and changelog
    preparation.
- Final Linux x86_64 release candidate binary SHA-256 (built from the final
  source tree):
  `d880a8b362b7804c28b6960adc5181b29944f6acee1536d42bd310006f815e05`.
- Independent i386 binary SHA-256:
  `4b8b1a991304c6d2edcec0d3d0eb99511eb2efe1ea4549d3d91c93b23c22e24c`.

## Scope

The release incorporates the external 32-bit build fix and focused follow-up
portability maintenance only. It makes the Runtime 2.0 result-size limit
architecture-aware, fixes a related width-dependent shift in the heap-resume
state found during the audit, adds a permanent i386 compile/smoke CI job, and
updates tests/docs/version metadata. No language features, template changes,
architectural rewrites, performance campaigns, benchmark refreshes or
distribution-architecture expansion were added. The v4.23.0 benchmark/migration
evidence remains the reference for large-scale execution paths.

## Result-size limit review

`src/rt/natives/support.h` now defines:

```cpp
inline constexpr std::size_t kMaxResultBytes =
    std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 2);
```

- 64-bit: `digits=64` -> `2^62` bytes (unchanged).
- 32-bit: `digits=32` -> `2^30` bytes (1 GiB), replacing the invalid shift by 62.
- `reserve_within`/`reserve_result` reject `bytes >= kMaxResultBytes` before
  adding budget/accounting overhead, so the accepted maximum (2^30-1 on 32-bit)
  is <= libstdc++ `std::string::max_size()` (1,073,741,823) and below
  `std::vector<unsigned char>::max_size()` (2,147,483,647). On 64-bit,
  `kMaxResultBytes` (2^62) remains below `std::string::max_size()`
  (9,223,372,036,854,775,806) and vector max_size.
- `size_add()`/`size_mul()` still saturate at `SIZE_MAX`; disabled heap-budget
  mode (`Context::kNoHeapLimit`) still enforces the `kMaxResultBytes` guard;
  `BudgetedText`/`BudgetedBytes` growth, `bytes()`/`encode()`/`open_bytes()` and
  host-stream limits use the same constant and remain overflow-safe.
- The constant is an upper-bound allocation guard, not a promise that an
  allocation of that size succeeds.

## Bounded portability audit

- Reproduced the original i386 compilation failure in a genuine 32-bit Debian
  bookworm i386 environment (`getconf LONG_BIT=32`). The contributor fix built
  cleanly into an ELF 32-bit Intel i386 executable.
- Compiling the candidate for i386 with `-Wall -Wextra -pedantic` exposed a
  second width-dependent shift in `src/rt/value.cpp` (`set_resume`/`get_resume`
  shifted `std::size_t` by 32/40/48). Fixed in `e7c498c2` by assembling and
  disassembling through `std::uint64_t`; 64-bit layout/behaviour is unchanged
  and 32-bit high resume bytes are zero. Rebuild produced zero warnings.
- Audited `kMaxResultBytes`, `size_add`/`size_mul`, result allocation guards,
  `std::string`/vector limits, integer-width casts and width-dependent shifts.
  Fixed the related native-budget test's hard-coded `std::size_t(1) << 32`
  assumption and added the architecture-aware limit assertion.
- No other demonstrable production 32-bit defect was found within this bounded
  audit; full validation is limited to i386 Linux. Other 32-bit architectures
  (e.g. ARM32, big-endian) are not claimed as certified.

## Independent i386 verification

Environment and exact artifacts are in `i386/identity.md`; logs are retained
under `i386/`.

- Clean i386 build of PR #7 commit (ELF 32-bit i386), then clean rebuild after
  the heap-resume fix with zero warnings.
- `Nift v4.24.0` `version`/`about`, project init, full build, status,
  incremental one-page rebuild, targeted build, hybrid no-op and
  timestamp-preserving edit, Runtime 2.0 strings/bytes/scripting, legacy and
  `vm`/`vm-strict` templating, bundled libffi FFI with a 32-bit fixture, and
  budget overflow/disabled-budget checks (24-check `i386_smoke.py`, 106-check
  `native-budget`) passed.
- Runtime 2.0 regression runs on i386:
  - `vm_builtins.py`: 79 supported programs, 41 error programs, 22 refusals,
    2 budget stops, 0 failures.
  - `vm_int_bounds.py`: 2,682 programs, 0 failures.
  - `vm_subset.py`: 98 supported + 48 refusal programs, 0 failures.
- The permanent CI job `32-bit i386 compile and smoke` was validated on
  intermediate commit `1a022a96` in Test integrity run
  [`52156216168`](https://github.com/nift-dev/nift/actions/runs/52156216168)
  (job `161278418653`, completed success) before the final candidate freeze.

## 64-bit and local certification

- Host x86_64 build succeeded (`Nift v4.24.0`, binary
  `d880a8b362b7804c28b6960adc5181b29944f6acee1536d42bd310006f815e05`).
- `scripts/release_certify.py` passed 38/38 (0 failed, 0 skipped);
  `release-cert-summary.json` is retained in this directory after the final
  candidate commit.
- `make test-warnings` passed with GCC and Clang (zero first-party warnings).
- `native-budget` passed 106 checks on x86_64; sanitized value unit passed 83
  checks; ASan/UBSan destroy-OOM tests passed 100,870 checks and 135,332 checks
  (including the tiny in-frame buffer configuration).
- `tests/sha256_builtins.sh` (89), `tests/runtime2/host_deps.py`,
  `tests/hybrid_exp.py` (111), `tests/v423_authoritative_fast.py` (50),
  `tools/rt-vm/legacy_names.py --check` and the focused template/incremental
  suites passed on the candidate.
- Full clean Linux `test-all`, load-sensitive and build-boundary gates, plus
  64-bit cross-platform and FreeBSD certification, are recorded from the hosted
  exact-candidate CI runs in the post-release closeout below.

## Website preparation

- `nift-dev.github.io` source `stage` commit `87f1c71` and generated
  `public/main` commit `e47c4c8` update the v4.24.0 changelog (including
  contributor credit to @NuLL3rr0r and PR #7), installing page release
  references, Homebrew/Snap version references and the v4.24.0 release link.
  Built with the final v4.24.0 candidate executable (110 files). No homepage
  promotional panel was added.
- Local checks passed: agent readiness (101 sitemap URLs), canonical
  display/mirror checks, script-extension, syntax-highlight, about-example
  render; `public/install` matches canonical `packaging/install.sh` SHA-256
  `a98bdf72c2c5bd3aed0181f16e0361220b15cf02a2b96d183d98702be6d90708`.
  Publication will follow generated-before-source order after final
  certification.

## Hosted certification and publication (to append)

Exact candidate commit, tag object, required workflow run IDs/results, release
artifacts/checksums, public installer smokes, Homebrew/Chocolatey/Snap states,
website push hashes and release certification guard result are appended below
after the exact final candidate passes CI and publication completes.

## Deferred / non-core scope

- No multi-million-page benchmark campaign, Nift Labs benchmark refresh or
  migration rerun is part of this maintenance release; v4.23.0 remains the
  reference for those execution paths.
- Snap Store promotion remains maintainer-managed by Nick; Chocolatey and
  Homebrew states will be recorded in their own post-release evidence.
