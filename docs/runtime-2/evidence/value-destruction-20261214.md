# Value-destruction allocation-accounting blocker — resolution

Candidate branch: `runtime-2-diff-cert` at `7f003896` (base before this fix).
Reproducer: `.build/rt/value-destroy-oom` / `.build/rt/value-destroy-oom-small`
(`tests/rt/value_destroy_oom.cpp`).

## Symptom

`value-destroy-oom property 3000` reproduced the certification blocker exactly:

```
property: 3000 graphs, 6000 releases, 0 injected allocation failures (buffer 32)
value-destroy-oom: 99438 checks, 4774 failures
```

Every failure was `tests/rt/value_destroy_oom.cpp:356` (`g_live == base.allocs`)
while `live_heap_bytes() == base.bytes`. Allocation counts stayed above the
baseline although tracked heap bytes returned to it. Note `injected = 0`: the
release path made no allocations at all, so this was not an injected-OOM
failure.

## Root cause (proven, not inferred)

A temporary in-binary allocation tracker (record return address on `operator
new`, remove on `operator delete`, report surviving allocations) resolved every
leaked site to:

```
std::__detail::_Map_base<unsigned long, std::pair<
    unsigned long const, std::weak_ptr<nift::rt::StructLive>> ...>::operator[]
nift::rt::live_counter_for(unsigned long)
```

`live_counter_for` (src/rt/struct_type.cpp) inserted one
`std::unordered_map` entry per struct-schema version into a process-global
`std::weak_ptr` table and **never removed it**. The entry is a host allocation,
invisible to `live_heap_bytes()` (which tracks only `HeapObject`s), which is
exactly why allocation counts diverged from tracked heap bytes.

This is a genuine, unbounded resource leak: a long-running process (or a
session that redefines schemas repeatedly, or transfer decode that interns
descriptors) grows one table node per distinct schema version forever. It is
not incorrect test accounting and the assertion is valid.

## Correcting the recorded attribution

The prior handover attributed the failure to `4bb95e29` ("keyed-cell
locations"). That commit's `struct_type.cpp` had no `live_counter_for` and no
counter table (`git show 4bb95e29:src/rt/struct_type.cpp`), and its diff does not
touch `struct_type.cpp`. The counter table was added by `7af1ec7b` ("Fix R8
review findings: privacy, lifetimes and isolate remapping"). The keyed-cell
tests introduced at `4bb95e29` (`keyed-cell`, `indexed-cell`) pass at the
candidate. The 4,774 property failures are caused by the R8 counter table, not
by keyed-cell ownership.

## Fix

`src/rt/struct_type.cpp`:

- The counter table and its mutex are deliberately immortal (function-local
  `new`'d singletons). Descriptors can be released during static/thread
  teardown, and the table-removing deleter must still reach the table then. One
  allocation per process, not per version.
- The live counter owns its table entry: a custom `shared_ptr` deleter erases
  the entry (under the mutex, allocation-free) when the last descriptor for a
  version releases the counter. Counter sharing per version is unchanged
  (copy ctor, `StructTypeTable::intern`, transfer decode all key on `version`).
- The candidate counter is constructed **outside** the mutex. A `shared_ptr`
  control-block allocation failure invokes the deleter; constructing outside
  the lock keeps that path from re-entering the held mutex (an earlier draft
  self-deadlocked here, found by independent review).
- Expired entries are pruned on lookup as a defensive bound.

## Permanent regression

`tests/rt/value_destroy_oom.cpp` adds the focused `struct-type` case:

- 64 create/instance/release cycles; each release runs with allocations forced
  to fail and must both free the entry and request no allocation.
- An allocation-failure sweep (allow 0..7) during `test_struct_type` +
  `make_struct`, covering descriptor allocation, the `StructLive` object, its
  `shared_ptr` control block, the table node and the instance. The earlier
  deadlocking draft hangs at the control-block site.

The process-lifetime atom table and the counter table's bucket array are warmed
before any baseline, as the atom table already was; this does not mask the
defect (the per-version node is not cached).

## Verification (candidate with fix, local Linux)

| Command | Result |
|---|---|
| `.build/rt/value-destroy-oom property 3000` | 99438 checks, 0 failures |
| `.build/rt/value-destroy-oom` | 100870 checks, 0 failures |
| `.build/rt/value-destroy-oom struct-type` | 346 checks, 0 failures |
| `.build/rt/value-destroy-oom-small` | 135308 checks, 0 failures |
| `make test-rt-value` | all binaries PASS (value-unit, regress, round2, property 2132609, d040 191779, destroy-oom, small, heap-account-oom, atom-budget, native-budget, heap-limit-zero) |
| `make test-rt-value-sanitize` | all PASS under ASan/UBSan, incl. destroy-oom/small and the 12 stale-reference abort checks |
| `make test-rt-build` | release/checked + mutants PASS; allocation-failure sweeps report no leaks and do not hang |

## Residual notes

- The deleter takes a non-recursive mutex; all strong-reference drops were
  traced so the deleter never runs while that mutex is held on the same thread.
  A theoretical `std::mutex::lock()` failure would terminate; not reachable on
  the audited paths.
- Pre-existing, not introduced here: `StructType::operator=` sets `version`
  before re-deriving `live`; unused in-tree.
