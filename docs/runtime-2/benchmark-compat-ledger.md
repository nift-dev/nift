# Benchmark compatibility rediscovery ledger

Candidate: code after G3–G8 repairs on `runtime-2-diff-cert` (Linux x86_64, local host); base candidate `f5202caa`.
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

## Functional results at the G3–G8 candidate

| Suite | Result | Evidence |
|---|---|---|
| scripting-benchmark | **PASS 43/43** available Nift workloads; `NIFT_VM=require`, every run `outcome=vm`, `legacy_executions=0`, golden stdout/exit match | Copied `benchmarks/` to a scratch root; ran each `.f` with `NIFT_VM=require`; JSON at `/tmp/scripting-bm-functional.json` during the session |
| shell-benchmark | **PASS 26/26 Nift smoke cases** with only `native::` name qualification | `workload_campaign.py --shells nift --smoke` against a temp copy; all Nift cases PASS, `WORKLOADS_PASS` |
| filesystem-automation | **PASS 9/9 protocol kinds** vs the Python adapter, sorted JSON equality; `NIFT_VM=require` | Original adapter with only `ls` → `native::ls` (G2); G3/G4/G5/G8 need no source port |
| task-runners | **PASS** 20-task Nift build graph; all 20 actions started/completed once, outputs certified | `generate(...,20,'nift',4)` + `nift build --all` + `certify` |
| build-systems | **PASS** 50-unit/light Nift native build; `build/bin/app.exe` produced and ran (`2057`) | `native.generate(...,50,'light',2)` + `nift build` |
| website-generator-benchmark | **PASS** 10-page Nift fixture; 10 routes, exact title/heading/content; no VM/compiler execution (`NIFT_VM_STATS` absent) | `benchmark.nift_fixture` + `nift build --all` |
| template-engines | **PASS 393/393 certification cells** with a fresh `libnift_c.a` embedded adapter | `python3 scripts/certify.py` |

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

### G3 — Prefix `!` precedence (FIXED, general)
- Original adapters use `!rel.ends_with(...)` inside logical expressions.
- Decision: conventional prefix `!` precedence is the forward contract.
- Fix: `src/rt/compiler_rules.cpp` accepts prefix `!` as a unary operand;
  `vm_chain`/`vm_postfix` expectations updated. Original filesystem conditions
  now compile unchanged.

### G4 — Member on a call result in loop-ambiguous code (FIXED, general)
- Original: `stat(p).size` and `substr(...).to_int()` inside loop-called code.
- Fix: removed the loop-context `postfix-receiver:member` refusal; computed
  receivers use the ordinary dynamic member path and runtime validation.
- Filesystem now passes `manifest`/`filter` and every other kind without the
  intermediate-binding ports.

### G5 — Bytes indexing in filesystem `large-read` (FIXED, general)
- Original: `data := open_bytes(p); v = data[0]*256 + data[data.size()-1]`.
- Fix: `src/rt/compiler_dispatch.cpp` admits bytes indexing by number in any
  context (not only outside loops).
- Regression: `tests/runtime2/semantics/bytes_index.*`; `large-read` restored
  and passes against the Python adapter.

### G6 — Thread future `.join()` (SUPPORTED)
- Direct `thread(...).join()` is already supported by the VM (verified:
  `t := thread(work, 21); print(t.join())` → `42`).
- The concurrency adapter stores handles in arrays; `.join()` on an array
  element is refused by the conservative task-flow check, so the adapted probe
  uses `await h` (equivalent join semantics). No runtime gap for a direct
  handle.

### G7 — Unknown-typed index path as call argument (FIXED, minimal request loop)
- Original concurrency parse: `p := line.split("|"); p[1].to_int()` after
  `line := read()`.
- Fixes: `src/rt/infer_walk.cpp` narrows `x` to non-null after
  `if (x == null) { break/continue/return/throw }`; `compiler_call.cpp` routes
  an unproved `to_int` receiver through dynamic redispatch.
- Minimal request loop now compiles and runs. The concurrency adapter advances
  past the parser to G9.

### G8 — Loop-context number-to-int (FIXED, general)
- Decision: number-to-int has one context-independent run-time conversion.
- Fix: removed `context:number-to-int`; B4 refusal fixtures for loop/callee
  conversion moved to `tests/runtime2/b4/dispatch` with `.vm` goldens.
- Regression: `tests/rt/vm_unit.cpp` `check_benchmark_compat` covers string
  and fractional conversions inside a loop (`42`, `7`).

### G9 — Dynamic element assignment in concurrency queue (FIXED, general)
- Fix: unproved receiver/key element stores use the ordinary `SetIndex`
  mutation protocol; known incompatible families keep the static refusal.
  Computed receivers and keys (call results, nested paths) evaluate once in
  receiver/value/key order and use the same protocol.
- Follow-on general fixes from the same concurrency path: open-union method
  dispatch (zero/one unobservable argument), unproved `for` source through
  IterCheck, unproved arithmetic/ordering through the run-time opcodes,
  task-handle `.join()` from aggregates, and unproved compound/assignment
  binding checks through `CheckType`.
- B4 refusal inventory: one obsolete `context:assignment-error` fixture moved
  to a positive dispatch case (`decl_assignment_runtime_type.f`); all 13,426
  B4 checks pass.
- Concurrency: all 63 supported scenario/cells pass fresh and persistent with
  zero legacy executions; `waiting-memory-10000` remains the benchmark's
  declared out-of-range cell.
- Flush compatibility: the VM flushes each print like legacy, so persistent
  protocol adapters receive `BOOT`/results before EOF.
- B5 aggregate references (owner 2026-12-13): computed/indexed/member/nested
  aggregate arguments share identity; parameter rebinding never replaces the
  caller's binding or storage location; `copy()`/`deepcopy()` are the explicit
  copies. Pinned B5/evaluation-order witnesses plus exact diagnostic pins
  reconcile `vm-adversarial` and `vm-former-replay` to **zero non-approved
  differences**.
- Final integrated checkpoint: `make test-rt-vm` 51/51 suites passed; template
  embedding 393/393; concurrency 63/63 supported cells fresh and persistent;
  filesystem 9/9; scripting 43/43.

## Adapter ports used for verification

Only syntax required by intentional current-language rules was changed; work,
fixtures, operations and outputs were preserved. Remaining ports:
- `ls(` → `native::ls(`; `touch(` → `native::touch(` (G2).
- concurrency `h.join()` → `await h` for array-held handles (G6; direct join is
  supported).
- concurrency queue blocked at G9; no workaround was claimed as passing.

## Residual certification-host work

- Run the full official suites only on the authorized Linode/certification host.
- Resolve G9 (and the observed method/for/comparison gaps behind it) before
  claiming concurrency adapter compatibility.
- Embedded template-engine adapter needs a clean `make embed` + adapter build
  from the certified candidate.
- Build-systems full matrix requires Ninja and Make on the certification host;
  local host lacks Ninja.
