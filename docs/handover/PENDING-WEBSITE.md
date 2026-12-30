# Pending Nift website changes

## Purpose

This is the internal queue for Nift implementation changes that require matching
updates in the separate public website repository before the supporting Nift
version is released. It prevents release-coupled documentation work from being
forgotten without treating the website as frozen during normal development.

Do not put ordinary independent website improvements here. They may be developed,
built and published through the website's normal workflow whenever appropriate.
Add an item here only when publishing it too early would describe behavior that
the current public Nift release does not yet support, or when omitting it from the
next release would leave the website inaccurate.

## Working procedure

1. When a Nift change creates website work, add an item in the same development
   checkpoint or commit series. Record the behavior, intended website sections,
   earliest supporting Nift version, and any timing constraint.
2. Keep the item current if implementation semantics or the target release
   changes. This file is the queue of record; do not rely on chat context.
3. Continue unrelated website work normally. A pending release-coupled item does
   not block other website commits or deployments.
4. During release preparation, review every open item against the candidate.
   Implement all items targeted at that release in the website source, build the
   website with the exact candidate Nift executable, and verify the generated
   site and examples.
5. Record the website source and generated-site commits in the release report.
   Remove completed queue items in the Nift release-preparation commit. If an
   item is deliberately deferred, update its target version and record that
   decision rather than silently carrying stale wording forward.
6. Do not tag the Nift release while an item targeted at that version remains
   unresolved.

Use this compact shape for new entries:

```markdown
### Short change name

- Status: pending
- Earliest release: X.Y.Z
- Website scope: pages/examples/downloads that must change
- Required update: concise description of the public wording or example
- Timing: why it must not be published early, if applicable
```

## Open items

### v4.25.0 task runner documentation and Lab report

- Status: prepared locally, pending publication after v4.25.0 release approval
- Earliest release: 4.25.0
- Website scope: nift.dev Tasks docs (15 pages + new `docs/tasks/examples`),
  installing/changelog/commands/configuration/llms/agents/sitemap/sidebar and
  `lab.nift.dev` new report `benchmarks/task-runner-v425/`
- Required update: publish the prepared source/generated changes only with the
  v4.25.0 release, after exact-candidate build and live verification
- Timing: content describes v4.25.0; do not publish before the release tag
- Local preparation: built with candidate `505eecf…`; nift.dev 126 tracked
  files, agent-readiness 117 sitemap URLs, canonical/script/syntax checks
  passed; Lab report built and validated (unrelated pre-existing `lefttosolve`
  source-palette errors remain outside this item); neither repository was
  committed or pushed.

None open for v4.24.0, v4.23.0 or v4.22.0. The v4.24.0 website update was
published generated-before-source after the v4.24.0 tag: generated
`public/main` commit `104fc23` (history `2f06326`, `e47c4c8`) before
authoritative source `stage` commit `3543c61` (history `fb45940`, `87f1c71`),
built with the exact v4.24.0 candidate executable. It documents the v4.24
portability/targeted/cancellation/memory changes, version/install/Homebrew/Snap
references and contributor credit. Live `/docs/changelog` and
`/docs/installing` show v4.24.0; live `/install` matches canonical
`packaging/install.sh` SHA-256
`a98bdf72c2c5bd3aed0181f16e0361220b15cf02a2b96d183d98702be6d90708`.

The v4.23.0 website publication is complete:
generated `public/main` commit `f108202` was pushed before authoritative source
`stage` merge `dcfd796` (built with final candidate v4.23.0, 110 files; remote
`origin/stage` `27a6502` / generated `origin/main` `8f44103` reconciled;
backups `backup-v423-website-source`/`backup-v423-website-public` retained).
Live `/docs/configuration` and `/docs/incremental-builds` contain the v4.23
metadata-filtered `hybrid`/`hybrid-exp` alias guidance, and live `/install`
matches canonical `packaging/install.sh` SHA-256
`a98bdf72c2c5bd3aed0181f16e0361220b15cf02a2b96d183d98702be6d90708`. Checks
passed: agent readiness (101 sitemap URLs), canonical display, script extensions,
syntax highlighting, about example and direct candidate fixture comparison.

The v4.22.0 release website preparation is complete in
website generated `public/main` commit `a40fbe5` and authoritative source
`stage` commit `cff22ac` (in required generated-before-source order), built
with the exact final candidate executable. It updates installation/version
references, changelog, incremental-builds guidance, command reference for
`nift track --batch`, and the v4.22 metadata/VM notes. Both trees were pushed in the required generated-before-source order after the
v4.22.0 release tag was created; live `/docs/installing` and `/docs/changelog`
contain `v4.22.0`, and live `/install` matched the repository script
byte-for-byte. Local checks passed: transformation routes/metadata/20247
references, 101 agent-ready sitemap URLs, canonical display, script extension
and syntax-highlight checks; the optional Playwright about-render smoke was
unavailable in this environment.

The v4.21.0 website and lab updates are published: nift-dev.github.io source
`fc09855` / public `2afc006`, and lab.nift.dev source `9114e76` / public
`46fbe23` (Natural History Museum exact-final v4.21.0 agent/faithful
targeted-build tables, metadata tradeoff and verification). Both live sites
were verified after deployment.

## Completed items

The v4.24.0 website update was published as recorded in Open items (generated `public/main` `104fc23` before source `stage` `3543c61`).

Move durable historical context to the relevant release record when useful; do
not let this file become a second changelog.

The v4.21.0 targeted-build website update was completed in source `fc09855`
(changelog, installation references, incremental-builds and how-Nift-works),
documenting indexed V5 tracked metadata, full source digest, lazy targeted
loading and the delta overlay.

The v4.22.0 tracking/cache/template-VM update was prepared in generated
`a40fbe5` and source `cff22ac` as described above (published after release).

The template-less tracked-entry documentation was completed in the website
source/generated checkpoints for Nift 4.0.1. It covers direct parsed content,
ordinary `@content` templates, historical empty-string compatibility, dependency
replacement, and removal of identity CSS/JavaScript template guidance.

The v4.0.3 language/pagination/installer documentation has continued to track the candidate. It covers exactly-one rendered `@content`, logical conditions, lazy ternary rendering, `@join`, UTF-8-safe `@substr`, pure `$[expression]` arithmetic, pagination configuration/runtime metadata and relative/absolute `@pathtopage`, plus the immutable composable collection/aggregation surface through `@reduce`. The website also documents the functional-programming flavour and its deliberate no-mutation boundary, the installer endpoint, the successful Store-built strict-Snap validation (including project-local `.nift/` state), and updated reliability evidence.
