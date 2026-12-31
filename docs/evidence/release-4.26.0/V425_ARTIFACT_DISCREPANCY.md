# v4.25.0 release artifact discrepancy investigation

## Findings

| Source | Archive SHA-256 | Binary SHA-256 | Binary size | `.comment` | ELF ISA note (`GNU_PROPERTY`) | GLIBC requirement |
|---|---|---|---:|---|---|---|
| Campaign-certified archive (`v425-work/release-4.25.0/...tar.gz`) | `039b1b52…` | `505eecf1…` | 12,569,520 | GCC 15.2.0-16ubuntu1 | baseline x86-64 only | GLIBC_2.38 |
| Public release asset (`nift-dev/nift` release v4.25.0) | `61e41cd4…` | `2c50eeaf…` | 12,649,840 | GCC 15.2.0-16ubuntu1 | baseline, **x86-64-v2, x86-64-v3** | GLIBC_2.38 |

- Both archives contain identical README/LICENSE/THIRD_PARTY_NOTICES and the same `Nift v4.25.0` executable version/behaviour; both were built from source containing the v4.25 product code. The difference is not source drift or a changed release binary feature set.
- Rebuilding `a1e63417` locally with the same compiler + default Makefile flags reproduces the campaign binary's baseline-only ISA note and symbol sizes (`run_cli` 0xbf1b).
- Compiling the same source with `-march=x86-64-v3` reproduces the published binary's symbol size exactly (`run_cli` = 0xce48) and its ELF ISA requirement (x86-64-v2/v3). A local full v3 build produced the exact same binary byte size (12,649,840) as the published asset, with residual byte differences attributable to build-machine/library/toolchain provenance differences (a 1.09M-byte diff across unknown object order/build IDs; build environment was not recorded by the release workflow).
- The public release workflow `.github/workflows/release.yml` runs `make -j2` without pinning `CXXFLAGS`, `CFLAGS`, compiler package revision or CPU baseline. The runner/host toolchain at publication injected `-march=x86-64-v3` (or equivalent environment flags), while the certified campaign archive was built for baseline x86-64. Neither provenance nor reproducible-build checks were recorded at publication.

## Conclusion

This is a **release-pipeline reproducibility and artifact provenance defect**, not an expected source-code difference: the two v4.25 Linux assets are not byte-reproducible and the public asset has a higher CPU/ISA requirement (x86-64-v3) than the certified archive. It is not appropriate to rewrite the v4.25 tag or assets. For v4.26:

1. Pin compiler/toolchain versions and explicit baseline build flags (no `-march=native` or host environment overrides) and record them with source commit, tree, archive/binary hashes, and build container image in the release manifest.
2. Add a clean reproducible-build verification job (two independent clean builds/containers; compare binaries or normalized ELF sections) before publication.
3. Record whether any published binary requires x86-64-v2/v3 and document minimum CPU/glibc requirements; prefer baseline x86-64 for default Linux releases or publish an explicit v3 variant.
4. Preserve both v4.25 hashes in provenance documentation; do not mutate existing v4.25 assets/tags.
