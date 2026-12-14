# v4.14.0 competitive benchmark campaign plan

Status: prepared, not started. No benchmark infrastructure was provisioned and no
competitive result was measured or published under the v4.14.0 release
authorization.

## Candidate

- Released binary: Nift v4.14.0.
- Annotated tag object `49485e8dfde234ed5fdd6a1e56b5eb4910553f50`, release
  commit `b748a5d639cd7f22bea00c3efe914c0fe823934b`.
- Public archives and SHA-256:
  - `nift-4.14.0-linux-x86_64.tar.gz`
    `2b40bf7a8b70a7a9bd1dddfbacceeea72a91cc4369881663f50f4be82c07232b`
  - `nift-4.14.0-macos-arm64.tar.gz`
    `2102a0d308e18089573a2cccf7332241a3a423769f117cedae18f61522e01f8e`
  - `nift-4.14.0-macos-x86_64.tar.gz`
    `28643de95657778521d296e667403db57757a0cc1b0e7749f29d23eabad3da67`
  - `nift-4.14.0-windows-x86_64.zip`
    `ded4269affb7766efb9e1127b6566d9cabb1676c01201b6d2e242038d8f8ef6e`
- C ABI 1.4.

## Scope

The campaign measures the actual published v4.14.0 binary against the eight
established Nift Labs suites:

| Suite | Focus |
|---|---|
| scripting-benchmark | 43 available Nift source/golden workloads |
| shell-benchmark | 26 Nift smoke workloads and shell/process paths |
| filesystem-automation | 9 protocol kinds including large reads |
| concurrency | supported scenario/cells, fresh and persistent |
| task-runners | 20/100/1000-task graphs |
| build-systems | native-code build graphs vs Make/Ninja |
| template-engines | embedded Engine rendering cells |
| website-generator-benchmark | 100/1000/10000-page site builds |

Use the established workloads and fixtures unchanged. Do not modify a workload
to conceal a runtime deficiency. Functional correctness is recorded before any
timing comparison.

The campaign exercises the capabilities added or repaired after the v4.13.0
campaign: general dynamic operations, broader native arguments, live lexical
injection, persistent closures and schema-version dispatch, aggregate mutation
and reference semantics, expanded concurrency, bytes indexing, conventional
`fn name(args)` declarations and named project tasks.

## Method

- Use the established Linode methodology and the remaining authorized budget
  when the campaign is explicitly started. Do not provision new paid
  infrastructure under the v4.14.0 release authorization.
- Pin the host, kernel, compiler/toolchain, package sources, workload revision
  and suite commit in every report.
- Record medians and variance over the established repetition count; report
  conditions and raw evidence.
- Preserve all historical benchmark evidence. New results are a new campaign
  record, never an overwrite.
- The accepted website-generation performance evidence and the explicit
  389-instruction array-set reference remain unchanged. A production change
  after this release that materially affects a measured path requires a
  bounded re-verification using the same method; no general optimization is
  authorized.
- Do not publish competitive claims until the campaign is complete and
  explicitly authorized.

## Deliverables

1. A campaign identity record: candidate tag/commit and archive hashes, host,
   toolchains, suite commits and package sources.
2. Functional results per suite with failures separated from timing data.
3. Per-suite timing/RSS tables with medians, variance and conditions.
4. A reconciliation against the historical v4.13.0 and earlier benchmark
   records, explicitly distinguishing runtime changes from workload or host
   changes.
5. A public report only after separate publication authorization.

## Out of scope

- New paid benchmark infrastructure.
- Publishing competitive results under this release authorization.
- Modifying workloads or historical evidence.
- JIT, AOT or WASM development.
- Unrelated language expansion or performance optimization.
- Cortex development.
