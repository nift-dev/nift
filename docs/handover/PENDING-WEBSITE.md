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

None for v4.22.0. The v4.22.0 release website preparation is complete in
website generated `public/main` commit `a40fbe5` and authoritative source
`stage` commit `cff22ac` (in required generated-before-source order), built
with the exact final candidate executable. It updates installation/version
references, changelog, incremental-builds guidance, command reference for
`nift track --batch`, and the v4.22 metadata/VM notes. Local checks passed:
transformation routes/metadata/20247 references, 101 agent-ready sitemap URLs,
canonical display, script extension and syntax-highlight checks; the optional
Playwright about-render smoke is unavailable in this environment. Push
`public/main` then `stage` as part of the release publication sequence (not
before the release tag/publication).

The v4.21.0 website and lab updates are published: nift-dev.github.io source
`fc09855` / public `2afc006`, and lab.nift.dev source `9114e76` / public
`46fbe23` (Natural History Museum exact-final v4.21.0 agent/faithful
targeted-build tables, metadata tradeoff and verification). Both live sites
were verified after deployment.

## Completed items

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
