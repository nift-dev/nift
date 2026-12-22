# Async-memory runner stack investigation (v4.20.0 certification)

The v4.20.0 Test integrity run failed consistently in the isolated
`tests/runtime2/async_memory.py` case `threads-default-environment` on GitHub
Actions `ubuntu-latest`:

```text
FAIL threads-default-environment
    depth 400 under 1 GiB, default environment:
    (70, '', 'error: main.f: NIFT_VM internal failure: parallel task execution failed: std::bad_alloc ...')
```

This was investigated rather than treated as an infrastructure rerun:

- GitHub's current `ubuntu-latest` runner image is Ubuntu 26.04 with glibc
  2.43, g++ 15.2 and `RLIMIT_STACK=16 MiB` (`ulimit -s 16384`); the older local
  Ubuntu 24.04/Linode environment has glibc 2.39 and `RLIMIT_STACK=8 MiB`.
- A temporary GitHub Actions diagnostic built the exact v4.20.0 candidate
  (`868c3385`), the previously certified v4.19 main revision (`f04c380d`) and
  the official published v4.19.0 Linux binary from GitHub release assets, then
  ran only `case_default_env` against each on the same runner. **All three
  can produce the same `std::bad_alloc` Internal result**; this is a
  pre-existing Runner-image-sensitive Runtime 2.0/test expectation, not a
  v4.20 regression. The published v4.19.0 binary returned the same raw result
  on the diagnostic run.
- A Linode Ubuntu 24.04 instance (4 vCPU, glibc 2.39, 8 MiB stack) ran the
  isolated case repeatedly against all three binaries with no failures.
  Locally, `taskset -c 0-3` with a 16 MiB stack reproduced intermittent
  `bad_alloc` (1/50 candidate runs), while the same 4-CPU affinity with an
  8 MiB stack passed 50/50 for both candidate and v4.19.0.
- The test's own contract assumes 8 MiB per worker stack (`"the stacks'
  address space runs out (8 MiB reserved per thread)"`). The runtime
  documentation deliberately classifies allocation failure outside task
  creation as Internal; therefore the test must pin its documented 8 MiB
  stack assumption rather than depend on the runner image's default. The
  fix sets `RLIMIT_STACK` to 8 MiB in the test's `limits()` pre-exec hook; it
  does not change `MALLOC_ARENA_MAX`, the 1 GiB address-space limit, expected
  exit codes, or production Runtime 2.0 behavior.

## Confirmation on the GitHub runner

On the same GitHub Ubuntu 26.04 runner image, rebuilding the diagnostic branch
with `ulimit -s 8192` before the isolated case made all three binaries pass:
candidate, f04c and published v4.19.0 all returned
`parallel task resources exhausted` for the depth-400 default-environment run
(and `default_env []`). This confirms the diagnosis and the test-harness fix:
the production Runtime 2.0 behavior is unchanged, the documented 8 MiB
per-thread stack assumption is pinned for the test, and no expected request or
limit diagnostic is relaxed.
