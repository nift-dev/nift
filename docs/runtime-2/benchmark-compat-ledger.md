# Benchmark compatibility rediscovery ledger

Candidate: code `f5202caa`, records tip `2df131ce` on `runtime-2-diff-cert` (Linux x86_64, local host).
Purpose: record whether the original Nift Labs workloads run on the current
Runtime 2.0 candidate, and separate genuine gaps from intentional language
changes and local toolchain limits. Local runs are functional correctness
evidence, never official performance results.

## Suites located

Authoritative local benchmark tree: `/home/nick/Repositories/nift/nift-benchmarks`.
Eight suites:

| Suite | Original workload |
|---|---|
| scripting-benchmark | 43 available Nift source/golden pairs across sanity, arrays/strings/hash, dynamic programming, graphs, structured data, filesystem, shell |
| shell-benchmark | shell startup, filesystem, process, pipeline, algorithm and real-world workloads |
| filesystem-automation | long-running Nift/Python/Node/Bun/Go protocol adapters over project trees |
| concurrency | long-running adapters for scheduling, CPU, files, process, async, mutex/atomic and held-task workloads |
| task-runners | Nift build task graphs (20/100/1000 mixed tasks) vs Turbo/Nx |
| build-systems | GNU Make vs Ninja vs Nift native-code build graphs |
| template-engines | embedded Nift Engine rendering vs Jinja2/Nunjucks/Handlebars/LiquidJS |
| website-generator-benchmark | 100/1000/10000-page Nift/Hugo/Astro/VitePress builds |

## Functional results at `f5202caa`

| Suite | Result | Evidence |
|---|---|---|
| scripting-benchmark | **PASS 43/43** available Nift workloads; `NIFT_VM=require`, every run `outcome=vm`, `legacy_executions=0`, golden stdout/exit match | Copied `benchmarks/` to a scratch root; ran each `.f` with `NIFT_VM=require`; JSON at `/tmp/scripting-bm-functional.json` during the session |
| shell-benchmark | **PASS 26/26 Nift smoke cases** after documented syntax ports (below) | `workload_campaign.py --shells nift --smoke` against a temp copy; all Nift cases PASS, `WORKLOADS_PASS` |
| filesystem-automation | **PASS 8 protocol kinds** (`walk`, `read`, `hash-portable`, `manifest`, `copy`, `filter`, `mixed`, `generate`) vs the Python adapter, sorted JSON equality; `NIFT_VM=require` | Temp adapted adapter; `large-read` omitted (G5) |
| task-runners | **PASS** 20-task Nift build graph; all 20 actions started/completed once, outputs certified | `generate(...,20,'nift',4)` + `nift build --all` + `certify` |
| build-systems | **PASS** 50-unit/light Nift native build; `build/bin/app.exe` produced and ran (`2057`) | `native.generate(...,50,'light',2)` + `nift build` |
| website-generator-benchmark | **PASS** 10-page Nift fixture; 10 routes, exact title/heading/content; no VM/compiler execution (`NIFT_VM_STATS` absent) | `benchmark.nift_fixture` + `nift build --all` |
| template-engines | Not re-run locally (embedded `libnift_c` adapter build); website/template smoke passes unchanged | See residual |

## Gap ledger

### G1 — Nested scalar path argument refused (FIXED, general)
- Original: filesystem adapter `execute(p[0], p[1], ...)` / `p[3].to_int()`.
- Repro: `fn(take(x)){return x+1}; p:=["1","2"]; print(take(p[1].to_int()))`.
- Cause: `argument_path` refused every path nested in a larger argument in
  entry scripts. Scalar reads are value reads.
- Fix: `src/rt/compiler_paths.cpp` permits a nested path when its reached kind is
  scalar; aggregate/place/alias paths keep the refusal.
- Regression: `tests/rt/vm_unit.cpp` `check_nested_path_argument`.
- Commit: `f5202caa`.

### G2 — Unqualified seven native names (INTENTIONAL, R6/L6)
- Original shell/filesystem adapters call `ls`, `touch` without `native::`.
- Current VM intentionally refuses unqualified `cat/cp/mv/rm/ls/mkdir/touch`.
- Port used for benchmark verification: replace with `native::ls` / `native::touch`.
- Not a runtime defect; documented current-language contract.

### G3 — Prefix `!` precedence (INTENTIONAL, R9/CP10)
- Original adapters use `!rel.ends_with(...)` inside logical expressions.
- Current VM refuses the legacy prefix precedence. Port used: explicit nested
  `if` blocks (or `== false` where safe).
- Not a runtime defect; the original source depends on legacy's textual
  precedence.

### G4 — Member on a call result in loop-ambiguous code (PORTED; residual)
- Original: `stat(p).size` and `substr(...).to_int()` inside loop-called code.
- Current VM refuses `postfix-receiver:member` when the legacy error wording
  could depend on the loop context.
- Port used: assign the call result to a binding, then read the field/method.
- This is a candidate general relaxation (known `stat`/process result shapes),
  but it was not changed during rediscovery; keep it as a residual capability
  gap to review before certification.

### G5 — Bytes indexing in filesystem `large-read` (UNSUPPORTED; documented)
- Original: `data := open_bytes(p); v = data[0]*256 + data[data.size()-1]`.
- Current VM refuses the bytes index (`type:index`).
- The adapted functional probe omitted only the `large-read` kind; every other
  filesystem protocol kind was compared exactly against Python.
- This is an intentional limitation for now, not a benchmark modification used
  to claim parity.

### G6 — Thread future `.join()` (PORTED)
- Original concurrency adapter uses `h.join()` on `thread(...)` handles.
- Current VM refuses member access on a future (`coro-future-flow:Member`).
- Port used: `await h`. Equivalent for the measured join semantics.

### G7 — Unknown-typed index path as call argument (OPEN)
- Concurrency adapter: `p := line.split("|"); execute(p[0], p[1].to_int(), ...)`
  after `line := read()`; inference cannot prove `p[0]` is scalar, so the VM
  still refuses `path-in-call-argument` even with G1 fixed.
- Minimal repro: `while(true) { line := read(); if(line == null) { break }; p := line.split("|"); print(p[0]); break }`
  under `NIFT_VM=require` (the equivalent `if/else` shape compiles).
- This blocks the original concurrency adapter before any scenario runs. It is
  a genuine compatibility gap (unknown-typed scalar path argument), not a
  benchmark-specific issue. No benchmark-recognizer workaround was applied.

### G8 — Loop-context number-to-int (OPEN, after G7 port)
- Porting the concurrency request parse to bind `p[0]`/`p[1]` intermediates
  reaches `context:number-to-int` for `p[1].to_int()` inside the request loop.
- The VM intentionally refuses the context-dependent legacy number-to-int
  behaviour in prepared/loop code. The original adapter parses requests inside
  `while(true)`, so the concurrency suite is not VM-compatible without a
  general loop-context number conversion decision or an adapter restructure.
- Not a benchmark-specific recognizer; recorded for a general decision.

## Adapter ports used for verification

Only syntax required by intentional current-language rules was changed; work,
fixtures, operations and outputs were preserved. Ports:
- `ls(` → `native::ls(`; `touch(` → `native::touch(` (G2).
- `!member_call(...)` → explicit nested condition or `== false` (G3).
- `stat(p).size` / `substr(...).to_int()` → bind the call result first (G4).
- `h.join()` → `await h` (G6).
- filesystem `large-read` omitted from the adapted probe (G5); no other kind was
  removed.

## Residual certification-host work

- Run the full official suites only on the authorized Linode/certification host.
- Resolve G7 generally before claiming concurrency adapter compatibility.
- Decide whether G4/G5 become general repairs or documented limitations.
- Embedded template-engine adapter needs a clean `make embed` + adapter build
  from the certified candidate.
- Build-systems full matrix requires Ninja and Make on the certification host;
  local host lacks Ninja.
