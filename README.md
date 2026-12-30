# Nift ⚡

Nift is a fast, lightweight and flexible website generator written in C++. It tracks content, templates and dependencies so it can rebuild only the files that need rebuilding, while leaving the rest of your web stack entirely up to you.

Nift can be used for simple websites, documentation, generated text assets, or as a build layer alongside JavaScript, TypeScript, React, APIs and other tools.

For documentation, examples and downloads, visit **[nift.dev](https://nift.dev)**.

## Project status

Nift has completed its planned Checkpoints 0–10 deliberate hardening campaign and the v4.2–v4.8 language, runtime, shell, packaging and embedding campaigns, followed by the Runtime 2.0 compatibility, cross-platform, and v4.19–v4.24 performance, cancellation and incremental metadata campaigns. Nift v4.25.0 expands Nift into a dependency-aware, cache-aware task runner for agentic development, CI and monorepos while preserving the website generator's existing build semantics and fast paths: declarative task graphs, parallel and resource-aware scheduling, deterministic content-addressed result caching, verified artifact restoration, outputless task caching, shared caches across Git worktrees with concurrent in-flight deduplication, parameterised tasks, structured JSON reports, dry-run/explain output, and cache inspection/maintenance. See [docs/TASKS.md](docs/TASKS.md) and the [v4.25.0 release notes](docs/evidence/release-4.25.0/release-notes-4.25.0.md).

## Features

- Fast, multithreaded builds and incremental rebuilds
- Conventional script function declarations (`fn name(args) { ... }`) alongside `fn(name(args)) { ... }`, including async and variadic forms
- General-purpose named tasks and dependency-aware, cache-aware task runner in `.nift/config.json`, with `nift run`, `nift tasks` and `nift cache`
- Declarative task graphs, parallel/resource-aware scheduling, content-addressed result caching and verified artifact restoration
- Shared task caches across Git worktrees and in-flight deduplication for concurrent processes
- Structured JSON reports, dry-run/explain diagnostics and cache maintenance
- Simple templating with exactly-one rendered `@content`, `@input(...)`, `@path(...)`, `@dep(...)`, `@getenv(...)`, `@ent(...)`, structured inline or file JSON via `@json(...)`, Markdown/AsciiDoc/reStructuredText conversion via `@markup(...)`, project contracts via `$[...]`, bounded `@for` / `@if` control flow, short-circuit logical conditions, lazy ternary rendering, `@join`, UTF-8-safe `@substr`, and opt-in multi-output pagination
- Modified-time, hash and hybrid incremental build modes
- File and directory dependency tracking
- Automatic and explicit dependency support
- Human-friendly build errors with source locations
- `status` command showing what needs rebuilding and why
- Continuous `build --auto` mode
- JSON-based project and build metadata
- No prescribed frontend framework or application architecture
- Small native C++ executable with no runtime framework dependency

## Getting started

Build and install Nift:

```bash
make
sudo make install
```

For faster development builds, use the machine's cores (the default Make build
is serial):

```bash
make -j$(nproc)
```

Build lifecycle:

```bash
make            # incremental build (reuses the vendored libffi cache)
make clean      # remove Nift build products; PRESERVES the reusable libffi cache
make clean && make -j$(nproc)   # fast full Nift rebuild without re-bootstrapping libffi
make distclean  # fully cold state: also removes .build and the libffi cache
make pristine   # alias for distclean
```

On Unix-like systems this installs `nift` to `/usr/local/bin` by default. Custom prefixes and package staging are supported, for example:

```bash
make install PREFIX="$HOME/.local"
make install DESTDIR="/tmp/package-root" PREFIX="/usr"
```

Use `make uninstall` with the same `PREFIX` if you want to remove a manual installation.

Create a project:

```bash
mkdir my-site
cd my-site
nift init
```

The standard starter is HTML. Use `--ext=.php` (or another extension) for a
different generic project, or prepare a supported static host directly:

```bash
nift init --target=vercel
nift init --target=cloudflare
nift init --handover
```

`--handover` also writes a canonical `HANDOVER.md` in the project root so the
project is ready for AI-assisted and human-directed work.

A new project contains a persistent `.nift/.lock` file. It is Nift's normal
concurrency infrastructure: it exists so simultaneous Nift commands serialize
safely, and it stays after every build. Its presence does **not** mean a command
is running and never requires repair — unlike `.nift/.unfinished`, which is
evidence that a mutating operation was interrupted before Nift could confirm
its derived state. The next `nift build` recovers `.unfinished` automatically,
the same as `nift build --repair`. An ordinary build error (a template or
expression error, a missing file, a failing script or hook) never leaves it:
the build fails with a non-zero status, failed pages are listed in
`.nift/failed.json` and rebuilt by the next build once the problem is fixed. A
failed page keeps its last good output, except when it had none, when a page
without build scripts fails after its output was written (or its own inline
`@script` wrote it), or for files a script wrote outside the page's outputs.

**Safe cancellation and resumption.** In v4.24, pressing Ctrl-C during an
ordinary `nift build` (or sending SIGINT/SIGTERM on POSIX; Ctrl+C/Ctrl+Break on
Windows) requests a graceful cancellation instead of killing the build. Nift
stops scheduling pages, finishes or safely abandons in-flight work, commits
completed pages, records unfinished pages as pending in `.nift/failed.json`,
releases the lock and `.unfinished`, and exits with status 130 (SIGINT/Ctrl-C)
or 143 (SIGTERM). A plain `nift build` then resumes only the remaining work;
targeted builds keep normal targeted semantics while preserving pending global
work. A second signal (or a worker that does not stop within the bounded grace
period) terminates immediately and leaves `.unfinished` for conservative
automatic recovery. External build commands are terminated on cancellation;
Nift hooks using the built-in interruptible sleep or template loops unwind
promptly. **Unexpected termination** (SIGKILL, out-of-memory kill, terminal or
OS crash, power loss) still leaves `.unfinished` and is recovered by the next
build with the full conservative repair path (`nift build --repair` remains
available explicitly). See [docs/BUILD-DIAGNOSTICS.md](docs/BUILD-DIAGNOSTICS.md#cancelling-and-resuming-a-build)
for details and limits.

`.nift/.lock` is automatically ignored by the generated `.gitignore`, so it is
never committed. Do not delete it while Nift may be running, and do not create
it by hand — older projects acquire it automatically on their next build.

See [`docs/PLATFORM-TARGETS.md`](docs/PLATFORM-TARGETS.md) for the supported
targets, generated files, extension contract, and platform boundaries.

Build incrementally (rebuilds only what changed):

```bash
nift build
```

Rebuild every tracked page:

```bash
nift build --all
```

Or watch continuously:

```bash
nift build --auto
```

### Previewing locally with `nift serve`

Build, then serve the output directory over HTTP:

```bash
nift build
nift serve                  # http://127.0.0.1:8000/
nift serve --port 8080 --host 0.0.0.0
nift serve --dir dist       # any directory, inside or outside the project
```

`nift serve` is a convenience wrapper for
`python3 -m http.server PORT --bind HOST --directory DIR`. It requires
**Python 3.8 or newer** on `PATH` (`python3` or `python`; on Windows the `py`
launcher or a `python.exe`); Nift never installs it. It serves the project's configured output directory,
reports a clear error if that directory does not exist yet (run `nift build`)
or if the port is already in use (a best-effort check: Python reports a port
taken in the meantime), and stops with Ctrl+C. `nift serve --help` lists the
options. It does not build, watch or
reload: run `nift build` (or `nift build --auto` in another terminal) to
update the files it serves.

It is for **local development only**. Python's `http.server` is not a
production server; deploy the output directory with a real web server or
static host.

Run:

```bash
nift commands
```

for the built-in command reference.

## Project tasks

Projects can define named tasks in `.nift/config.json` (the `tasks` object may
also sit at the top level of that file). A task value can remain a simple shell
command string, or declare a structured task with dependencies, inputs,
outputs and opt-in result caching:

```json
{
  "config": {
    "tasks": {
      "dev": "npm run dev",
      "build": {
        "command": "npm run build",
        "inputs": ["src/**", "package.json"],
        "outputs": ["dist/**"],
        "cache": true
      },
      "test": {
        "command": "pytest -q",
        "dependsOn": ["build"],
        "inputs": ["src/**", "tests/**"],
        "cache": true
      },
      "deploy": {
        "script": "scripts/deploy.f",
        "dependsOn": ["test"],
        "cache": false
      }
    }
  }
}
```

```bash
nift init --tasks      # create a task-only project (no website content needed)
nift tasks             # list configured tasks (--json, --graph)
nift run               # list configured tasks
nift run build         # run a task or a dependency graph from the project root
nift run --roots build test  # run multiple root tasks in one invocation
nift run test -- -k fast
nift run test --dry-run --explain
nift run test --json
nift cache status      # inspect, verify, prune or clean the local cache
```

Tasks run as shell commands or native Nift scripts, so quoting, arguments,
pipelines, redirection and conditional commands work as they do in the platform
shell. Multiple root tasks require `--roots`; without it, `nift run <task>
[args...]` keeps the historical single-task forwarding semantics (remaining
words are passed to the task even if they match other task names). Declared tasks add dependency ordering, worker/resource-limited parallel
execution, incremental skipping, deterministic content-addressed result caching
(including outputless checks), verified artifact restoration, shared caches across
Git worktrees, in-flight deduplication across concurrent processes, structured
JSON reports and cache maintenance. Caching is opt-in: tasks that touch external
mutable state or are non-deterministic must leave `cache` false.

Legacy command-string tasks keep the existing fast path and CLI forwarding
semantics. The task runs in the project root with the current environment and
inherits standard input, output and error. On POSIX, Ctrl-C, SIGTERM, SIGHUP and
Ctrl-Z are forwarded to the task's process group; interactive and long-running
processes keep their terminal. A task whose command is a single simple command
receives arguments after the task name appended as quoted words. A command with
shell operators, comments, newlines or arithmetic receives them as POSIX
positional parameters (`$@`/`$1`...) instead, so arguments can never become
shell syntax; on Windows forwarding to a complex command is refused. Exit
codes and signals propagate. Recursive `nift run` invocations for the same task
in the same project are detected and refused. On Windows, arguments containing
spaces and empty arguments are preserved; arguments containing embedded double
quotes, `%`, `!` or line breaks are refused because they cannot be passed
safely through `cmd.exe` (a literal `%` or `!` would be expanded, and an
embedded quote would change the argument boundary). The refusal is deliberate
and deterministic, never silent rewriting. On Windows the task and any
descendants it starts belong to a job object that is killed when Nift exits, so
cancelling or killing Nift cleans up the whole task process tree. Windows task
behaviour requires native certification, not the POSIX smoke test. A tasks-only
`.nift/config.json` does not require `.nift/tracked.json`. Standalone scripts
still run directly with `nift scripts/build.f`.

See [docs/TASKS.md](docs/TASKS.md) for the complete task schema, cache
correctness and portability rules, shared-cache/worktree guidance, resource
scheduling, diagnostics and examples.

## Example

A Nift template can be as simple as:

```html
<!doctype html>
<html lang="en">
<head>
    @input("templates/head.html")
</head>
<body>
    @content
</body>
</html>
```

Nift renders the tracked page's content at `@content`, processes inputs and dependencies, and records enough information to make subsequent builds incremental.

Hash and hybrid builds keep dependency hashes per consumer. Native tracked dependency reads record the bytes Nift consumed; a targeted build advances only the consumers it rebuilds. Existing metadata without these snapshots rebuilds once automatically in hash/hybrid mode. Modified mode remains timestamp-based.

Build inputs are expected to remain stable while a consumer executes. Nift supports dependency changes between builds and scheduled producer transitions within its build graph. Detectable changes to declared inputs during an external custom build reject certification; arbitrary external ABA changes during opaque reads are outside this consistency contract. FileValue reads do not automatically declare dependencies: use explicit dependency declarations for files that must invalidate the consumer.

Treat templates, scripts, packages, imports and configured or discovered hooks as trusted project code. Nift is not a sandbox for hostile repositories. Process and filesystem-root controls restrict selected Nift APIs; they are not an operating-system sandbox.

Structured project data can be loaded directly from JSON:

```html
@json(site, "data/site.json", "schemas/site.schema.json")
<h1>$[site.title]</h1>
<p>$[site.sections[3].items[0].label]</p>
```

JSON object/member and array/index access can be chained arbitrarily. The optional third argument validates the document against Nift's documented JSON Schema subset before binding it. Both data and schema files automatically become page dependencies, and parsed documents are shared immutably across pages during a build.

When structured data needs repetition or selection, Nift keeps the control-flow surface deliberately small:

```html
@for(item : site.items by item.title asc){
    @if(item.visible){
        <a href="$[item.url]">$[loop.index]. $[item.title]</a>
    }
}
```

Objects can be iterated with `@for((key, val) : object){...}`. Loops expose reserved lexical metadata through `$[loop.index]`, `$[loop.index0]`, `$[loop.first]`, `$[loop.last]` and `$[loop.length]`, and can be stably ordered with `by ... asc|desc`. Pure `$[...]` value expressions support numeric `+`, `-`, `*`, `/` and integer-valued `%`, comparisons, `!`, short-circuit `&&` / `||`, and parentheses with conventional precedence. Conditions use the same value-expression semantics and truthiness rules. Lazy `$[condition ? true : false]` rendering uses the shared evaluator and parses only the selected branch. Small `@join` and UTF-8-safe `@substr(value, pos, length)` helpers cover presentation-oriented string work without introducing a general scripting runtime.

A tracked entry can also opt into pagination with a positive `items-per-page` value. `@item{...}` captures rendered items, exactly one `@paginate` inserts the paginated result, pagination templates receive `$[paginate.items]`, `$[paginate.current]`, `$[paginate.total]`, `$[paginate.first]`, `$[paginate.last]`, `$[paginate.previous]` and `$[paginate.next]`, and `@pathtopage(n)` resolves absolute generated page links. Signed forms such as `@pathtopage(+1)`, `@pathtopage(-1)` and `@pathtopage(+$[offset])` resolve relative to the current pagination page. The complete generated page set remains one tracked dependency/invalidation unit even though its pages may render concurrently.

## v4.3 language surface

The v4.3 language surface (implemented and certified) adds signed 64-bit integers, compound assignment and `++`/`--`, mutable arrays, native stack/queue/priority/map/set collections, first-class lambdas and lexical closures, higher-order collection operations, runtime introspection (`type()`/`is_*()`), null-safe access and defaulting (`??`, `?.`, `?[]`), flat destructuring, `range()`, symbolic integer-backed enums, expression-valued array and object literals, and the intrinsic page hierarchy (`page`, `page(name)`, `parent`/`children`/`ancestors`/`descendants`/`siblings`). `map` and `set` preserve insertion order; sorted variants provide comparison order. See `docs/handover/V4.3-LANGUAGE-CAMPAIGN.md` for the frozen contract, checkpoint evidence and final release-hardening record.

## Documentation

Full documentation is available at **[nift.dev](https://nift.dev)**.

The website covers installation, project structure, tracking, templates, dependencies, incremental builds, configuration, commands and examples.

## Building from source

Nift requires a C++17-capable compiler and GNU Make. The supported build uses the standard C++ library and pthreads; there is no project-local runtime/package dependency tree.

```bash
make
```

Linux i386 (32-bit) builds are covered by a compile and smoke CI job; v4.25 additionally passed the i386 task-runner suite (718 checks plus the 95-check portable suite) and website smoke under the i386 rootfs. The portable task suite runs on Linux, macOS, Windows and FreeBSD in CI; other 32-bit architectures still require their own platform certification. See the [v4.25.0 release notes](docs/evidence/release-4.25.0/release-notes-4.25.0.md) and [v4.24.0 release notes](docs/evidence/release-4.24.0/release-notes-4.24.0.md).

The focused parser/data tests can be run with:

```bash
make test-json
make test-json-binding
make test-control-flow
make test-content
make test-comments
```

## License

Nift is released under the [MIT License](LICENSE).

Copyright © Nicholas Ham and Nift contributors.


## Architectural rules

The stripped rewrite is guided by an explicit design checklist in [`ARCHITECTURE_RULES.md`](ARCHITECTURE_RULES.md). The short version is that Nift owns dependency-aware build-time composition and may optionally optimise final outputs, while source-language compilation, arbitrary shell execution and neighbouring tool domains remain external.

The embedded `minifypp/` subtree follows the same boundary: it is a self-contained library/CLI/test project that Nift consumes through a public header, so it can be extracted later without depending on Nift's project model.

## Existing-project transformation workspaces (introduced in v4.8)

`nift init --migration` scaffolds a parity-first faithful port. Experimental
`nift init --rewrite` preserves the product/design/behaviour with a new
implementation; experimental `nift init --redesign` protects explicit
requirements/content/capabilities while deliberately changing design and
implementation. Each emits its canonical workbook, HANDOVER, a mode-owned
AGENTS block and resumable investigation records. These commands scaffold a
method; they do not automatically convert a framework. Source model and
interactive-island architecture remain independent choices.

Choose one mode. `--migration-existing`, `--rewrite-existing` and
`--redesign-existing` accept `error` (default), `keep`, `append` or `replace`.
Cross-mode contracts and malformed owned boundaries fail before scaffold writes.
See [Migrations](https://nift.dev/docs/existing-sites.html),
[Rewrites](https://nift.dev/docs/rewrites.html) and
[Redesigns](https://nift.dev/docs/redesigns.html).

Tracked-item custom builds, lifecycle sidecars and completion dependencies are documented in [Build Scripts](docs/BUILD-SCRIPTS.md). Existing-project rewrite/redesign initialization adds only missing workflow files.
