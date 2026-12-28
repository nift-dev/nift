# v4.24.0 independent i386 validation identity

- Environment: Debian bookworm i386 (`debian:bookworm-slim`, OCI architecture
  `386`) rootfs extracted into `/home/nick/Repositories/nift/v424-work/i386-rootfs`
  and run through `bwrap` on the x86_64 host kernel (native IA32 execution).
- Compiler: Debian `gcc (Debian 12.2.0-14+deb12u1) 12.2.0`, native i386 target
  (`i686-linux-gnu`); `getconf LONG_BIT` = `32`; `uname -m` reports the host
  x86_64 kernel, while every built binary is an ELF 32-bit Intel i386 executable.
- Source under test: exact PR #7 commit `af2e1e637efba08d54f0e1834124dec177f1b149`
  plus the follow-up width-safety and CI/test changes in this release tree.
- Original failure reproduced on `kMaxResultBytes = static_cast<std::size_t>(1) << 62`:
  `right operand of shift expression '(1 << 62)' is greater than or equal to the precision 32 of the left operand`.
- Contributor-fix build: clean, no errors; generated `ELF 32-bit LSB pie executable, Intel i386`.
- Earlier portability-only i386 binary SHA-256 (after `src/rt/value.cpp`
  width-safety fix):
  `4b8b1a991304c6d2edcec0d3d0eb99511eb2efe1ea4549d3d91c93b23c22e24c`.
- Final candidate i386 binary SHA-256 (includes targeted-fix, cancellation and
  memory changes): `0ee595750569231649058d81855d1b7893d7bb569474cd73f3d9d86c53466b7a`;
  clean incremental rebuild with zero warnings (`final6-build.log`), passes
  i386 smoke 24 checks, portable cancellation smoke and memory regression
  25 checks (`final6-smoke.log`).
- Final x86_64 Linux candidate binary SHA-256:
  `a34d21ce8a4f455840ed3b39705cb71578b5f06536d307bb4ec43c5348f94c2b`.
- Measured width limits:
  - 64-bit: `std::numeric_limits<size_t>::digits=64`,
    `std::string::max_size()=9223372036854775806`,
    `std::vector<unsigned char>::max_size()=9223372036854775807`,
    `kMaxResultBytes=4611686018427387904` (2^62).
  - 32-bit: `digits=32`, `std::string::max_size()=1073741823`,
    `std::vector<unsigned char>::max_size()=2147483647`,
    `kMaxResultBytes=1073741824` (2^30); `reserve_within` refuses
    `bytes >= kMaxResultBytes`, so the accepted maximum (2^30-1) equals the
    libstdc++ string max_size and leaves vector max_size larger.
- Evidence logs in this directory:
  - `original-build-failure.log` — unpatched main compile failure.
  - `contributor-fix-build.log` — clean build of PR #7 commit.
  - `width-fix-build.log` — clean rebuild after the heap-resume width fix
    (zero compiler warnings).
  - `smoke-and-native-budget.log` — smoke + native budget (`24` smoke checks,
    `106` budget checks, 0 failures).
  - `vm_builtins.py_--nift__work_nift_--jobs_2.log` — 79 supported programs,
    41 errors, 22 refusals, 2 budget stops, 0 failures.
  - `vm_int_bounds.py_--nift__work_nift_--jobs_2.log` — 2,682 programs,
    0 failures.
  - `vm_subset.py_--nift__work_nift_--jobs_2.log` — 98 supported + 48 refusal
    programs, 0 failures.
  - FFI i386 smoke (compiled 32-bit shared library with `nift_ffi_add_i64`)
    returned `5` under `NIFT_VM=0`; included in the 24-check smoke script.
