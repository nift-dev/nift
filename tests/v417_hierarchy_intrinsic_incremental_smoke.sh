#!/usr/bin/env bash
# Regression wall for v4.17: templates that use intrinsic page members
# (especially page.name for per-page data lookup) must not become hierarchy
# consumers. Adding/removing an unrelated tracked page must rebuild only the
# affected page(s); genuine hierarchy consumers must still rebuild and match a
# clean full build.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NIFT="${NIFT_BIN:-$ROOT/nift}"
TMP=$(mktemp -d); trap 'chmod -R u+w "$TMP" 2>/dev/null; rm -rf "$TMP"' EXIT
cd "$TMP"
mkdir -p .nift content/data templates public
printf '{"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":"templates/template.html","build-threads":-1,"incremental-mode":"modified"}}' > .nift/config.json
printf '{"tracked":[{"name":"/","title":"Home","template":"templates/root.html"},{"name":"a","title":"A","template":"templates/template.html"},{"name":"b","title":"B","template":"templates/template.html"},{"name":"sib","title":"Sib","template":"templates/sib.html"}]}' > .nift/tracked.json
for n in / a b sib; do out="content/$( [ "$n" = / ] && echo index || echo "$n" ).html"; mkdir -p "$(dirname "$out")"; printf 'body %s\n' "$n" > "$out"; done
printf '{"t":"Home"}' > content/data/index.json
printf '{"t":"A"}' > content/data/a.json
printf '{"t":"B"}' > content/data/b.json
printf '{"t":"Sib"}' > content/data/sib.json
printf '@content' > templates/root.html
printf '$[p := "content/data/" + page.name + ".json"]$[d := inject(p)]$[d.t]|@content' > templates/template.html
printf 'SIB:$[page.siblings.size()]|@content' > templates/sib.html
"$NIFT" build --all >/dev/null
# intrinsic page.name page must not carry a hierarchy dependency; sib must
python3 - <<'PY'
import json
for n in ('a','sib'):
    d=json.load(open(f'.nift/public/{n}.info.json'))
    h='.nift/hierarchy.fingerprint' in d['dependencies']
    assert h == (n == 'sib'), (n,h)
PY
[ "$(cat public/sib.html)" = "SIB:2|body sib" ] || { echo "FAIL: initial siblings"; exit 1; }
# Add an unrelated page: only the new page should rebuild; siblings consumer rebuilds
sleep 0.02
printf '<h1>New</h1>\n' > content/new.html
printf '{"t":"New"}' > content/data/new.json
"$NIFT" track new "New" templates/template.html >/dev/null
out=$("$NIFT" build 2>&1)
printf '%s\n' "$out" | grep -q 'built new' || { echo "FAIL: new page not built: $out"; exit 1; }
printf '%s\n' "$out" | grep -q 'built a' && { echo "FAIL: unrelated page a rebuilt on add: $out"; exit 1; }
printf '%s\n' "$out" | grep -q 'built b' && { echo "FAIL: unrelated page b rebuilt on add: $out"; exit 1; }
printf '%s\n' "$out" | grep -q 'built sib' || { echo "FAIL: hierarchy consumer sib not rebuilt on add: $out"; exit 1; }
[ "$(cat public/sib.html)" = "SIB:3|body sib" ] || { echo "FAIL: siblings after add"; exit 1; }
# Delete it: unrelated pages stay clean, hierarchy consumer updates
sleep 0.02
"$NIFT" rm new >/dev/null
out=$("$NIFT" build 2>&1)
printf '%s\n' "$out" | grep -q 'built a' && { echo "FAIL: unrelated page a rebuilt on delete: $out"; exit 1; }
printf '%s\n' "$out" | grep -q 'built b' && { echo "FAIL: unrelated page b rebuilt on delete: $out"; exit 1; }
printf '%s\n' "$out" | grep -q 'built sib' || { echo "FAIL: hierarchy consumer sib not rebuilt on delete: $out"; exit 1; }
[ "$(cat public/sib.html)" = "SIB:2|body sib" ] || { echo "FAIL: siblings after delete"; exit 1; }
# Incremental output equals clean full-build reference
inc=$(find public -name '*.html' -type f -print0 | sort -z | xargs -0 sha256sum | sha256sum)
"$NIFT" build --all >/dev/null 2>&1
clean=$(find public -name '*.html' -type f -print0 | sort -z | xargs -0 sha256sum | sha256sum)
[ "$inc" = "$clean" ] || { echo "FAIL: incremental output differs from clean"; exit 1; }
echo "PASS: intrinsic page members are not hierarchy consumers; add/delete scoped; hierarchy consumers rebuild; clean equivalence"
