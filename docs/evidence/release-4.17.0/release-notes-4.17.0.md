# Nift v4.17.0 — Large-site compact metadata and incremental memory reduction

Nift v4.17.0 is a large-site incremental-performance release. It replaces the
v4.16-era large-project page-info archive with a checksummed compact page-state
cache, compacts tracked registry memory, fixes intrinsic `page.*` members so
they no longer become hierarchy consumers, and adds optional-content mode for
metadata-driven migrations. Public language, template, filesystem and Runtime
2.0 contracts remain unchanged.

## Highlights

### Large-site incremental state and memory

- A compact `.nift/public/page-cache.bin` stores fixed 64-byte page records,
  shared string tables, dependency-id lists and a validated append log. It
  replaces the much larger raw `.info.json` archive. On the 684,443-page
  Fitzwilliam migrations the derived metadata is about **139 MiB total**
  (`page-cache.bin` 105 MiB + `tracked-cache.bin` 34 MiB), compared with about
  762 MiB in the previous candidate and an unbounded per-file metadata scan on
  v4.16.0.
- The compact page cache is validated structurally and with payload/header
  hashes. The tracked registry cache is checksummed, stores shared template
  paths once, and validates truncated/corrupt files by falling back to the
  authoritative registry. Cache corruption never produces a rebuild decision
  from invalid bytes.
- `TrackedInfo` stores the common name/title/template fields inline and moves
  rare metadata (extensions, minify, pagination, type, frontmatter, hooks and
  pipeline) to copy-on-write extras. Peak RSS for a 684,443-page warm no-op
  falls to about **270–272 MiB** and a single-record incremental pipeline to
  about **326–330 MiB**, meeting the 350 MiB stretch memory target.
- Large-project registry cache parsing is parallelised on cache miss; simple
  registries use an open-addressed record lookup when tracked order changes.

### Correctness and incremental scope

- Intrinsic `page.name`, `page.title`, `page.path`, `page.output_path`,
  `page.url`, `page.type`, `page.metadata` and `page.content` no longer record a
  hierarchy dependency. Only `parent`, `children`, `ancestors`, `descendants`
  and `siblings` depend on hierarchy structure. Adding/removing an unrelated
  page no longer invalidates every page.
- Optional-content mode (`"optional-content": true`) renders `@content` as
  empty when a content file is absent without recording a content dependency.
- Cache hardening covers truncation, random corruption, corrupt append logs,
  tracked-cache corruption, non-aligned add/delete records, output deletion,
  corrupted page metadata and clean/incremental parity. The dedicated test runs
  under AddressSanitizer/UBSan as well as the normal binary.

## Measured results (dedicated 4-vCPU / 8 GiB Linode, Fitzwilliam 684,443 pages)

| Operation | Faithful | Agent-oriented |
| --- | ---: | ---: |
| Preparation (Go engine, full) | 96.9 s | 106.1 s |
| Nift full build (`build --all`) | 246.8 s | 272.7 s |
| Search index | 2.9 s | 1.9 s |
| Complete full pipeline (prep + Nift + search) | ~347 s | ~381 s |
| Warm no-op (3 runs median) | 3.26 s | 2.98 s |
| Warm no-op peak RSS | 272 MiB | 270 MiB |
| Single-record edit complete pipeline (with targeted verification) | 6.47 s | 7.15 s |
| Single-record edit peak RSS | 330 MiB | 326 MiB |
| Add route complete pipeline (skip verification) | 10.03 s | — |
| Delete route complete pipeline (skip verification) | 10.22 s | — |
| Derived metadata (`page-cache.bin` + `tracked-cache.bin`) | 139 MiB | 139 MiB |

The memory and derived-metadata stretch targets are met. The warm no-op initial
target (<4 s) is met; the <2 s stretch target is not. Single-record edits are
close to the initial <6 s target (Nift build alone is 3.8–4.6 s), add/delete
remain around 10 s, and full build/pipeline miss their aspirational targets
(per-page template parsing/rendering and filesystem work dominate). These gaps
are reported rather than hidden.

## Additional migration results (Artic, 166,512 pages, same dedicated host)

| Operation | v4.16.0 | v4.17.0 | Change |
| --- | ---: | ---: | ---: |
| Artic faithful full build | 195.2 s | 178.8 s | faster |
| Artic agent-oriented full build | 149.6 s | 136.3 s | faster |
| Artic faithful warm no-op | 54.6 s | ~32 s | faster |
| Artic agent-oriented warm no-op | 51.0 s | ~33 s | faster |

The Artic host is metadata-latency sensitive because output/content paths use
many unique directories; both versions show large host/cache variance there,
so the same-host comparison is reported rather than the older faster-host
absolute figures.

## Compatibility and certification

- GCC and Clang warning walls pass; the required Linux regression certification
  aggregate passes 27/27; ASan/UBSan hardening, crash-recovery, incremental
  state-transition, pagination, hooks, build-pipeline, sidecar-cache and
  large-site scaling gates pass.
- Release rehearsal workflow run `50568606871` passed all platform jobs:
  Linux x86_64, macOS arm64, macOS x86_64, Windows x86_64, package-ecosystem
  contract, version consistency, public-installer preflight and warnings.
- The full competitive eight-suite refresh and post-release four-migration
  publication remain post-release campaign tasks and are not claimed as
  completed in these notes.
