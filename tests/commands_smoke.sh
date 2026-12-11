#!/usr/bin/env bash
# CLI grammar regression test: `nift commands` must advertise the unified
# build/info grammar and must not advertise the removed historical verbs.
set -euo pipefail
NIFT_BIN="${NIFT_BIN:-$(pwd)/nift}"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/nift-commands-test.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT
cd "$TMP"
mkdir -p .nift content templates public
cat > .nift/config.json <<'JSON'
{"config":{"content-dir":"content/","output-dir":"public/","default-template":"templates/template.html","build-threads":-1,"incremental-mode":"modified"}}
JSON
cat > .nift/tracked.json <<'JSON'
{"tracked":[{"name":"/","title":"Index","template":"templates/template.html"}]}
JSON
echo '@content' > templates/template.html
printf '<p>home</p>\n' > content/index.html

COMMANDS="$("$NIFT_BIN" commands)"

# New unified grammar must be advertised.
for wanted in "build [names...]" "build --all" "build --auto" "build --repair" \
              "info [names...]" "info --all" "info --watching" "info --tracking" "info --names" \
              "status [-p]"; do
    if ! grep -qF -- "$wanted" <<<"$COMMANDS"; then
        echo "FAIL: 'nift commands' does not advertise '$wanted'" >&2
        exit 1
    fi
done

# Removed historical verbs must NOT be advertised.
for removed in "build-all" "build-updated" "build-names" "build-auto" \
               "info-all" "info-watching" "info-tracking" "info-names"; do
    if grep -qF -- "$removed" <<<"$COMMANDS"; then
        echo "FAIL: 'nift commands' still advertises removed verb '$removed'" >&2
        exit 1
    fi
done

# Removed verbs must error with the replacement hint and do nothing.
for pair in "build-all:build --all" "build-updated:build" "build-names:build <names...>" \
            "build-auto:build --auto" "info-all:info --all" \
            "info-watching:info --watching" "info-tracking:info --tracking" \
            "info-names:info --names"; do
    old="${pair%%:*}"; hint="${pair#*:}"
    if "$NIFT_BIN" "$old" >/dev/null 2>&1; then
        echo "FAIL: removed verb '$old' unexpectedly succeeded" >&2
        exit 1
    fi
    if ! out=$("$NIFT_BIN" "$old" 2>&1); then :; fi
    if ! grep -qF "has been removed; use 'nift $hint'" <<<"$out"; then
        echo "FAIL: removed verb '$old' lacks replacement hint (got: $out)" >&2
        exit 1
    fi
done

# Mode exclusivity is a hard error.
if "$NIFT_BIN" build / --all >/dev/null 2>&1; then echo "FAIL: build / --all succeeded" >&2; exit 1; fi
if "$NIFT_BIN" build --all --repair >/dev/null 2>&1; then echo "FAIL: build --all --repair succeeded" >&2; exit 1; fi
if "$NIFT_BIN" info / --all >/dev/null 2>&1; then echo "FAIL: info / --all succeeded" >&2; exit 1; fi
if "$NIFT_BIN" info about --names >/dev/null 2>&1; then echo "FAIL: info about --names succeeded" >&2; exit 1; fi

# Basic grammar works end to end.
"$NIFT_BIN" build >/dev/null
test -f public/index.html || { echo "FAIL: bare build did not produce index output" >&2; exit 1; }
"$NIFT_BIN" build --all >/dev/null
"$NIFT_BIN" build / >/dev/null
"$NIFT_BIN" build --repair >/dev/null
"$NIFT_BIN" info --names | grep -qF '"name"' || true
"$NIFT_BIN" info --names | grep -qF '"/"' || { echo "FAIL: info --names did not list the index name" >&2; exit 1; }
"$NIFT_BIN" info / | grep -qF '"name": "/"' || { echo "FAIL: info / did not show the index entry" >&2; exit 1; }


# DX2: named tasks in .nift/config.json. Commands are shell strings run from
# the project root with inherited environment and standard streams; forwarded
# arguments are appended as quoted words, never as shell syntax.
export NIFT_BIN
cat > .nift/config.json <<'JSON'
{"config":{"content-dir":"content/","output-dir":"public/","default-template":"templates/template.html","build-threads":-1,"incremental-mode":"modified","tasks":{
  "hello":"printf 'hello\n'",
  "args":"printf '[%s]\n'",
  "fail":"exit 7",
  "envtest":"printf '%s\n' \"$TASK_TEST\"",
  "pipe":"printf 'a\nb\n' | grep -c .",
  "redir":"printf x > task-out.txt",
  "pwd":"pwd",
  "rec1":"\"$NIFT_BIN\" run rec2",
  "rec2":"\"$NIFT_BIN\" run rec1",
  "semi":"printf setup; ",
  "comment":"printf setup # trailing comment",
  "semi_comment":"printf setup;# comment",
  "open_dq":"printf '%s' \"",
  "open_sq":"printf '%s' '",
  "cmt_mask":"printf ok # \"\nprintf '%s' \"",
  "cmdsub_mask":"printf ok $(printf x)#\"\nprintf '%s'",
  "cmdsub_plain":"printf ok $(printf x)#x",
  "arith_plain":"printf ok $((1+1))#x",
  "subshell_mask":"(printf ok)#\"\nprintf '%s' \"",
  "dqsub_mask":"printf ok \"$(\"",
  "complex_args":"printf '[%s]\n' \"$@\"; true"
}}}
JSON
test "$("$NIFT_BIN" run hello)" = "hello" || { echo "FAIL: task hello" >&2; exit 1; }
out=$("$NIFT_BIN" run args 'a b' '*c*' '$(echo nope)' '' 'q"x' 'a;b')
test "$out" = $'[a b]\n[*c*]\n[$(echo nope)]\n[]\n[q"x]\n[a;b]' || {
    echo "FAIL: forwarded args became shell syntax: $out" >&2; exit 1; }
test "$(TASK_TEST=value "$NIFT_BIN" run envtest)" = "value" || { echo "FAIL: task env inheritance" >&2; exit 1; }
test "$("$NIFT_BIN" run pipe)" = "2" || { echo "FAIL: task pipeline" >&2; exit 1; }
"$NIFT_BIN" run redir
test "$(cat task-out.txt)" = "x" || { echo "FAIL: task redirection" >&2; exit 1; }
case "$("$NIFT_BIN" run pwd)" in "$(pwd)"*) ;; *) echo "FAIL: task working directory" >&2; exit 1;; esac
"$NIFT_BIN" run > tasks-list.txt
for wanted in hello args fail envtest pipe redir pwd rec1 rec2 semi comment semi_comment open_dq open_sq cmt_mask cmdsub_mask cmdsub_plain arith_plain subshell_mask dqsub_mask complex_args; do
    grep -qE "^  $wanted  " tasks-list.txt || { echo "FAIL: task list lacks $wanted" >&2; exit 1; }
done
if "$NIFT_BIN" run nope >/dev/null 2>&1; then echo "FAIL: unknown task succeeded" >&2; exit 1; fi
"$NIFT_BIN" run nope >/dev/null 2>unknown.err || true
grep -qF "unknown task 'nope'" unknown.err || { echo "FAIL: unknown task diagnostic" >&2; exit 1; }
if "$NIFT_BIN" run fail >/dev/null 2>&1; then :; else test $? -eq 7 || { echo "FAIL: task exit status" >&2; exit 1; }; fi
if "$NIFT_BIN" run rec1 >/dev/null 2>rec.err; then echo "FAIL: recursive task ran" >&2; exit 1; fi
grep -qF "recursive task invocation:" rec.err || { echo "FAIL: recursion diagnostic" >&2; exit 1; }
"$NIFT_BIN" run semi touch pwned >/dev/null
test ! -e pwned || { echo "FAIL: forwarded arg executed after ;" >&2; exit 1; }
"$NIFT_BIN" run comment ARG >/dev/null
"$NIFT_BIN" run semi_comment ARG >/dev/null
# Complex commands receive forwarded arguments as POSIX positional parameters.
out=$("$NIFT_BIN" run complex_args 'a b' '')
test "$out" = $'[a b]\n[]' || { echo "FAIL: complex task positional args: $out" >&2; exit 1; }
if "$NIFT_BIN" run open_dq '"; touch pwned_dq; #' >/dev/null 2>&1; then
    echo "FAIL: unterminated double quote bypass accepted" >&2; exit 1
fi
if "$NIFT_BIN" run open_sq '; touch pwned_sq; #' >/dev/null 2>&1; then
    echo "FAIL: unterminated single quote bypass accepted" >&2; exit 1
fi
if "$NIFT_BIN" run cmt_mask '"; touch pwned_mask; #' >/dev/null 2>&1; then
    echo "FAIL: comment-masked quote bypass accepted" >&2; exit 1
fi
if "$NIFT_BIN" run cmdsub_mask '"; touch pwned_sub; #' >/dev/null 2>&1; then
    echo "FAIL: command-substitution comment bypass accepted" >&2; exit 1
fi
if "$NIFT_BIN" run subshell_mask '"; touch pwned_subshell; #' >/dev/null 2>&1; then
    echo "FAIL: subshell comment bypass accepted" >&2; exit 1
fi
if "$NIFT_BIN" run dqsub_mask 'c(")$";/usr/bin/touch pwned_dqsub;#' >/dev/null 2>&1; then
    echo "FAIL: quoted command-substitution bypass accepted" >&2; exit 1
fi
test "$("$NIFT_BIN" run cmdsub_plain ARG)" = "ok" || { echo "FAIL: safe $()# forwarding" >&2; exit 1; }
test "$("$NIFT_BIN" run arith_plain ARG)" = "ok" || { echo "FAIL: safe $(( ))# forwarding" >&2; exit 1; }
test ! -e pwned_dq && test ! -e pwned_sq && test ! -e pwned_mask && test ! -e pwned_sub && \
    test ! -e pwned_subshell && test ! -e pwned_dqsub || { echo "FAIL: quote bypass executed" >&2; exit 1; }

# A different project with the same task name is not a recursive invocation.
mkdir -p rec-a/.nift rec-b/.nift
cat > rec-a/.nift/config.json <<'JSON'
{"tasks":{"dev":"cd ../rec-b && \"$NIFT_BIN\" run dev"}}
JSON
cat > rec-b/.nift/config.json <<'JSON'
{"tasks":{"dev":"printf b"}}
JSON
test "$(cd rec-a && "$NIFT_BIN" run dev)" = "b" || { echo "FAIL: cross-project task recursion" >&2; exit 1; }

# The primary config may also be tasks-only (no `config` wrapper, no
# tracked.json) and still runs tasks.
mkdir -p tasks-only/.nift
cat > tasks-only/.nift/config.json <<'JSON'
{"tasks":{"hi":"printf hi","where":"pwd"}}
JSON
test "$(cd tasks-only && "$NIFT_BIN" run hi)" = "hi" || { echo "FAIL: tasks-only config" >&2; exit 1; }
test "$(cd tasks-only && "$NIFT_BIN" run where)" = "$(cd tasks-only && pwd)" || { echo "FAIL: tasks-only cwd" >&2; exit 1; }
printf '{"tasks":{"hi":"printf hi"},"bogus":1}\n' > tasks-only/.nift/config.json
if (cd tasks-only && "$NIFT_BIN" run hi >/dev/null 2>&1); then
    echo "FAIL: tasks-only unknown top-level key accepted" >&2; exit 1
fi
printf '{"config":{"tasks":{"a":"printf a"}},"tasks":{"b":"printf b"}}\n' > tasks-only/.nift/config.json
if (cd tasks-only && "$NIFT_BIN" run a >/dev/null 2>&1); then
    echo "FAIL: duplicate task tables accepted" >&2; exit 1
fi
printf '{"tasks":{"spaces":"   "}}\n' > tasks-only/.nift/config.json
if (cd tasks-only && "$NIFT_BIN" run spaces /usr/bin/touch pwned_ws >/dev/null 2>&1); then
    echo "FAIL: whitespace-only task accepted" >&2; exit 1
fi
test ! -e tasks-only/pwned_ws || { echo "FAIL: whitespace task executed args" >&2; exit 1; }

echo "tasks smoke test passed"

echo "CLI grammar smoke test passed"
