# Nift v4.16.0 — post-release publication and benchmark refresh

**Released:** v4.16.0 on 2026-12-18T20:56:14Z (`https://github.com/nift-dev/nift/releases/tag/v4.16.0`).
Release commit `fb738461755837f728704631cee6bbd68b17fa61`; annotated tag object `cd0578a7e701724d6196c8c602a414d54ff72fd7`; published Linux executable SHA-256 `12f96ac56cad7817286b8ae3b64db3cb793ddc37d516391aed3a4dbc4299896b`.

## Distribution publication

- Release workflow `50383241196` succeeded; `publish` and all three `installer-public-smoke` lanes passed. Distribution verification `50404026207` passed all four public-archive lanes.
- Homebrew formula verification `50396795489` passed on macOS arm64 and Linux x86_64; automatic core formula propagation remained pending at verification time and no manual Homebrew PR was opened.
- Chocolatey workflow `50396801173` passed and pushed `nift.4.16.0.nupkg` for moderation.
- Snap workflow `50396806686` passed amd64/arm64 builds; read-only promotion status `50396811813` reported `latest/edge` `4.16.0` ready for amd64/arm64/ppc64el/s390x; stable promotion remained manual/pending.
- Public websites: `nift.dev` source `5ef92f6` / deployment `4cf81a1`; live page reports v4.16.0 and live `/install` is byte-identical to `packaging/install.sh`.
- Labs canonical evidence commit `84ce17fc856de54bd02460d5f2f5e88f632007b6`; Labs source `stage` `8fe119d440135b29ef669dbcbd2dc54fe3569903`; deployment `public` `main` `54cbe1c87be3271349008bc2919d081e842981cd` (initial v4.16 publication `c7abe46`/`32ab5d4`, followed by corrected teardown links). Live `/benchmarks/`, `/benchmarks/website-generator/` and `/sites/artic/` report v4.16.0 on the unchanged canonical URLs.

## Competitive eight-suite campaign

Eight fresh g6-standard-4 Linodes (4 shared vCPU, 8 GiB, us-east, Ubuntu 24.04.5, kernel 6.8.0-155-generic, AMD EPYC 7642) ran one suite each using the published Linux executable:

| Suite | Linode ID | Final state |
|---|---:|---|
| scripting | 114126037 | exit 0, deleted HTTP 404 |
| shell | 114126040 | exit 0, deleted HTTP 404 |
| filesystem-automation | 114126042 | exit 0 after disclosed post-processing, deleted HTTP 404 |
| concurrency | 114126045 | exit 0, deleted HTTP 404 |
| task-runners | 114126049 | exit 0, deleted HTTP 404 |
| build-systems | 114126052 | exit 0, deleted HTTP 404 |
| template-engines | 114126054 | exit 0, deleted HTTP 404 |
| website-generator | 114126056 | exit 0, deleted HTTP 404 |

All eight temporary instances and the migration instance were deleted; the Linode API instance list was empty. Projected competitive campaign spend: **US$2.56** (six short hosts at ~4.0 h and filesystem/build at 4.87/6.66 h, list $0.072/h) against a US$10 authorization.

**Filesystem post-processing rescue:** the first setup attempt failed on git safe.directory before measurement and was restarted; measurements and audits then completed, but the filter-suite copy lacked `scripts/audit_distributions.py`. The parent script was copied in, the filter distribution audit passed (90 cells; 2,190 measured + 90 warmups), and evidence archives were packaged. No observations, fixtures, or sampling decisions changed. The suite’s nested environment metadata retains its historical suite-base label (`4.11.0 source snapshot`); top-level measured identity fields and the canonical binary/source hashes are `fb738461...` / `12f96ac...`.

### Results against the previous v4.15.0 campaign (descriptive; separate cloud hosts)

- **Scripting:** Nift was faster in 29/30 comparable cells (median ratio 0.87×); only `arrays-strings-hash/map-set/large` was slower (+6%).
- **Shell:** all 18 selected Nift workload cells were faster (median 0.83×); selected startup cells were 0.66–0.78× (baseline shell node used EPYC 7542).
- **Filesystem automation:** all 12 selected Nift cells were faster; peers still lead large-tree walk/stat/read/copy/filter workloads and the functional gaps (native SHA-256 and timestamp access) remain.
- **Concurrency:** 10/15 selected cells improved; five regressed, including small differences on `tiny-1000` (1.01×), `fan-1000` (1.03×) and `wait-100` (1.02×), and ~10–11% slower `mutex-8-4` and `files-10000`.
- **Task runners:** Nift remained lowest in 31/31 configurations and was faster in all 12 selected cells.
- **Build systems:** 10/11 selected cells faster; the exception was `tiny/10,000/light/j4/full` at 1.38×. Make/Ninja still lead no-op and large clean full builds.
- **Template engines:** 43/43 comparable Nift cells faster; prepared reuse remains slower than prepared peer APIs and the adapter boundary remains explicit.
- **Website generator (10,000 pages):** fresh-fixture Nift full build +3%; warm full −14%; no-op −60%; one-page −58%; shared-template −18%. All three targeted one-page medians improved (`73.0 s` vs `163.4 s` at 10k); targeted fresh-full at 10k was +3%. Competitor full builds were 6–11% slower on this host.

The canonical campaign evidence is in `nift-experiments/lab-evidence` commit `d8e0a1ce` under `campaigns/20261219-v4160-competitive-benchmark/` and the eight dated suite directories. All raw samples, audits, identities and lifecycle records are retained there.

## Art Institute migration rebenchmark

One fresh g6-standard-4 Linode (`perf416rel`, ID `114126461`, 4 vCPU / 8 GiB, Ubuntu 26.04, kernel 7.0.0-48-generic, AMD EPYC 7642) ran both unchanged migrations (`artic` and `artic-agent`) with the published v4.16.0 Linux executable and the published v4.15.0 comparison binary. It ran 3.93 h (≈US$0.28) and was deleted with HTTP 404 confirmation.

- Clean full `nift build --all`, same prepared content: `artic` **119.1 s** v4.16.0 vs **143.3 s** v4.15.0; `artic-agent` **100.2 s** vs **106.2 s**. Metadata equality passed for both; output byte equality was false in the retained comparison (generated bytes differ), so no byte-identical claim is made for the cross-version full builds. Same-binary dirty incremental/oracle equivalence passed.
- Full 166,512-route incremental: warm no-op medians `artic` **4.1 s** (samples 3.73/6.02/4.14 s) and `artic-agent` **3.5 s** (4.44/3.22/3.53 s); status 2-sample medians 3.7 s and 3.4 s. The v4.15.0 no-op probe timed out at 120 s on both.
- Fully dirty incremental + oracle output/metadata equivalence passed; individual/10/100 updates completed in ~3–5 s; shared artworks template updates took 98.7 s / 71.5 s. Complete cold pipelines measured 519.7 s / 486.0 s (including Python preparation, search index, and redirects).
- Evidence updates: `nift-experiments/artic` `b233c65de3bed3c4b3ad3cbbf448d75ffe76aa40`; `nift-experiments/artic-agent` `ab94ffc5ffd6c5e48b97a7449acbfd23a3230b2a`. Lab `/sites/artic/` refreshed with the published-binary results. Historical v4.15.0 scaling/runtime/maintenance cohorts remain separately labeled and were not pooled.

## Independent review checklist

Published calculations were independently checked against retained sample arrays, audit receipts, host identities, and live HTML bytes for both public websites; all release assets and installer hashes matched; no temporary campaign instance remained. Full report and links: `docs/evidence/release-4.16.0/release-verification.md`.
