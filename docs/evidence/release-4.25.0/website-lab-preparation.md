# Prepared website and Lab source changes (local, uncommitted)

Both repositories were built with the certified candidate binary `505eecf1697c871bc2f7dfc207fabbcd9c76e5c7b283a263102895baaf0f4ba9`. Nothing was committed, pushed or published.

## nift.dev (`nift-dev.github.io`)

- `nift build --all` and incremental `nift build`: 126 tracked files; no task cache or task state created.
- Agent readiness: 117 sitemap URLs; canonical display (HANDOVER/MIGRATION/REWRITE/REDESIGN), script extensions, syntax highlight and about example passed.
- `public/install` matches canonical `packaging/install.sh` byte-for-byte.
- Unrelated pre-existing `check_transformation_docs.py` mismatch against a separate sibling checkout remains outside this work.

Changed source files:
- `M` `.nift/tracked.json`
- `M` `content/agents.md`
- `M` `content/docs.html`
- `M` `content/docs/changelog.html`
- `M` `content/docs/commands.html`
- `M` `content/docs/configuration.html`
- `M` `content/docs/installing.html`
- `M` `content/llms.txt`
- `M` `content/sitemap.xml`
- `m` `public`
- `M` `templates/partials/docs-sidebar.html`
- `M` `templates/partials/header.html`
- `??` `content/docs/tasks/`

Key prepared source hashes:
- `content/docs/tasks/examples.html`: `2f90051466be7223b7901f886120ef1cc332ea724f9c7e2ba3d16c6d6338ed0a`
- `content/docs/tasks/ci.html`: `3fbc083fa52636f1425f48baf92bb7a8b0174bb7f13749c494c56ebc5d0afff2`
- `content/docs/tasks/reference.html`: `d2cfc48ebe4c815369047f51d93b17a20dc6cd51baa80b5713a86ae0d44ee608`
- `content/docs/installing.html`: `72ee0736fcc3b318b8bf40c5c4faf553e48f5e99c18ba7411d202a119e84f581`
- `content/docs/changelog.html`: `3be00dd1ec8847a97a830b7b39cc287f61a6aed4bd9c8bc985613cff4fc195de`
- `content/llms.txt`: `e8ca5769f445d19c8290611fd97fb15f610084c2753425e79cb4f6a9250859c0`
- `content/agents.md`: `f77e5fcf1489bce2893c085b11dcbf76bc1c85a01a046f0744b77b70e2d3350a`
- `content/sitemap.xml`: `aa23d16e80f5123313948d1f26d08aaf4cc1a271a69b4317400d7e9beac6aea8`
- `templates/partials/docs-sidebar.html`: `2b6cea0048a4d9c67a56d109f3b020b42ff684624d74620c4cb9dec693f9f4e2`
- `.nift/tracked.json`: `3dbb520fa418cd1d3b1374886a8e1c871e6bdd30782be25f093dcd860630a6db`

## Nift Labs (`lab`)

- Built with candidate: 28 tracked files; incremental build up to date.
- New route: `benchmarks/task-runner-v425/`; `scripts/validate.py` reports no errors for this route. Unrelated pre-existing uncommitted `lefttosolve` files fail the Lab dark/no-blue palette validator; they were not modified.
- New files: `content/benchmarks/task-runner-v425/index.html`, `templates/benchmarks/task-runner-v425/template.html`, `public/benchmarks/task-runner-v425/assets/style.css`.
- Updated: `.nift/tracked.json`, `content/data/benchmarks.json`.

Source hashes:
- `content/benchmarks/task-runner-v425/index.html`: `bb7ea794b08a3d08bc627e2bc1cfaf812a5a3651ea1dfba4e12f35d97c600ca0`
- `templates/benchmarks/task-runner-v425/template.html`: `960c85f46b6721dfedaaf89103b4d54d6f78b1c18751b10ce373e784640e2ade`
- `public/benchmarks/task-runner-v425/assets/style.css`: `4f5e25e49ed16c328a3941d13435a7bb3145a445c23f51f960e5fabae832574f`
