# Nift tasks

Nift's task runner coordinates existing command-line tools, scripts and build
steps. It is deliberately lightweight and language-agnostic: a task is still a
shell command or a native Nift script, and Nift adds dependency ordering,
incremental skipping, content-addressed result reuse, shared caches and
structured reports around it.

> **Guiding principle:** simple workflows should be easy to configure; complex
> workflows remain programmable. Cacheable tasks must be deterministic and
> correctly declared by their author.

## Quick start

Create a task-only project (no website content, templates or tracked registry
required):

```bash
nift init --tasks
```

`init --tasks` writes `.nift/config.json` and a `.gitignore` covering
`.nift/.lock`, `.nift/task-cache/` and `.nift/tasks/`. Existing `nift init`
behaviour is unchanged.

Declare tasks in `.nift/config.json` (under `config.tasks`, or top-level
`tasks` when there is no `config` object):

```json
{
  "config": {
    "tasks": {
      "build": {
        "command": "cmake --build build",
        "inputs": ["src/**", "include/**", "CMakeLists.txt"],
        "outputs": ["build/bin/**"],
        "cache": true
      },
      "test": {
        "command": "ctest --test-dir build",
        "dependsOn": ["build"],
        "inputs": ["tests/**", "build/bin/**"],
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

Run and inspect tasks:

```bash
nift tasks                 # list configured tasks
nift tasks --json
nift tasks --graph
nift run build
nift run --roots build test  # multiple root tasks in one invocation
nift run test --force
nift run test --dry-run
nift run test --explain
nift run test --json
```

String task values remain backward compatible:

```json
{"config": {"tasks": {"hello": "printf 'hello\\n'"}}}
```

## Task schema

A task value is either a shell command string (shorthand) or an object with
exactly one of `command` or `script`, plus optional fields:

| Field | Meaning |
|---|---|
| `command` | Shell command run from the project root (or `cwd`). |
| `script` | Project-relative native Nift script path, executed with the running Nift binary. |
| `dependsOn` | Array of task names that must succeed first. |
| `inputs` | Project-relative files, directories or glob patterns (`*`, `?`, `**`). |
| `outputs` | Project-relative declared outputs (files, directories, globs). |
| `cwd` | Project-relative working directory. |
| `args` | Declared arguments passed before any CLI-forwarded arguments. |
| `env` | Environment variables set for the task (values are hashed into the cache key and never written to reports/manifests). |
| `envInputs` | Environment variable names whose values affect the result and participate in the cache key. |
| `toolchain` | Commands whose combined stdout/stderr/exit status are fingerprinted (for example `gcc --version`). |
| `cache` | Opt-in content-addressed result caching (`false` by default). |
| `portable` | Whether the cache key excludes the absolute project root (default `true`). Set `false` for tasks whose outputs embed absolute paths. |
| `description` | Optional human-readable description shown by `nift tasks`. |
| `resources` | `{"cpu": N, "memoryMb": N}` scheduling estimates/budgets. |

Task names must be non-empty and free of control characters. Inputs, outputs,
script paths and working directories must stay inside the project; `.nift` and
`.git` paths are rejected for declared outputs and recursive scans skip them.
Overlapping task output declarations are not rejected automatically: keep
ownership boundaries disjoint between tasks.

### Parameters

Declared `args` are passed first, followed by forwarded CLI arguments. For
shell commands the arguments are appended as quoted words when the command is a
single simple command, or passed positionally (`$1`, `$2`, ... with `"$@"` for
all) when the command is more complex:

```bash
nift run test -- unit
nift run test -- integration
nift run build -- release
```

Both declared and forwarded arguments are part of the task's cache identity.
For native Nift scripts they arrive as script arguments.

## Dependencies and scheduling

Task graphs are validated before execution:

- Unknown task names and dependency cycles produce a diagnostic before any work
  starts (cycles show the route, e.g. `a -> b -> c -> a`).
- Shared prerequisites run once per invocation.
- Independent tasks run concurrently; `--jobs N`/`--workers N` and
  `task-workers` cap concurrency (default: hardware concurrency, or 1 if
  unknown).
- Multiple root tasks may be requested explicitly with `nift run --roots task1 task2`. Without `--roots`, `nift run task [args...]` preserves historical single-task argument forwarding (remaining words are arguments to the task, even if they match other task names).
- Failures prevent dependants from running. The default is fail-fast;
  `--keep-going` lets independent work finish. Exit codes propagate.
- `task-cpu-budget` and `task-memory-budget-mb` schedule ready tasks against
  declared resource estimates. These are **estimates for scheduling**, not
  enforced OS memory limits or cgroups. Ready work is kept in order so a large
  ready task is not indefinitely starved behind continuous small tasks.
- SIGINT/SIGTERM request cooperative cancellation, terminate child process
  groups, leave no successful cache entry and exit 130/143. A second signal
  terminates immediately. Kernel file locks are released automatically after
  SIGKILL, so a later invocation recovers without manual lock cleanup. Legacy
  command-string tasks forwarding the terminal also forward the first signal to
  the task process group and escalate to forced termination if it is ignored
  (or on a second signal).

A simple, uncached string task with no graph or advanced options keeps the
v4.24 fast path and forwarding semantics.

## Inputs, incremental state and result caching

Incremental execution and content-addressed result caching are separate and
complementary:

- **Incremental state** (`.nift/tasks/state/`) lets a task whose previous
  success matches the current fingerprint and whose outputs still exist be
  skipped as `up-to-date`. This is the fast local no-change path.
- **Result cache** (`.nift/task-cache/` by default, or `task-cache-dir`) stores
  successful results keyed by a hash of all declared execution inputs. If the
  inputs revert to a previously seen state — or a different worktree requests
  the same state — Nift restores the verified artifacts (or outputless success)
  instead of running the task again.

Caching is opt-in with `"cache": true`. Tasks with declared `inputs` or
`outputs` also gain incremental state even when caching is disabled.

### Cache key

The key is deterministic across file discovery order, Git branch names and
irrelevant timestamps. It includes:

- task name and configuration (command/script, cwd, input/output patterns,
  cache/portable flags);
- command text or script path and script file content;
- declared and forwarded arguments;
- hashes of `env` values and `envInputs` values (values are not stored);
- declared `toolchain` probe output hashes (streamed without a 1 MiB capture
  truncation/race; probe stdout and stderr are both included);
- every input path, type, size, content hash and relevant permission mode
  (symlink target for symlinks; directory entries record existence and empty
  directories; configured task-cache directories are excluded from recursive
  scans);
- script-runtime compatibility domain (`nift-script-runtime-v1`, bumped on
  incompatible script semantic changes);
- dependency result fingerprints;
- host platform/architecture/pointer width;
- the absolute project root only when `portable: false`;
- a cache format/domain version.

The platform is always part of the key, so entries are not shared between
Linux, macOS, Windows and FreeBSD. `portable: false` isolates entries per
project path. Even with `portable: true`, Nift cannot detect absolute paths,
debug information or machine-specific configuration embedded inside produced
artifacts: authors are responsible for declaring portability correctly.

### Artifacts and integrity

Declared outputs are snapshotted into a content-addressed object store
(`v1/objects/<prefix>/<sha256>`) and described by a verified manifest.
Restoration:

- verifies manifest schema, task/platform/config/command identity and declared
  output containment;
- copies objects into temporary siblings while checking size and SHA-256,
  then installs them atomically;
- preserves executable file mode bits, directory structure, empty directories
  and symlinks (as symlinks);
- removes stale task-owned outputs from the previous recorded local task state
  that are no longer in the restored manifest, without deleting unrelated files
  (if local task state was deleted, Nift conservatively does not delete unknown
  files in output directories; clean the declared output directory if needed);
- refuses paths traversing symlinked directories, escaping the project,
  addressing `.nift`/`.git`, or overlapping non-directory entries;
- falls back to execution with a `cache-corrupt` reason and removes the invalid
  entry if verification or restoration fails.

Object writes use temporary files and atomic renames. An interrupted/crashed
process never publishes a successful result; failed and cancelled tasks are
never cached. Outputless tasks cache success and original duration. Directory
mode bits and timestamps are not preserved. Artifacts are copied (not
hard-linked), so editing restored outputs cannot corrupt cached objects.

Cache manifests do not retain task stdout/stderr by default. Set
`task-cache-retain-logs: true` to store truncated logs in manifests; do not
enable this for tasks that may print secrets. Reports returned to the invoking
command still include the current execution's captured output.

## Shared caches, Git worktrees and multi-agent use

Configure a shared cache explicitly:

```json
{
  "config": {
    "task-cache-dir": "/path/to/shared-cache",
    "task-cache-namespace": "my-project",
    "task-cache-max-bytes": 10000000000
  }
}
```

Or use `NIFT_TASK_CACHE_DIR`, `NIFT_TASK_CACHE_MAX_BYTES`, or
`nift run --cache-dir PATH` / `nift cache [status] --cache-dir PATH`.

Cache namespaces isolate projects sharing one cache directory. Without
`task-cache-namespace`, the default namespace is derived from the Git common
directory (so linked worktrees of one repository share entries, while unrelated
repositories are isolated) or from the canonical project root outside Git.
Explicitly configuring the same `task-cache-namespace` is the trust decision
that allows different projects, clones or checkouts to share results.

Concurrent processes are coordinated with per-key file locks:

- A process that misses the cache for a key holds an exclusive lock while
  executing. Identical concurrent requests wait, then restore the published
  result (or receive the producer's failure) instead of repeating the work.
- Waiters use verified restoration into their own worktree; each worktree gets
  independent files.
- Hash-named attempts have bounded failure handling; a failed producer's
  failure record is only propagated to waiters that were already waiting.
- Cache maintenance (`prune`, `clean`, publication, restoration) uses a
  maintenance lock with shared/exclusive modes so pruning cannot remove
  objects or manifests in active use. `prune` also removes unreachable
  temporary files left by interrupted operations.

Share caches only between trusted projects. Local content-addressed integrity
proves that an object matches the digest recorded in its manifest, not that a
particular trusted process produced it. Do not point untrusted pull requests or
projects at a writable shared cache namespace; use a separate namespace or a
read-only/isolated CI cache. Remote caching is implemented in v4.26 through
the documented self-hosted reference service; see the remote cache sections
below for trust, signing and namespace policy.

### Cache management

```bash
nift cache status [--json]
nift cache verify [--json] [--all-namespaces]
nift cache prune [--max-bytes N] [--json] [--all-namespaces]
nift cache clean [--json] [--all-namespaces]
```

- `status` reports entries, object counts and sizes for the current namespace
  and the configured limit (a shared store may also contain other namespaces).
- `verify` checks manifest validity and object digests; exits non-zero and
  lists problems when corruption is detected. By default it checks the current
  namespace; `--all-namespaces` checks every namespace in the store.
- `prune` removes globally unreferenced objects and least-recently-used entries
  from the selected namespace (or all namespaces with `--all-namespaces`) until
  the configured/per-command logical byte limit is met, skipping entries with
  active key locks. Limits are **best-effort per namespace** by default:
  another namespace's entries are never evicted, and shared objects remain
  while another namespace references them, so physical store usage can exceed a
  small namespace limit. Pass `--all-namespaces` to apply a limit across the
  whole store, and `--max-bytes 0` to explicitly disable the limit for that
  invocation.
- `clean` removes entries/failures for the current namespace (or all with
  `--all-namespaces`) and garbage-collects unreferenced objects.

`task-cache-max-bytes` sets the default storage bound (0 = unlimited). When a
positive limit is configured, a successful task invocation runs an automatic
namespace-local `prune` pass after all tasks finish (still under maintenance/key
locks, skipping active entries and honouring cancellation). Failed, cancelled
and dry-run invocations do not auto-prune; invocations with a configured limit
use the general scheduler path. The limit is best-effort, not a strict disk
quota: concurrent work, shared objects, other namespaces, and pending writes
can leave physical usage above the configured value. `nift cache prune` remains
available for explicit maintenance and byte-limit overrides. Users always
control where caches live and how much disk space they consume.

## Reports, dry-run and explainability

`--json` emits a single task object for one root task, or
`{"status", "exit_code", "duration_ms", "critical_path_ms", "tasks": [...]}`
for multi-task graphs. Stable fields include:

- `task`, `status`, `cacheable`, `source`, `action`, `cache_key`;
- `exit_code`, `duration_ms`, `original_duration_ms`,
  `estimated_saved_ms`, `artifacts_restored`;
- `bytes_read`, `bytes_written`;
- `queue_ms`, `hashing_ms`, `cache_lookup_ms`, `restore_ms`, `publish_ms`;
- `dependencies`, `reasons`, `error`, and captured `stdout`/`stderr` (with
  truncation flags).

Statuses: `executed`, `up-to-date`, `cache-hit`, `cache-miss` (dry-run),
`would-restore` (dry-run), `failed`, `blocked`, `skipped`, `cancelled`.
Reason types include `first-run`, `input-added`, `input-changed`,
`input-removed`, `output-missing`, `output-modified`, `arguments-changed`,
`environment-changed`, `toolchain-changed`, `dependency-changed`,
`task-config-changed`, `platform-changed`, `cache-corrupt`, `dependency-failed`,
`in-flight-failed`, `fail-fast`, `cancelled`, `unresolved-dependencies` and
`recursive`. Blocked/skipped/cancelled task reports carry a nonzero exit code.

`estimated_saved_ms` is the historical duration of reused work; it is **not** a
claim of wall-clock speedup in a parallel workflow. `critical_path_ms` is a
post-hoc critical-path estimate from recorded task durations, not a scheduler
optimisation target.

`--dry-run` previews execution/restoration without running commands, creating
outputs, task state or cache entries. Toolchain probes are not executed during
dry-run and are treated as unprobed placeholders, so tasks with declared
`toolchain` probes report a cache miss with `toolchain-changed` in dry-run even
when they would be cache hits on a real invocation.
`--explain` prints human-readable cache/execution reasons.

## Examples

### Repeated checks in agentic loops

```json
{
  "config": {
    "tasks": {
      "lint": {"command": "npm run lint", "inputs": ["src/**", "package.json"], "cache": true},
      "typecheck": {"command": "npm run typecheck", "inputs": ["src/**", "tsconfig.json"], "cache": true},
      "test": {
        "command": "npm test",
        "dependsOn": ["lint", "typecheck"],
        "inputs": ["src/**", "tests/**", "package.json"],
        "cache": true
      }
    }
  }
}
```

An agent that edits, runs `nift run test`, reverts the edit and runs again gets
the previous successful result from cache. A failed test is never cached.

### Verify before packaging

```json
{
  "config": {
    "tasks": {
      "build": {
        "command": "cmake --build build --parallel",
        "inputs": ["src/**", "include/**", "CMakeLists.txt"],
        "outputs": ["build/bin/**"],
        "cache": true
      },
      "test": {"command": "ctest --test-dir build --output-on-failure", "dependsOn": ["build"], "inputs": ["tests/**", "build/bin/**"], "cache": true},
      "package": {"command": "cmake --build build --target package", "dependsOn": ["test"], "outputs": ["build/packages/**"], "cache": true},
      "deploy": {"script": "scripts/deploy.f", "dependsOn": ["package"], "cache": false}
    }
  }
}
```

Deployment stays uncached because it touches external mutable state.

### CI with a shared cache

```yaml
env:
  NIFT_TASK_CACHE_DIR: /cache/nift
  NIFT_TASK_CACHE_MAX_BYTES: "5000000000"
steps:
  - run: nift run --roots lint test
```

Use a distinct `task-cache-namespace` per trusted project. Do not let
untrusted pull requests write to a shared namespace whose entries trusted jobs
consume.

### Git worktrees

Point every worktree at one shared cache directory (config or environment).
Worktrees of the same repository automatically derive the same default
namespace from the Git common directory, so their equivalent tasks share
entries while unrelated repositories stay isolated.

### Native scripts

```json
{"config": {"tasks": {
  "release": {"script": "scripts/release.f", "dependsOn": ["test"], "args": ["--verify"]}
}}}
```

Native Nift scripts can inspect arguments, environment and files, call
`nift build`, invoke external tools and implement workflows too dynamic for
JSON configuration. They remain ordinary Nift programs.

### Worked examples

All examples below use only documented fields and commands and were exercised
against the certified v4.25 binary (`python3 tests/v425_task_runner.py` covers
the same semantics). Paths are project-relative unless stated otherwise.

#### 1. Python development project

```json
{
  "config": {
    "tasks": {
      "check": {
        "command": "python3 -c \"import pathlib; compile(pathlib.Path('src/app.py').read_text(), 'src/app.py', 'exec')\"",
        "inputs": ["src/app.py", "pyproject.toml"],
        "cache": true,
        "description": "Syntax-check the application module"
      },
      "test": {
        "command": "python3 -m unittest discover -s tests -v",
        "dependsOn": ["check"],
        "inputs": ["src/**", "tests/**", "pyproject.toml"],
        "env": {"PYTHONDONTWRITEBYTECODE": "1"},
        "cache": true
      }
    }
  }
}
```

```bash
nift run check
nift run test --json
nift run --roots check test --jobs 2
```

Edits to `src/app.py` invalidate both tasks; reverting to a previous successful
revision restores the cached result without running Python again. Tests are
cached only because their inputs and environment are fully declared; network or
database tests should remain uncached.

#### 2. C++ build and test project

```json
{
  "config": {
    "tasks": {
      "build": {
        "command": "mkdir -p build && g++ -std=c++17 -O2 -Isrc src/main.cpp -o build/app",
        "inputs": ["src/**", "include/**"],
        "outputs": ["build/app"],
        "toolchain": ["g++ --version"],
        "cache": true
      },
      "test": {
        "command": "./build/app",
        "dependsOn": ["build"],
        "inputs": ["tests/**", "build/app"],
        "cache": true
      }
    }
  }
}
```

```bash
nift run test
rm -rf build
nift run test          # restores build/app from cache: status cache-hit
nift run build --dry-run --json
```

The toolchain probe is part of the cache identity, so changing compiler version
causes a safe miss. Deleting `build/` does not force recompilation when the
cached executable is still valid.

#### 3. TypeScript application

```json
{
  "config": {
    "tasks": {
      "lint": {
        "command": "npm run lint",
        "inputs": ["src/**", "package.json", "tsconfig.json"],
        "cache": true
      },
      "typecheck": {
        "command": "npm run typecheck",
        "inputs": ["src/**", "package.json", "tsconfig.json"],
        "cache": true
      },
      "build": {
        "command": "npm run build",
        "dependsOn": ["lint", "typecheck"],
        "inputs": ["src/**", "package.json", "tsconfig.json"],
        "outputs": ["dist/**"],
        "cache": true
      },
      "test": {
        "command": "npm test",
        "dependsOn": ["build"],
        "inputs": ["src/**", "tests/**", "dist/**", "package.json"],
        "cache": true
      }
    }
  }
}
```

```bash
nift run test --json
nift tasks --graph
nift run test --no-cache    # force fresh execution without publishing a new result
```

Only declare `dist/**` (or whichever artifacts the build owns) as outputs; keep
lockfile/install steps deterministic and avoid caching commands that upload or
modify external state.

#### 4. Agentic development across Git worktrees

```bash
git init my-project && cd my-project
nift init --tasks
# configure a build/test task as above, then:
git add . && git commit -m "initial"
export NIFT_TASK_CACHE_DIR="$HOME/.cache/nift-shared"
nift run test
git worktree add ../my-project-agent -b agent/experiment
(cd ../my-project-agent && nift run test --json)   # shared cache/default namespace
rm -rf ../my-project-agent
```

Point every worktree at the same shared cache directory. Worktrees of the same
repository derive the same default namespace from the Git common directory, so
equivalent successful work is reused across checkouts. For separate clones or
CI jobs, set the same explicit `task-cache-dir` and `task-cache-namespace` on
trusted projects:

```bash
export NIFT_TASK_CACHE_DIR="$HOME/.cache/nift-shared"
export NIFT_TASK_CACHE_NAMESPACE="my-project"
nift run --roots lint test --json
```

Eight agents requesting the same key concurrently deduplicate to one execution;
other agents wait and restore independently into their own worktrees. Never
share a writable namespace with untrusted pull requests or projects.

#### 5. CI that avoids repeating unchanged work

```yaml
name: checks
on: [push, pull_request]
jobs:
  verify:
    runs-on: ubuntu-latest
    env:
      NIFT_TASK_CACHE_DIR: ${{ github.workspace }}/.cache/nift
      NIFT_TASK_CACHE_MAX_BYTES: "5000000000"
      NIFT_TASK_CACHE_NAMESPACE: my-project
    steps:
      - uses: actions/checkout@v5
      - name: Restore Nift task cache
        uses: actions/cache@v4
        with:
          path: .cache/nift
          key: nift-${{ runner.os }}-${{ hashFiles('package.json') }}
      - name: Run checks
        run: nift run --roots lint test --json
      - name: Prune cache to configured bound
        if: always()
        run: nift cache prune --json
```

Cache only deterministic tasks with complete input declarations. A hit skips
the work that previously produced the same result; it is not a substitute for
running tests when inputs differ. Use a separate namespace for untrusted work.

#### 6. Website generator plus task runner

```json
{
  "config": {
    "tasks": {
      "site": {
        "command": "nift build",
        "inputs": ["content/**", "templates/**", ".nift/tracked.json", ".nift/config.json"],
        "cache": false,
        "description": "Build the website using Nift's own incremental state"
      },
      "check-links": {
        "command": "python3 scripts/check_links.py public",
        "dependsOn": ["site"],
        "inputs": ["scripts/check_links.py", "public/**"],
        "cache": true
      },
      "publish": {
        "command": "nift build && ./scripts/deploy.sh",
        "dependsOn": ["check-links"],
        "cache": false,
        "description": "Deploy after the website and link checks pass"
      }
    }
  }
}
```

```bash
nift run site
nift run check-links --json
nift run publish --dry-run
```

Website generation keeps its own v4.24 incremental metadata and does not use the
task cache; the task layer composes it with deterministic checks and uncached
deployment. A task that invokes `nift build` runs the website generator with its
ordinary semantics.

### Migrating existing task configurations

- **Make/Just:** start with string shorthands (`"build": "make"`,
  `"test": "just test"`), then replace shell chains with `dependsOn` tasks and
  declare the files each step consumes/produces to gain incremental skipping and
  caching.
- **Taskfile/npm scripts:** map each named script to one task; use `--roots` for
  multi-task invocations and `--` for literal arguments. Keep deployment,
  publishing, installs and other side-effecting actions `"cache": false`.
- **Nx/Turbo/Bazel workspaces:** keep the existing tool for package graph
  features you rely on, or wrap those commands as uncached tasks first. Do not
  copy generated/cache directories into declared `inputs`/`outputs`; point
  `task-cache-dir` at a dedicated shared directory and use explicit namespaces.
- **Parameterised scripts:** use declared `args`, `envInputs` and `toolchain`
  instead of embedding machine paths in commands; use `portable: false` when
  artifacts legitimately embed absolute project paths.

## Configuration reference

Allowed task-cache policy keys in `config`:

| Key | Default | Meaning |
|---|---|---|
| `task-cache-dir` | `.nift/task-cache` | Project-relative or absolute cache directory. Setting it marks entries as `shared-local`. |
| `task-cache-max-bytes` | `0` | Byte limit enforced by `prune`; `0` means unlimited. |
| `task-cache-retain-logs` | `false` | Persist truncated stdout/stderr in cache manifests. |
| `task-cache-namespace` | repository/root-derived | Namespace within a shared cache store. |
| `task-workers` | hardware concurrency | Default worker cap (0 = default, max 4096). |
| `task-cpu-budget` | worker count | Scheduling estimate budget (0 = default, max 4096). |
| `task-memory-budget-mb` | `0` | Scheduling estimate budget in MiB (0 = unlimited). |

Environment overrides: `NIFT_TASK_CACHE_DIR`, `NIFT_TASK_CACHE_MAX_BYTES`.
CLI: `--cache-dir`, `--max-bytes`, `--jobs`/`--workers`.

## Remote caching and distributed execution

Remote caching and lease-based distributed execution are implemented in v4.26
through self-hosted, dependency-free reference services (`tools/remote_cache_server.py`
and `tools/distributed_coordinator.py`) plus the native client. They preserve the
local cache's content-addressed integrity, locking, atomic publication and
rollback behaviour. Remote caches introduce transport, credential, signing,
namespace and writer-trust boundaries; configure scoped read/write grants or
tokens, HTTPS/proxy support, optional HMAC signing and namespace isolation for
untrusted pull requests. Content-addressed integrity is not publisher proof;
remote writers remain a trust decision. See "Remote cache" and "Self-hosted
distributed execution and cache-miss coordination" below.

## Limitations and deferred work

- Remote caching and distributed execution use self-hosted reference services;
  there is no hosted multi-tenant service, and workers are trusted execution
  hosts. Coordination is lease-based deduplication, not exactly-once execution
  during partitions.
- Resource declarations are scheduling constraints and estimates; OS-enforced
  memory/CPU limits and cross-process resource coordination are not implemented.
- Directory mode bits/timestamps, ACLs and extended attributes are not
  preserved by artifact restoration; regular file executable mode bits are.
- `portable: true` cannot detect absolute paths or machine-specific bytes
  embedded inside artifacts. Use `portable: false` or a platform/namespace
  restriction when appropriate.
- Cache sharing trust is namespace-based; Nift does not authenticate local
  cache writers.
- Restoration and stale-output removal assume the project workspace is not
  concurrently mutated by untrusted local processes during the operation.
  Path checks reject ordinary symlink/traversal escapes, not an adversarial
  same-user check-then-use race.
- `nift watch` is foreground-only: Linux uses inotify with polling fallback,
  other platforms poll, and persistent services are reused across watch cycles.
  A permanent background daemon, event-driven watchers outside Linux and
  full dynamic JSON-generated graphs beyond `expand`/`splitTests` remain future
  work. Use `nift build --auto` for website watches.
- The portable task suite is exercised on Linux, macOS, Windows and FreeBSD in
  CI; platform-specific locking/permission details still depend on the host
  filesystem and that platform's CI matrix. Formal release-artifact
  certification covers Linux x86_64, macOS x86_64/arm64 and Windows x86_64;
  Linux x86_64 carries the dedicated performance evidence.

---

# v4.26 infrastructure extensions

v4.26 keeps the v4.25 task model and cache schema fully compatible while adding shared engineering infrastructure: precise input exclusions, reusable input sets, external input fingerprints, named persistent toolchain probes, content-based dependency fingerprints, language-independent workspaces, affected-task planning, automatic Git worktree cache sharing, remote caching with a documented self-hosted protocol, named/exclusive resources, structured profiling and faster restoration.

All new configuration keys are optional and parsed purely. Ordinary website builds (`nift build`, `nift build --all`, targeted builds) do not expand workspaces, inspect task files, open network connections or initialise task caches.

## Input and output exclusions

Prefix any input or output pattern with `!` to exclude it. Exclusion wins over inclusion regardless of ordering.

```json
{
  "tasks": {
    "test": {
      "command": "pytest",
      "inputs": ["src/**", "tests/**", "pyproject.toml", "uv.lock",
                 "!**/__pycache__/**", "!**/.pytest_cache/**"],
      "outputs": ["reports/**", "!reports/debug/**"],
      "cache": true
    }
  }
}
```

Semantics:

- Patterns support literal files/directories, `*`, `?` and recursive `**`.
- Excluding a directory excludes its whole subtree and allows traversal to prune it efficiently.
- Excluded paths are omitted from fingerprints, manifests and restoration. They are never restored, removed or claimed by cache maintenance.
- Exclusion patterns are part of the task configuration hash; existing v4.25 configurations without exclusions keep identical keys.
- Excluded paths are explicit ownership boundaries for affected-task planning.

## Reusable input and output sets

Top-level (or inside `config`) `inputSets` and `outputSets` map names to pattern arrays. Tasks reference a set with `@name`; sets can reference other sets and cycles/unknown sets are rejected.

```json
{
  "inputSets": {
    "python": ["src/**", "pyproject.toml", "uv.lock", "!**/__pycache__/**"],
    "pythonTests": ["@python", "tests/**", "pytest.ini"]
  },
  "outputSets": {"reports": ["reports/**", "!reports/debug/**"]},
  "tasks": {
    "test": {"command": "pytest", "inputs": ["@pythonTests"], "outputs": ["@reports"], "cache": true}
  }
}
```

## Content dependencies (`dependsOnContent`)

`dependsOn` preserves v4.25 semantics: a dependency's key and result participate in the dependent's key. `dependsOnContent` is ordering plus a deterministic output-content fingerprint (paths, contents, types, permissions and symlink identities):

```json
{
  "gen": {"command": "generate", "inputs": ["schema/**"], "outputs": ["generated/**"], "cache": true},
  "compile": {"command": "cc generated/*.c", "dependsOnContent": ["gen"],
              "inputs": ["generated/**"], "outputs": ["build/app"], "cache": true}
}
```

If the generator reruns but produces byte-identical outputs with identical modes/types, the compiler remains a cache hit. Explicit dependencies conceal nothing: tasks with undeclared side effects remain the author's responsibility.

## External inputs

`externalInputs` declare named dependency trees outside the project without copying them in:

```json
{
  "externalInputs": {
    "upstream-docs": {"path": "${UPSTREAM_DOCS_ROOT}", "inputs": ["**", "!**/.git/**"]},
    "api-xml": {"path": "${OPENUSD_XML_ROOT}", "inputs": ["**"], "envInputs": ["OPENUSD_TAG"]},
    "pdfs": {"path": "/srv/datasets/pdfs", "inputs": ["**"], "portable": false},
    "optional": {"path": "${OPTIONAL_ROOT}", "allowMissing": true}
  },
  "tasks": {
    "docs": {"command": "build-docs", "inputs": ["docs/**"], "outputs": ["out/**"],
             "externalInputs": ["upstream-docs", "api-xml"], "cache": true}
  }
}
```

`${VAR}` references are expanded from the environment; unset variables are an explicit error. Fingerprints include logical identity, relative paths, types, sizes, SHA-256 content, permissions, symlinks, envInputs and excluded files. Portable external inputs (default) omit the machine-specific absolute path so two machines with identical relocated trees share keys; set `portable: false` when absolute paths affect results. Directory scans and file hashes are shared across tasks within an invocation and invalidated after task execution or restoration. Directory fingerprints are exhaustive by default. Optional `manifest` + `manifestTrust` (`validate` verifies the manifest digest and listed inputs; `declared` trusts the manifest digest/declared identity) allow reusable external fingerprints; `nift external-manifest PATH --out FILE [--input PATTERN]...` generates a `nift-external-manifest-v1` manifest. Manifest paths may use `${VAR}` expansion (absolute paths are allowed for external trees); manifest entry paths are validated and escaping/unsafe entries are rejected, and SHA-256 fields must be lowercase hex.

## Named toolchains and persistent probes

Keep raw `toolchain` commands (deduplicated per compatible context within one invocation, with single-flight probe execution across concurrent tasks). Top-level `toolchains` add reusable named probes:

```json
{
  "toolchains": {
    "python": {
      "command": "python3 -c 'import sys, platform; print(sys.version)'",
      "inputs": ["pyproject.toml", "uv.lock"],
      "envInputs": ["VIRTUAL_ENV", "PYTHONPATH"],
      "externalInputs": ["venv-interpreter"],
      "persistent": true
    }
  },
  "externalInputs": {"venv-interpreter": {"path": "${VIRTUAL_ENV}/bin/python3"}},
  "tasks": {
    "test": {"command": "pytest", "inputs": ["src/**", "tests/**"],
             "toolchains": ["python"], "cache": true}
  }
}
```

- `persistent: true` caches the probe result in `.nift/tasks/probes/` only when the toolchain declares at least one `inputs`, `envInputs` or `externalInputs` dependency. All declared dependencies (content-hashed, not mtime-only) are revalidated each invocation; a failed probe fails the task and never produces a reusable fingerprint.
- Probe deduplication keys include command, resolved context cwd and dependency identity; probes in different contexts are not merged.
- Named probes affect the cache key and produce `toolchain-changed` reasons.

## Language-independent workspaces

Workspace configuration discovers projects from explicit paths/globs and expands reusable task templates to `project:task` names. Projects can be any language; no `package.json` is required.

```json
{
  "workspace": {
    "projects": ["apps/*", "libraries/*", "services/*"],
    "tasks": {
      "build": {"command": "make", "dependsOn": ["^build"],
                "inputs": ["src/**", "Makefile", "${WORKSPACE_ROOT}/shared.lock"],
                "outputs": ["dist/**"], "cache": true},
      "test": {"command": "make test", "dependsOn": ["build"], "inputs": ["tests/**"], "cache": true}
    }
  }
}
```

Each project can contain `.nift/project.json` (configurable with `workspace.projectFile`):

```json
{
  "id": "parser",
  "dependsOn": ["runtime"],
  "tasks": {
    "build": {"inputs": ["src/**", "include/**"], "outputs": ["build/**"]}
  }
}
```

- `id` must be a valid identifier; duplicate ids and unknown project dependencies are errors.
- Project paths and ids are matched by `--project NAME`, `--projects "glob1,glob2"` and `--all-projects`. Without filters, a base task name expands to every project that defines it; exact root task names still win without filters.
- `^task` in `dependsOn`/`dependsOnContent` depends on the corresponding task in each declared dependency project. Missing tasks are explicit errors; graph cycles are detected before execution.
- Project overrides merge onto workspace templates (arrays/objects replace the field; use the template for shared defaults). Additional project-local tasks must declare a full command or script.
- Patterns are project-relative; `${WORKSPACE_ROOT}/...` refers to workspace-root paths. Task commands run in the project directory. Scripts are project-relative unless prefixed with `${WORKSPACE_ROOT}/`.
- Workspace task output ownership is checked for obvious overlap: identical patterns, static-prefix nesting or root wildcards across different tasks are rejected.
- The initial JavaScript adapter (`"adapter": "js"`) reads `package.json` workspaces, `pnpm-workspace.yaml`, workspace package names/dependencies and (with `"packageScripts": true`) package scripts. Package names are sanitized into project ids (`@scope/name` → `scope-name`). Other ecosystems use explicit project trees and project files; automatic dynamic graph discovery for every ecosystem is out of scope.

## Native affected-task selection

`--affected` selects tasks from changed files using declared inputs, then expands dependants transitively. Required prerequisites still run through the normal graph and remain subject to cache checks.

```bash
nift run test --affected --base origin/main
nift run build --affected --base HEAD~1 --head HEAD
nift run test --affected                 # working tree vs HEAD + untracked files
nift tasks --affected --json
nift run test --affected --changed-files changed.list
printf 'src/a.c\n' | nift run test --affected --changed-files -
```

- Revision mode: `--base REV --head REV` compares two commits. `--head` requires `--base`.
- Working-tree mode (default): `--base` defaults to `HEAD`; includes staged, unstaged and untracked files. `--staged` compares the index to `--base`; `--unstaged` compares the working tree to `--base` without untracked.
- Renames, deletions, additions and untracked files are handled; both old/new paths of a rename participate.
- Task-level precision uses actual input patterns and exclusions. A changed file matching no task input conservatively affects its owning project; shared/outside-project or configuration changes affect all tasks. `.nift`/`.git` state and declared outputs are ignored unless declared as inputs. Missing Git history/executable is an error, never “nothing affected”.
- `--changed-files` bypasses Git for CI systems and non-Git repositories.
- Affected selection chooses tasks; fingerprints/cache still determine actual execution.

## Automatic Git worktree cache sharing

Set `"task-cache-worktrees": true` in the config object. In a Git repository the local cache root becomes `<git-common-dir>/nift-task-cache`, shared automatically by the main checkout and every linked worktree. Each worktree keeps its own working tree, outputs and `.nift/tasks/` state. Explicit `task-cache-dir`, `NIFT_TASK_CACHE_DIR` or `--cache-dir` still win. Repositories without Git fall back to the project-local cache. Namespace derivation and explicit `task-cache-namespace` precedence are unchanged. Linked worktrees, detached HEAD, branch switches, submodules and nested repositories work through Git's `gitdir`/`commondir` indirection. Concurrent overlap retains single-execution coordination via per-key locks.

## Remote task caching

Configure a self-hosted HTTP cache (disabled unless a URL is configured):

```json
{
  "config": {
    "task-remote-cache-url": "https://cache.example.internal",
    "task-remote-cache-namespace": "team-python",
    "task-remote-cache-token-env": "NIFT_TASK_CACHE_TOKEN",
    "task-remote-cache-ca": "certs/internal-ca.pem",
    "task-remote-cache-strict": false,
    "task-remote-timeout-seconds": 15,
    "task-remote-retries": 2,
    "tasks": {"build": {"command": "make", "inputs": ["src/**"], "outputs": ["dist/**"], "cache": true}}
  }
}
```

Environment overrides: `NIFT_TASK_CACHE_REMOTE_URL`, `NIFT_TASK_CACHE_REMOTE_NAMESPACE`. Credentials are read from the configured environment variable (default `NIFT_TASK_CACHE_TOKEN`) and supplied to curl through a mode-0600 temporary config file; they are never written to manifests, reports or diagnostics (transport errors redact the token). URL userinfo is rejected. Use HTTPS with certificate verification; `https://` is verified by curl's system trust store or `--cacert`.

### Protocol (v1)

Base URL plus namespace paths; all identifiers are validated:

- `GET /v1/{namespace}/entries/{key}` → manifest JSON or 404.
- `PUT /v1/{namespace}/entries/{key}` → validate schema/key/platform/outputs and that referenced objects exist; atomic publish; idempotent identical re-publish; `409` for a conflicting valid-looking manifest.
- `HEAD/GET /v1/{namespace}/objects/{sha256}` → existence/content.
- `PUT /v1/{namespace}/objects/{sha256}` → verify uploaded SHA-256, atomically publish; replace corrupted existing content to support repair.
- `POST /v1/{namespace}/objects/query` → batch existence check for many digests (bounded, read permission).
- `POST /v1/{namespace}/objects/pack` → stream a packed batch of missing objects for restore (read permission; explicit missing records).
- `PUT /v1/{namespace}/objects/pack` → upload a verified stream of missing objects in one request (write permission; each object digest verified; bounded pack size).

The cache uses the same v1 manifests and content-addressed objects as local caches. Local hits never contact the remote. Lookup order: valid local task state → local cache manifest/objects → remote manifest/objects → execute → publish to enabled backends. Remote objects already verified locally are never downloaded; identical local objects are never re-uploaded; remote existence checks are batched and memoized per invocation; packed batch restore/upload avoids one HTTP request per small artifact. Transfers stream through bounded files; temporary objects are integrity-verified before entering the object store. Linux `FICLONE` reflinks are used where available for local restoration, with portable copy fallback; cache objects are never hardlinked to writable outputs. The client uses one curl invocation per logical request (no persistent HTTP connection pool yet); batch endpoints are the primary small-object optimisation.

### Cache policies

`--cache=BACKEND:MODE` (or `task-cache-policy`) configures independent backends and modes `off`, `ro`/`r`, `wo`/`w`, `rw`:

```bash
nift run build --cache=local:rw,remote:r
nift run test  --cache=local:rw,remote:wo
nift run lint  --cache=local:ro,remote:r
nift run check --cache=local:off,remote:r
```

Backends: `local` (project-local fallback / configured local cache), `project`, `shared`, `remote`. Unspecified modes default to `rw` (remote remains disabled unless configured). `--no-cache` disables both local and remote cache reads/writes while preserving v4.25 incremental-state behavior. A local `ro` backend does not write manifests/touch entries; `local:off,remote:r` restores remote results through an ephemeral staging cache and writes no local cache entries. Local hits with remote configured perform no network access.

### Failure behaviour and strict mode

- Default (non-strict): remote unavailability, auth/TLS failures, missing/corrupt objects, timeouts, read-only caches and publication failures are reported as structured reasons/diagnostics and the task safely executes locally (or keeps a valid local result). Local cache clean/prune never touches remote storage.
- `"task-remote-cache-strict": true`: remote lookup, object download, manifest validation or publication failures fail the task with a clear error.
- Conflicting manifests under one immutable key are always reported as `remote-cache-conflict` and fail publication rather than silently overwriting.
- Platform/task/config/command mismatches, unsafe paths, schema mismatches and declared-output mismatches are rejected before restoration.
- Signing (optional): `task-remote-cache-signing-key-env` and `task-remote-cache-sign-required` enable HMAC-SHA256 (`hmac-sha256`) signatures over a deterministic semantic manifest payload using Nift's vetted SHA-256. Required mode rejects unsigned or wrongly signed manifests. This is shared-secret integrity/authentication at the manifest/repository trust boundary; content hashes prove integrity relative to a trusted manifest, not publisher trust. For untrusted pull requests use a read-only or separately scoped writable cache namespace; never expose a trusted release cache's write token to untrusted CI.

### Self-hosted reference service

`tools/remote_cache_server.py` is a dependency-free Python reference server (also usable for initial self-hosting):

```bash
NIFT_REMOTE_CACHE_TOKEN=change-me python3 tools/remote_cache_server.py \
  --host 127.0.0.1 --port 8787 --root /srv/nift-cache \
  [--read-token TOKEN --write-token TOKEN] [--read-only] \
  [--max-artifact-bytes 268435456] [--cert cert.pem --key key.pem]
```

It supports read-only/write-only tokens and namespace-scoped grants (`--grant TOKEN:ROLE:PROJECT[,PROJECT...]` with `ro`/`wo`/`rw` and glob patterns; `--token`/`--read-token`/`--write-token` remain all-namespace conveniences), upload digest verification, pack uploads, bounded artifact/pack sizes, atomic publication, manifest conflict detection, optional server-side HMAC signature verification (`--signing-key-env`, `--require-signature`), TLS and explicit read-only mode. Use namespace-scoped grants and separate read/write credentials for untrusted CI. `nift cache status --json` reports local/remote configuration, remote namespace and cumulative remote hit/byte/error/conflict statistics from `.nift/tasks/remote-stats.json`; per-run JSON includes per-task transfer/phase fields and top-level `remote_cache` statistics. Remote administrative deletion is intentionally not exposed; local `cache clean` is local-only.

## Named and exclusive resources

Declare capacities at config/top level `resources` (or `workspace.resources` for workspace budgets); tasks request numeric named resources and may require exclusive access:

```json
{
  "resources": {"gpu": 2, "compiler-license": 1, "db": 1},
  "tasks": {
    "train": {"command": "train", "resources": {"gpu": 1, "memoryMb": 8192}},
    "license-build": {"command": "cc ...", "exclusive": ["compiler-license"]},
    "integration": {"command": "pytest integration", "exclusive": ["db"]}
  }
}
```

Requests above capacity, undeclared resource names and exclusive resources with capacity 0 are configuration errors before execution. Named capacity limits concurrent usage; exclusive access prevents overlap with other exclusive or named users of that resource. Requests are scheduler declarations, not OS-enforced cgroups/rlimits. Existing `cpu`/`memoryMb` scheduling semantics are unchanged.

## Profiling, diagnostics and JSON

Add `--profile=FILE` or `--trace FILE` to emit a structured profile and/or Chrome Trace-compatible event file. `--profile` alone writes `.nift/tasks/profile.json`. Profiling is disabled by default; ordinary JSON reports always include per-task phase timings (`hashing_ms`, `toolchain_ms`, `input_ms`, `collect_ms`, `execute_ms`, `cache_lookup_ms`, `remote_lookup_ms`, `restore_ms`, `publish_ms`, `remote_publish_ms`, `queue_ms`, start/finish offsets), byte counters, cache source, reasons and `schema_version: 2`. Profile JSON also reports configuration/workspace/graph/scheduling phases and aggregate task phases; trace events cover runner phases and per-task queue/hashing/lookup/restore/execute/publish intervals. Dry runs never execute toolchain probes and report cache results as predictions rather than invented hits. Remote token values never appear in diagnostics.

## Restoration and fingerprint performance

- Manifest validation is O(paths × depth) instead of pairwise O(n²) heap/path comparison; radix-sorted conflict checks and bounded iterative glob matching remove quadratic/exponential path-pattern work; this reduces 20,000-artifact restoration overhead substantially.
- Independent artifacts materialize through a bounded worker pool (`task-restore-workers`, default `min(4, hardware_concurrency)`) with unique atomic temporaries; stale removal, directory creation and final validation keep existing contracts.
- Existing outputs matching verified local state/mtime/size/mode (or content hash when state is unavailable/changed) are not rewritten; selective repair only stages missing/corrupted artifacts.
- Linux copy-on-write reflinks (`FICLONE`) clone objects into independent writable files where supported; fallback copies stream with SHA-256 verification. Cache objects are never hardlinked.
- Input directory scans, glob expansion, file hashes, environment-independent document hashes and external-input digests are shared between compatible tasks within one invocation; immutable input snapshots and pre-serialized input key bytes avoid repeated metadata copying and key reconstruction without changing the cache-key format. Lockfile slice digests are memoized by lockfile/project manifest metadata signatures and invalidate on relevant content changes. Caches are invalidated before/after any task execution or output restoration where needed. Preserved-mtime edits across invocations are detected by content hashing. Shared hashes are never trusted across invocations for correctness decisions.
- Automatic pruning records a dirty marker on cache publication and a limit-bound state file after successful maintenance. Clean incremental runs with no publication skip the full cache rescan while preserving the configured size bound; a publication or limit change triggers maintenance. Manual `nift cache prune` remains an authoritative full scan.
- Toolchain probes are single-flight deduplicated per context within an invocation; declared persistent probes avoid repeated interpreter/compiler startup when dependencies are unchanged.

## v4.25 cache compatibility

The v4.25 schema (v1 manifests and task state) and key domain remain unchanged for configurations that do not use new fields. v4.26 reads v4.25 local/shared cache entries and v4.25 reads v4.26 entries produced by equivalent legacy configurations; alternating binaries remain compatible. New task fields (exclusions, content dependencies, named toolchains, external inputs) only extend configuration/key digests when present. `dependsOnContent` uses a versioned output-content digest (`v2`) including modes and symlinks; legacy `dependsOn` result fingerprints remain v1. No destructive migration is required.

## Deferred beyond v4.26

- Permanent background task daemon and watch mode across separate invocations.
- Windows persistent services (explicit unsupported diagnostic) and non-Linux event-driven filesystem watchers.
- Non-Linux filesystem dependency tracing (Linux uses `strace`).
- OS-enforced CPU/memory limits; scheduling declarations remain budgets/estimates.
- Richer distributed orchestration and broader ecosystem-specific test-framework discovery beyond automatic CTest/GoogleTest/.NET discovery and explicit `splitTests.items`.
- Hermetic sandboxing/isolation beyond trusted-worker guidance; separate future campaign.

---

# v4.26 Round 2–6 extensions

The expanded campaign adds workflow infrastructure while keeping ordinary website builds and local task execution independent of optional services.

## Native dependency-aware watch mode

```bash
nift watch build test
nift watch --roots build test --watch-interval-ms 200 --watch-debounce-ms 100
nift watch test --project frontend --affected
```

`nift watch` runs the requested graph once, snapshots relevant declared inputs, external inputs and configuration/project metadata, and reruns the requested graph after debounced changes. Linux watches dynamically added directories with inotify, reconciles queue overflow through full snapshots, and falls back to polling when watch limits are exhausted or `NIFT_WATCH_POLL=1`; other platforms use bounded polling. Added, deleted, renamed and modified matching files are detected; generated outputs owned by tasks are excluded to prevent feedback loops. Configuration changes reload the graph on the next cycle; invalid mid-edit configuration is reported and retried. Outputs/state remain protected by the normal task graph, cache and single-execution locks; cycles never overlap because a rerun begins only after the previous pass finishes. `--watch-max-runs N` bounds runs for tests/automation. Persistent services are reused across watch cycles via fingerprint-keyed generations and restart according to their restart policy.

## Persistent tasks and managed services

```json
{
  "tasks": {
    "database": {
      "command": "./start-database.sh",
      "persistent": true,
      "cache": false,
      "readiness": {"command": "./check-database.sh", "timeoutSeconds": 30, "intervalMs": 100}
    },
    "integration-test": {
      "command": "pytest integration",
      "services": ["database"],
      "inputs": ["tests/**"],
      "outputs": ["reports/integration.xml"],
      "cache": true
    }
  }
}
```

- Persistent tasks cannot enable result caching and are never treated as finite cached artifacts. They are started asynchronously (POSIX process group; Windows returns an explicit unsupported diagnostic in this candidate), logs are written to `.nift/tasks/services/<task>.log`, and readiness probes run until success or timeout.
- Tasks declaring `services` wait for those persistent tasks and fail if a service crashes or readiness times out. Services are shared within an invocation, stopped with graceful process-tree termination after the invocation (or cancellation), and crash detection fails affected/new tasks. Named/exclusive resource declarations apply normally.
- The report distinguishes services with `status: "service-ready"`, `persistent: true`, `service_pid`, `service_log` and `readiness_ms`.

## Strict environment modes and secrets

Config keys: `task-environment-mode` (`inherit` default, `strict`, `passthrough`), `task-environment-allow`, `task-environment-passthrough`, `task-environment-secrets`. Task keys: `envMode`, `envAllow`, `envPassThrough`, `secretEnv`.

- `inherit` preserves v4.25 inherited-environment behaviour.
- `strict` passes only declared `env` values, declared `envInputs`, allowlisted names and platform essentials (PATH/HOME/temp/locale on POSIX; SystemRoot/ComSpec/PATHEXT/etc on Windows). The child environment is replaced rather than merged.
- `passthrough` is strict plus explicitly listed non-fingerprinted variables (they are inherited but do not join the cache key unless also `envInputs`).
- Secret names (global or task) are never sent to distributed workers, are excluded from cached manifests/log retention and have their values redacted from JSON reports, diagnostics and profile output. Environment values remain hashed rather than stored; commands that themselves write secrets to streams cannot be fully controlled beyond redaction/non-retention.

## Workspace querying and architectural boundaries

```bash
nift projects --json
nift projects --affected --base origin/main --json
nift graph --json [tasks...]
nift explain build --project frontend --json
```

`projects --json` reports ids, paths, visibility, tags, dependencies, dependants, task lists and metadata provenance; `graph --json` reports commands/scripts, dependencies, dependants, services, inputs/outputs, cache/persistent flags and affected markers; `explain` reuses the dry-run/explain pipeline with resolved configuration and invalidation reasons.

Project files may declare `tags`, `visibility` (`public`/`internal`), `allowedDependencies` and `forbiddenDependencies` (tag patterns). Workspace `boundaries` rules (`from`, `allow`, `disallow`, `message`) enforce tag-based dependency restrictions; internal projects cannot be depended on by other projects; `projectCyclePolicy` defaults to `error` (or `allowProjectCycles: true`). Boundary/visibility/cycle violations fail before execution with actionable diagnostics. `nift tasks --json` includes resolved fields and `provenance`.

## Ecosystem adapters, dynamic expansion, pruning and auditing

- **Adapters**: `workspace.adapter`/`adapters`/`auto` support discovery for JavaScript/TypeScript (npm/pnpm/Yarn/Bun metadata + package scripts), Rust/Cargo, Python/uv, Go, CMake, .NET, Maven, Gradle, sbt, Sphinx, MkDocs, Doxygen, Make, Ninja and Nift websites, plus declarative custom adapters in `.nift/adapters/*.json` (`schema: nift-adapter-v1`, `name`, optional `detect`, `rootPatterns`, `manifest`, `nameField`, `dependenciesField`, `tasks`). Adapters read manifests/workspace declarations, infer internal dependencies and add standard build/test/lint/fmt/docs/package-script tasks when no workspace task templates are supplied. Persistent dev/start/serve/watch scripts are inferred with cache disabled. Conservative explicit project configuration remains the language-independent source of truth.
- **Dynamic expansion / test splitting**: task `expand: {"items": [...]}`, `{"fromFiles": ["tests/**/*.py"]}` or `{"fromJson": "tests.json"}` expands into stable `task#<slug>` parts (deterministic hash suffix on slug collisions) with `{item}`, `{slug}`, `{index}`, `{stem}` substitution and an aggregate task named `task` depending on all parts. Parts are independently scheduled/cacheable; overlapping static outputs are rejected; workspace fromFiles/fromJson are project-prefixed and placeholders project-relative. `nift run task` runs the aggregate and all parts; changing one item reruns only its part. Framework-aware `splitTests` sugar is documented below.
- **Pruning**: `nift prune <project>... --out PATH [--json] [--force]` copies the dependency-closed workspace subset, project metadata, `${WORKSPACE_ROOT}/` files, common root manifests/lockfiles/licences and rewrites `workspace.projects` to the selected closure. Caches/VCS/node_modules are omitted. For JavaScript workspaces `package.json` workspaces and `package-lock.json` packages are filtered to the selected dependency closure; Cargo/pyproject/go.work selected-project metadata is rewritten. Each reduced workspace should be built and verified against the original.
- **Filesystem auditing**: `--audit-inputs`, `--audit-outputs`, `--infer-inputs` run task commands under Linux `strace -f` file syscall tracing (when available; other platforms report a diagnostic). Observed project paths are compared with declared input/output patterns; undeclared inputs/outputs are reported in JSON (`undeclared_inputs`, `undeclared_outputs`, `suggested_inputs`) and diagnostics. Inferred inputs are suggestions only and never silently alter cache keys. Auditing is observation, not sandboxing; cache hits skip command execution and therefore cannot be audited.
- **Toolchain validation**: named toolchains support `required` (failure is a task error) and `expect` (ECMAScript-style regular expression matched against captured probe output), with persistent probe caching still keyed by declared dependencies.

## Self-hosted distributed execution and cache-miss coordination

Reference coordinator: `tools/distributed_coordinator.py` (dependency-free Python; HTTP/HTTPS, per-project scoped client/worker tokens, lease-based job assignment with fencing, heartbeats/lease expiry, artifact store with SHA-256 verification and size limits).

```bash
python3 tools/distributed_coordinator.py --host 0.0.0.0 --port 8788 \
  --root /srv/nift-coordinator --grant CLIENT_TOKEN:client:project \
  --grant WORKER_TOKEN:worker:project [--lease-seconds 60]
nift worker --coordinator https://coordinator:8788 --token-env NIFT_COORDINATOR_TOKEN \
  --workdir /path/to/project-checkout [--id worker-1] [--max-jobs N]
NIFT_COORDINATOR_TOKEN=CLIENT_TOKEN nift run build --distributed \
  --coordinator https://coordinator:8788 --coordinator-project project \
  --distributed-timeout-seconds 60
```

Client task graph/fingerprinting/scheduling stay local; cache misses are submitted as jobs keyed by task cache key so identical requests deduplicate on the coordinator. Workers execute commands in their configured checkout/cwd, collect declared outputs and upload content-addressed artifacts; the client downloads/verifies artifacts, restores outputs through the normal validated restore path, then revalidates inputs, publishes local/remote cache and state normally. Jobs carry only declared non-secret environment values and env mode; workers should be trusted hosts (use containers/VMs for untrusted code). Coordinator tokens are scoped by project and capability; stale lease completion returns 409; expired leases are reissued; bounded waiting falls back to local execution with a `distributed-fallback` reason when no worker is available (unless the command itself failed). Coordination is job-lease deduplication, not strict exactly-once execution during partitions.

## Optional MCP interface

`tools/nift_mcp_server.py` implements a stdio JSON-RPC MCP server (`initialize`, `tools/list`, `tools/call`) with read-only tools: `nift_projects`, `nift_project_details`, `nift_tasks`, `nift_task_graph`, `nift_affected`, `nift_explain`, `nift_validate`, `nift_profile`, `nift_cache_status`, `nift_docs`, `nift_workers`. `nift_run` is disabled unless explicitly enabled with `--allow-run` or `NIFT_MCP_ALLOW_RUN=1`. The server is optional and not used by ordinary Nift commands.

## v4.27 continuation

Remaining work: permanent background daemon/watch across invocations, Windows persistent services and non-Linux event-driven watchers, non-Linux filesystem dependency tracing, OS-enforced resource limits, broader ecosystem adapters, fingerprint manifests/Merkle acceleration, persistent HTTPS transport pooling and richer distributed orchestration. These are enhancements beyond the certified v4.26 scope.


# v4.26 Round 7–8 extensions

## Stable dynamic task identities and framework test splitting

`expand.items`, `expand.fromFiles` and `expand.fromJson` generate stable expanded task ids: `task#<slug>` for plain item names and a deterministic suffix hash on slug collisions. `expand.fromJson` reads a JSON array (or an object with an `items` array) of strings or objects (`name`/`id`/`item`/`path`) from a project-relative file (including `${WORKSPACE_ROOT}/...`), records the manifest as an input, and keeps ids deterministic when items are reordered.

`splitTests` is framework-aware sugar over dynamic expansion. Supported frameworks: `pytest`, `jest`, `vitest`, `playwright`, `cargo` (file-based discovery/command defaults) and `ctest`, `gtest`, `dotnet` (automatic discovery from build/test metadata, with explicit `items` also accepted). Options: `framework`, `patterns`, `items`, `command`, `inputs`, `outputs`. Split tasks default to cacheable unless `cache: false` is explicit; a task may use framework defaults with no command/script, otherwise it must declare exactly one of `command`/`script`. Workspace/project split patterns and inputs/outputs are project-prefixed. `expand.items` remains the generic low-level form.

## Dependency modes (`dependencyMode`)

Task field `dependencyMode` selects `declared` (default legacy behavior), `audit`, `strict` or `observed`:

- `strict` requires complete input/output declarations; undeclared filesystem reads/writes or unavailable auditing fail the task.
- `audit` reports undeclared reads/writes and marks the task uncacheable when observation is incomplete.
- `observed` persists an observation contract per task, stabilizes it over two runs, adds observed inputs to the fingerprint, and refuses to cache tasks that create undeclared outputs. Missing/unsupported tracing fails safely. Non-system file accesses outside the project make the trace incomplete, so strict/observed fail closed and audit results are not cached.
- Linux uses `strace`; other platforms report an explicit unsupported diagnostic instead of silently weakening the mode. Contract/state files live under `.nift/tasks/`.

## Lockfile slices (`lockfileInputs`)

`lockfileInputs` declares lockfiles whose relevant dependency slice participates in the task key. For `package-lock.json` v3, Nift maps project package names/dependencies through the lockfile workspace/package entries so an unrelated project's lockfile change does not invalidate other projects, while a relevant dependency change does. Missing lockfiles are represented by a deterministic missing marker. Workspace JavaScript tasks auto-extract `${WORKSPACE_ROOT}/package-lock.json` when applicable. `tasks --json` exposes `lockfileInputs` and `dependencyMode`.

## Persistent file hashing and external fingerprint manifests

Input hashing uses a persistent cache at `.nift/tasks/fingerprints/file-hashes-v1.tsv`, keyed by file identity, size, mtime, POSIX ctime (Windows change time), and mode/type. Same-size/same-mtime content edits with changed ctime invalidate correctly; cache files are disposable derived state and never delete user files. `externalInputs.<name>.manifest` + `manifestTrust` (`validate`/`declared`) reuse immutable external fingerprints; manifests include logical identity, relative paths, types, sizes, SHA-256, modes, symlinks and excluded entries, and are generated with `nift external-manifest PATH --out FILE [--input PATTERN]... [--json]`.

## Graph HTML and changed-input diagnostics

`nift graph --html=FILE` writes a self-contained HTML task graph (topological order, dependencies/dependants, affected highlighting); it combines with `--json` or can be used alone. Cache revalidation failures after execution now report the specific changed input/environment/toolchain/external/lockfile paths in `error` and structured `reasons`, rather than only a generic mutation message.

## Adapter expansion

Make and Ninja adapters infer targets/tasks from build files; the Nift website adapter exposes an inferred `build` task (`nift build --all`, cache disabled) and project metadata without affecting ordinary website builds. Custom declarative adapters are loaded from `.nift/adapters/*.json` and can be selected by `workspace.adapter` or auto-detected. Package scripts for persistent development servers are inferred with cache disabled.

## Distributed hardening

- Workers only receive jobs for projects authorized by their coordinator token grant; worker ids are bound to token hashes so a token cannot hijack another worker's lease; cross-token poll/complete/registration is rejected.
- Workers send periodic lease heartbeats and renew leases for long jobs; stale or duplicate completions are rejected with 409.
- Tasks that depend on secret environment values are forced local (`distributed-local-secret`) so secrets never leave the client host; tasks can opt out of remote execution with `"distributed": false`.
- Workers execute in their configured checkout; untrusted code still requires containers/VMs. Remote/distributed protocols remain dependency-free Python reference implementations plus the native client.

# v4.26 completion extensions (Rounds 9–12)

## Reliability, retries and scheduling

Task fields `retries` (0–100) and `retryDelayMs` (0–60000) retry a failed local command; `attempts` appears in JSON reports when greater than one. Persistent services support `restart` (`on-failure` default, `always`, `never`) and `restartDelayMs`. `nift watch` keeps persistent services alive across watch cycles (fingerprint-keyed reuse, restart policy on crash, dependency task cache generations updated when a service restarts); Linux inotify watches dynamically added directories, reconciles queue overflow through full snapshots, falls back to polling on watch-limit exhaustion or `NIFT_WATCH_POLL=1`, and `NIFT_WATCH_MAX_WATCHES` bounds watch count. Duration-aware scheduling uses historical execution durations stored in `.nift/tasks/durations.json` as a secondary priority together with critical-path depth and resource demand. Resource-constrained scheduling keeps blocked tasks in resource-specific waiter heaps and wakes only tasks waiting for a released exclusive/named resource or a freed CPU/memory/worker slot, instead of reconsidering every blocked task on every completion. `--profile` reports scheduler loop iterations, heap operations, blocked enqueues, selective wakeups and blocked-task reconsiderations. `--shard INDEX/TOTAL` selects a balanced subset of `splitTests` parts using historical durations; an empty shard fails explicitly.

## Dependency intelligence and adapters

`lockfileInputs` slices dependency-relevant entries for npm `package-lock.json`, pnpm, Yarn classic/berry, Bun text lockfiles, Cargo.lock, uv.lock, poetry.lock, Pipfile.lock, requirements.txt, go.sum, .NET packages.lock.json, Maven pom.xml and Gradle lockfiles. Unrelated lockfile changes do not invalidate other project tasks while transitive dependency changes do when the lock format carries a dependency graph. `nift prune` rewrites pnpm workspace package lists in addition to package.json/package-lock, Cargo, pyproject/uv and go.work metadata. Script-based adapters in `.nift/adapters/*.{sh,py,...}` are invoked with `describe` and must output a `nift-adapter-v1` JSON document; results are cached by script content hash in `.nift/tasks/adapters-cache.json`. `workspace.sourceBoundaries` (or implicit enablement when boundary rules are declared) scans JS/TS/Python/Rust/Go imports for undeclared or disallowed cross-project dependencies.

## Distributed execution and remote cache

Jobs carry `priority`, `criticalPath`, `maxAttempts`, required `capabilities`, `namedResources`, `sourceRevision` and optional `sourceArtifact`. Workers register `--capability NAME` and `--named-resource NAME=COUNT`, renew leases, and reject stale/replayed completions except exact idempotent retries; the coordinator requeues failed workers until `maxAttempts`, persists state across restarts, sorts eligible jobs by priority/critical path, and matches capabilities/named resources. `--distributed-source` (or `task-coordinator-source-distribution`) uploads a deterministic source archive; workers verify its digest, unpack it into an isolated per-job workspace, execute there, collect outputs, and clean up. Without source distribution, Git source revisions are verified when both client and worker checkouts are Git repositories. Client polling retries transient/network failures until the timeout; distributed completion is lease-fenced and idempotent. Self-hosted remote cache HTTP/1.1 servers support keep-alive; the native client pools persistent POSIX HTTP connections for `http://` endpoints (HTTPS continues through curl with certificate verification and proxy support), with streaming upload/download and chunked response handling.

## Test orchestration

`splitTests` supports automatic discovery for CTest (`add_test`), GoogleTest (`TEST`/`TEST_F`/`TEST_P` macros) and .NET test attributes in addition to file-based pytest/Jest/Vitest/Playwright/Cargo splitting. Optional `junit`/`json` templates expand `{junit}` and `{json}` in part commands and inputs/outputs; `junitAggregate`/`jsonAggregate` produce consolidated reports written after execution (including when parts fail). Aggregated JSON (`nift-test-results-v1`) records discovered parts, per-part status/exit/error/duration, report contents, totals, and failure attribution; missing reports and failed parts are explicit failures and never cached as success. Test framework task lists expose `test_reports` in run JSON.

## Filesystem and JSON hardening

Direct publication checks write/close errors (including delayed `close` errors), handles short writes and `EINTR`, retries directory creation if a cached parent vanished, and validates cached POSIX directory identities on mutating lookups so renamed/replaced directories cannot silently redirect output. Atomic writes remove partial temporaries and preserve previous contents on failure. JSON parser adversarial coverage includes malformed UTF-8, escapes, surrogates, control characters, truncation and large strings; runtime JSON conversion moves values without deep copies.


## v4.26 scalability and infrastructure hardening notes

Fast deterministic scalability guards live in `tests/v426_scalability.py`
(`make test-v426-scalability`); dedicated-host component workloads live in
`benchmarks/component_scaling_v426.py`; manifest scaling and differential tests
live in `benchmarks/manifest_validation_v426.py` and
`tests/v426_manifest_validation.cpp`. The self-hosted coordinator indexes
pending jobs and expires leases from a heap with HTTP/1.1 keep-alive and atomic
state persistence. The optional MCP server caches parsed documentation lines by
file mtime/size; ordinary Nift commands remain independent and MCP execution is
still opt-in. Persistent HTTPS transport pooling remains deferred: POSIX HTTP
connections are pooled in-process, while HTTPS uses verified `curl` per request
to retain proxy/CA semantics. The post-v4.26 authoritative roadmap
(`docs/handover/ROADMAP.md`) records three planned future campaigns: persistent
task-engine daemon, hermetic execution and sandboxing, and continuous
self-improvement orchestration. They are not v4.26 capabilities. Campaign status
is tracked in `docs/evidence/v4.26-scalability-checklist.md`.


## v4.26 final adversarial and scalability hardening

- Automatic cache maintenance records namespace-specific dirty markers and
  versioned state files with layout fingerprints; publication marks dirty
  before visibility, state replacement is atomic, failures to record dirty or
  complete maintenance fail closed, and clean runs only trust state when
  metadata/layout/limit match. Legacy global state forces conservative scans.
  The cache-layout fingerprint detects external/older-version writes (tested
  with released v4.25) and mixed-version execution rebinds only identical
  executable evidence when executable code is unchanged.
- Input fingerprinting uses immutable shared input snapshots, pre-serialized
  input key bytes, a collision-resistant input-set digest for large input sets
  (legacy cache-key bytes preserved for small sets; v4.25/v4.26 legacy cache
  compatibility remains covered), and a bounded invocation-wide input-pattern
  cache keyed by positive pattern plus effective exclusion rules and
  length-prefixed components. The cache is cleared after task execution/output
  restoration; key paths/patterns cannot collide through separator characters.
- Distributed coordinator persistence uses an append-only sequence-numbered
  JSONL journal, durable append before state application, checkpoint snapshots
  with a sequence watermark, atomic snapshot and journal replacement, explicit
  fail-safe after failed rollback/synchronization, and conservative recovery of
  incomplete tails. Corrupt state/journal records fail startup. Lease expiry,
  running-job counters, pending priority heaps, platform eligibility using the
  registered worker platform, cap/memory/named-resource checks and worker
  heartbeats are indexed/incremental. HTTP 2xx/error/retryable classifications
  are explicit in the native distributed/remote clients; 409 lease loss is
  terminal. Workers apply strict/passthrough environment modes, enforce task
  timeout via POSIX `timeout`, start heartbeats before source preparation and
  discard results after lease loss. Watch mode registers watches before its
  initial inventory and keeps the pre-execution baseline until the next cycle so
  changes arriving during execution trigger another run; event-driven mode
  avoids idle whole-tree rescans and falls back to polling only where needed.
- Workspace source-boundary checking uses package/module/crate/project indexes
  and memoized resolution; task dependency resolution uses a task-name index.
  The remote cache pack server streams object chunks with bounded memory.
- Face/compatibility limits documented in `docs/handover/ROADMAP.md` and the
  campaign checklist: Windows lacks native per-task timeout enforcement in the
  distributed worker; persistent HTTPS pooling/matched HTTP-HTTPS benchmarking,
  shared parsed lockfile closure memoization, extreme million-file/million-job
  fixtures, and broad real-world competitive runner benchmarks remain explicitly
  deferred/limited rather than claimed complete.


## v4.26 R24 pre-certification hardening

- Coordinator storage directories are owned by an exclusive OS-level lock
  (POSIX flock/Windows file lock) acquired before recovery/mutation; a second
  coordinator process refuses to start and forced termination releases ownership.
  Lease timestamps are calculated inside the critical section and skip
  checkpointing under lease/heartbeat mutations (bounded by event-count and
  monotonic elapsed-time triggers with retry backoff); slow durability cannot return an
  already-expired lease. Coordinator state/journal durability uses sequence
  watermarks, atomic replacement, fail-safe on unrecoverable persistence errors.
- Watch mode watches the project root itself, declared external input roots
  (including nearest existing ancestor for missing paths) and symlink target
  directories, refreshes watchers on events/forced reconciliation, and
  separates polling interval sleep from event mode. External, root-level and
  newly created directory changes are detected without unrelated in-tree events.
- All internal invocation cache identities (input snapshots, positive input
  patterns, toolchains, external scans, lockfiles and watch snapshot entries)
  use length-prefixed structured components rather than ambiguous delimiters.
- Correctness addendum: R23 leasing benchmark 5.24 s at 5,000 jobs met the
  <10 s target; submit 5.37 s narrowly missed <5 s. Watch 100k-file benchmark
  measures startup + initial execution (max-runs 1), not settled event latency;
  shared fingerprinting and watch extreme-scale targets remain documented
  limitations, not regressions.


## R24 final lease, ownership and watch hardening

Coordinator storage roots use an exclusive OS ownership lock (second process
refuses startup). Lease expiry is computed from an injectable clock inside the
critical section; lease/heartbeat persistence that cannot leave sufficient
remaining lifetime is rejected/requeued rather than acknowledged as valid.
Deferred checkpoints are still bounded by both event-count and elapsed-time
triggers, and journal growth remains bounded under sustained lease/heartbeat
traffic. Watch registers the project root, external input roots (including
nearest existing ancestors for missing paths), and symlink target directories,
so external/root-level/new-directory changes do not require unrelated in-tree
events. All invocation cache identities use length-prefixed components.


## R24 monotonic checkpoint and sustained heartbeat hardening

Coordinator uses separate injectable wall and monotonic clocks: lease timestamps
and persisted recovery remain wall-clock based; checkpoint intervals and retry
backoff use monotonic elapsed time so wall-clock jumps cannot defer or storm
checkpoints. Checkpoints are bounded by event count and monotonic interval even
under heartbeat-only traffic, and failed checkpoints apply bounded exponential
backoff. Successful heartbeat/lease responses verify sufficient remaining lease
lifetime after persistence; insufficient assignments are durably requeued and
not acknowledged. Adversarial guards cover sustained heartbeat-only traffic,
backward/forward clock changes, checkpoint failures/backoff, slow persistence,
ownership locks, torn-tail recovery and external/root watch paths (13 groups).


## R25 final performance hardening

Coordinator pending queues are grouped by complete eligibility profile (project,
platform, capabilities, named resources, CPU/memory requirements), eliminating
repeated scans/pop-reinsert of whole ineligible groups during worker polling
while preserving global priority order. Shared input scanning skips duplicate
pattern-map copy/cache work for single-positive-pattern tasks, reducing peak
memory in watch/large-input workloads. Monotonic and wall clocks remain separate
and independently injectable; checkpoint retry backoff uses monotonic time.
