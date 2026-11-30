# Nift v4.13.0 release verification

## Identity

- Version: `4.13.0`
- Release commit: `a703876c1b56434b8295413997321bb055c225d5`
- Release tree: `74c440ad30f96af39a2b4676958f4f0130b485ee`
- Annotated tag: `v4.13.0`, object `882c464a899e534aadab44c527b924cca39d238e`,
  peels to the release commit above.
- Branch: `main`
- GitHub release: <https://github.com/nift-dev/nift/releases/tag/v4.13.0>
- Release workflow: `Release artifacts` run #77 (`46331968575`), conclusion
  success.

The release body equals `release-notes-4.13.0.md` apart from GitHub's trailing
newline.

## Pre-tag gates

- Release artifacts rehearsal 4.13.0: PASS — run #76 (`46329581985`) — candidate
  SHA `a703876c1b56434b8295413997321bb055c225d5`. All four native archive jobs,
  installers, warnings, package ecosystem contract and the rehearsal aggregate
  passed; publish was skipped.
- Deep guards run `46329578763`: all jobs PASS (parser fuzz, sanitized core
  lifecycle, watch endurance, incremental equivalence, checkpoint-6 integration,
  package ecosystem, NRS contract, first-party warnings).
- Six hosted certification workflows passed on candidate
  `4794a8989547dcb50263cd59aa8da044eb2ccd8e`; subsequent commits changed release
  documentation, first-party warning cleanup and release/deep workflow wiring,
  not release behaviour. Exact release-rehearsal and publication gates passed on
  the final commit above.
- First-party warnings: PASS, GCC and Clang.
- Version consistency: PASS (`4.13.0` executable and Snap metadata).
- Package ecosystem contract: 12/12 PASS.
- Public installer preflight: PASS; `https://nift.dev/install` byte-identical to
  `packaging/install.sh`, SHA-256
  `a98bdf72c2c5bd3aed0181f16e0361220b15cf02a2b96d183d98702be6d90708`.

## Published assets

| Asset | SHA-256 |
| --- | --- |
| `nift-4.13.0-linux-x86_64.tar.gz` | `d93760ba7b270b9492e9dd7271ba75668855c79cea24294beb87fb9e47e1e15a` |
| `nift-4.13.0-macos-arm64.tar.gz` | `2436e4245bb00ecf19f41f4a8cfe5c2cf1de723941dbcb1c3f3e6f387f183fdf` |
| `nift-4.13.0-macos-x86_64.tar.gz` | `102a3e0526679e8aaee3c484cdb96dc2da7e5bafbbf86acebe780e3ee4a0ce2a` |
| `nift-4.13.0-windows-x86_64.zip` | `a59c2f9bca90b106e868b6f905f716e466c2da746b093ab0cb1a7b45caf6fe68` |
| `SHA256SUMS` | verified with `sha256sum -c` |

`SHA256SUMS` and all four archives were downloaded from the public release and
verified. The Linux archive was extracted fresh; the binary reports
`Nift v4.13.0` and fresh-project `init`, `build --all` and `status` pass. The
macOS archives contain `nift`, `README.md`, `LICENSE` and
`THIRD_PARTY_NOTICES.md`; the Windows ZIP contains `nift.exe`, `README.md`,
`LICENSE` and `THIRD_PARTY_NOTICES.md`.

## Installer verification

`installer-public-smoke` passed on Linux x86-64, macOS arm64 and macOS x86-64:
the live public installer was byte-identical to the tagged script, installed the
exact release, and a fresh `init`/`build`/`status` project passed.

## Package-manager state

- Homebrew: not manually modified, tapped or formula-updated. The external
  automatic Homebrew propagation is pending.
- Chocolatey: not submitted in this operation; separate manual phase pending.
- Snap: maintainer-managed and not promoted in this operation.
- Flathub: externally maintained legacy listing, untouched.
- Distribution verification: not run; run after package channels propagate.

## Local acceptance

The release production code passed the local Runtime 2.0 acceptance campaign:
42/42 aggregate suites, adversarial 39,633 programs with zero non-approved
differences, former replay 1,645 with zero failures, package suite 12/12 in
VM-default, `NIFT_VM=require` and legacy modes, safety 1,163/1,163,
assignment family 94/94, const admission 13/13, mutation 12/12, and ASan/UBSan/
LSan.
