#!/usr/bin/env bash
# v4.17 large-project cache contracts: page-info pack, directory snapshots,
# tracked registry cache, optional-content mode. Exercises the large-project
# paths at small scale via NIFT_INFO_PACK_THRESHOLD.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NIFT="${NIFT_BIN:-$ROOT/nift}"
TMP=$(mktemp -d); trap 'chmod -R u+w "$TMP" 2>/dev/null; rm -rf "$TMP"' EXIT
cd "$TMP"
export NIFT_INFO_PACK_THRESHOLD=10
mkdir -p .nift content/p templates public
printf '{"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":"templates/template.html","build-threads":-1,"incremental-mode":"modified"}}' > .nift/config.json
printf 'T:$[page.title]|@content' > templates/template.html
python3 - <<'PY'
import json, pathlib
tr=[]
for i in range(40):
    tr.append({"name":f"p/{i}","title":f"T{i}","template":"templates/template.html"})
    pathlib.Path(f"content/p/{i}.html").write_text(f"body{i}\n")
pathlib.Path('.nift/tracked.json').write_text(json.dumps({"tracked":tr}))
PY
"$NIFT" build --all >/dev/null
[ "$(cat public/p/3.html)" = "T:T3|body3" ]
# second build creates sidecar cache? wait build writes sidecar at start; then fast caches usable
"$NIFT" build >/dev/null
[ -s .nift/public/page-cache.bin ] || { echo "FAIL: missing compact page cache"; exit 1; }
[ -s .nift/public/dir-snapshot.bin ] || { echo "FAIL: missing dir snapshot"; exit 1; }
[ -s .nift/public/tracked-cache.bin ] || { echo "FAIL: missing tracked cache"; exit 1; }
[ -s .nift/public/authoritative-metadata ] || { echo "FAIL: missing authoritative marker"; exit 1; }
# v4.19: fresh large modified-mode projects publish eligible metadata only in
# page-cache.bin, not per-page .info.json files.
[ "$(find .nift -name '*.info.json' | wc -l)" = "0" ] || { echo "FAIL: unexpected per-page info files"; exit 1; }
echo "PASS  large caches created (authoritative)"
# no-op stays clean
out=$("$NIFT" build 2>&1); printf '%s\n' "$out" | grep -q 'built ' && { echo "FAIL: no-op rebuilt: $out"; exit 1; }
echo "PASS  no-op clean"
# content edit still rebuilds
sleep 0.02; printf 'edited\n' > content/p/4.html
"$NIFT" build | grep -q 'built p/4'
[ "$(cat public/p/4.html)" = "T:T4|edited" ]
echo "PASS  content edit"
# output deletion detected via listing / snapshot refresh and rebuilt
rm public/p/5.html
"$NIFT" build | grep -q 'built p/5'
test -f public/p/5.html
echo "PASS  output deletion recovery"
# corrupted consolidated metadata is detected and rebuilt (no stale metadata fallback)
printf 'garbage' > .nift/public/page-cache.bin
out=$("$NIFT" build 2>&1); printf '%s\n' "$out" | grep -q 'built ' || { echo "FAIL: corrupt pack did not rebuild: $out"; exit 1; }
out=$("$NIFT" build 2>&1); printf '%s\n' "$out" | grep -q 'built ' && { echo "FAIL: corrupt pack recovery left dirty metadata: $out"; exit 1; }
echo "PASS  corrupt pack rebuild"
# tracked registry change invalidates cache and rebuilds only affected page
python3 - <<'PY'
import json
d=json.load(open('.nift/tracked.json')); d['tracked'][1]['title']='RENAMED'; json.dump(d,open('.nift/tracked.json','w'))
PY
"$NIFT" build | grep -q 'built p/1'
[ "$(cat public/p/1.html)" = "T:RENAMED|body1" ]
echo "PASS  tracked cache invalidation"
# clean-vs-incremental output parity
find public -name '*.html' -type f -print0 | sort -z | xargs -0 sha256sum > /tmp/v417-inc.sha
"$NIFT" build --all >/dev/null 2>&1
find public -name '*.html' -type f -print0 | sort -z | xargs -0 sha256sum > /tmp/v417-clean.sha
diff -u /tmp/v417-inc.sha /tmp/v417-clean.sha
echo "PASS  clean parity"
# optional-content project renders without content files, no content dependency
mkdir -p "$TMP/opt/.nift" "$TMP/opt/templates" "$TMP/opt/content" "$TMP/opt/public"
cd "$TMP/opt"
printf '{"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":"templates/template.html","build-threads":-1,"incremental-mode":"modified","optional-content":true}}' > .nift/config.json
printf 'O:$[page.title]|@content|E' > templates/template.html
printf '{"tracked":[{"name":"a","title":"A","template":"templates/template.html"},{"name":"b","title":"B","template":"templates/template.html"}]}' > .nift/tracked.json
"$NIFT" build --all >/dev/null
[ "$(cat public/a.html)" = "O:A||E" ] || { echo "FAIL: optional content output"; exit 1; }
python3 - <<'PY'
import json
d=json.load(open('.nift/public/a.info.json'))
assert 'content/a.html' not in d['dependencies'], d['dependencies']
PY
echo "PASS  optional-content"
echo "v4.17 large cache contracts passed"
