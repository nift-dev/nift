# Nift v4.26 Release Engineering Report

## Certified source and artifacts (local rehearsal candidate)
- Code-freeze candidate commit: `02a7026c2c0562483d52e64fa85050f13087db79`
- Source tree: `02cb26549848dc9ef8be6660e79b0c7ef0355b12`
- Linux x86-64 executable SHA-256: `0d9825a92edfed3d48e5d85105432f1799a28d0ec38eed9e6459a0d1f72eeb27`
- Linux x86-64 archive SHA-256: `77ff0ed75218bae6504871c08324614b89ce80fffdf6f60e5c56abf57495af7a` (see `V426_CERTIFIED_ARTIFACT_CHECKSUMS.sha256`)
- Release candidate identifier: `rc-rehearsal-02a7026c` (local single-platform rehearsal; full 4-platform matrix is produced by the release workflow on a real candidate run).
- Build contract: `release/build-contract.json` pins Linux GCC 15.2.0, `-march=x86-64 -mtune=generic` for Nift/C/C++ and vendored libffi, glibc maximum 2.38, Windows/macOS architecture baselines and compiler families.
- Binary was built with `scripts/release_build.py --target linux-x86_64 -- make -j20`; rebuilt twice with the same contract and reproduced SHA-256 `0d9825…` exactly.

## Immutable release pipeline
`release.yml` now builds candidates once, uploads immutable archives + provenance, then `certify-artifacts` (matrix) extracts each exact archive and runs black-box website/task/runtime certification; `cpu-compatibility` runs the exact Linux archive under QEMU CPU models with a v3 negative control; `candidate-manifest` creates the immutable manifest binding commit/tree, archive/executable hashes, CPU ISA, and exact-artifact evidence; `publish`/`rehearse` verify manifest and rerun negative controls; `verify-published` downloads public assets and rechecks byte identity. Publication does not compile anything.

## Release integrity controls
`V426_RELEASE_INTEGRITY_CONTROLS.json` records 15 controls: positive control passes; modified executable/archive, wrong archive checksum, wrong source/tree SHA, wrong candidate, missing/expired artifact, failed certification, older-commit certification, missing required platform, incompatible v3 ISA, wrong tag target, and stale manifest are all rejected.

## CPU compatibility
`V426_CPU_COMPATIBILITY.json`: baseline ELF note `x86-64-baseline`; functional tests (version/help/website full+noop+targeted/task execute+cache restore/Runtime 2.0 eval) pass under qemu64, Nehalem, Westmere, SandyBridge, IvyBridge, Haswell and EPYC. Deliberately `-march=x86-64-v3 -mneeded` negative probe is rejected.

## Package distribution
`V426_DISTRIBUTION_CERTIFICATION.json` records the audit: installer fresh + v4.25→v4.26 upgrade to exact certified hash pass; Snap `--classic` workflow bug corrected; Chocolatey/Homebrew boundaries documented. No production package/release was published.

## Limitations / blocked items
- Local environment lacks macOS/Windows/ARM native runners and Linode API token; the full 4-platform candidate build/certification and final dedicated-host performance rerun require CI/authorized Linode. Release candidate manifest here is explicitly single-platform local rehearsal; the workflow is configured to reject missing mandatory platforms, evidence, checksums or reviews.
- Independent review findings are recorded in `V426_INDEPENDENT_REVIEW_FINDINGS.md`; material P0 workflow-commit and evidence-binding issues were corrected after review. Remaining accepted boundaries: read/stat directory-cache fast path prioritises website throughput (writes remain stale-safe); non-Linux ISA baseline is enforced through contract flags/provenance rather than an ELF-note gate; package channels not published or promoted.
- Some 1000-page CI half-widths exceed 3% on ~10ms workloads; raw medians/CPU/RSS and limitations are retained rather than claiming statistical precision that was not attained.
