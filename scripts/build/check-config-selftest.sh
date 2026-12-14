#!/usr/bin/env bash
# Run with each Bash version to exercise both link modes with real objects.
set -eu -o pipefail
build=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"

expect() {
  local expected=$1 label=$2 status=0
  shift 2
  "$@" >out 2>&1 || status=$?
  if [ "$status" -ne "$expected" ] ||
     { [ "$expected" -eq 1 ] && ! grep -q 'objects were not built by this configuration' out; }; then
    cat out >&2
    printf 'FAIL %s (exit %s, expected %s)\n' "$label" "$status" "$expected" >&2
    exit 1
  fi
  printf 'PASS %s (exit %s)\n' "$label" "$status"
}

export NIFT_INTREE_SIGNATURE='signatures with spaces/default.flags'
printf 'int one(void) { return 1; }\n' >one.cpp
printf 'int two(void) { return 2; }\n' >two.c
printf 'int three(void) { return 3; }\n' >three.cpp
"$BASH" "$build/write-signature.sh" "$NIFT_INTREE_SIGNATURE" c++ -O1 --- cc -O2
"$BASH" "$build/write-signature.sh" build/pic.flags c++ -O0
mkdir -p build/obj-config
mv build/pic.flags build/obj-config/pic.flags
"$BASH" "$build/compile-object.sh" one.o -- c++ -O1 -c one.cpp
"$BASH" "$build/compile-object.sh" two.o -- cc -O2 -c two.c
"$BASH" "$build/compile-object.sh" build/pic/three.o -- c++ -O0 -c three.cpp

check=("$BASH" "$build/check-config.sh")
expect 0 'direct fingerprint' "${check[@]}" c++ -O1 -- one.o
expect 0 'multiple signatures, including cached C template' "${check[@]}" --sets build one.o build/pic/three.o two.o
expect 1 'different flags' "${check[@]}" c++ -O2 -- one.o
expect 1 'different compiler' "${check[@]}" cc -O1 -- one.o

cp one.o good.o
cp one.cfg good.cfg
printf '%s\n' corrupt >>one.o
expect 1 'stale object' "${check[@]}" --sets build one.o
mv good.o one.o
rm one.cfg
expect 1 'missing sidecar' "${check[@]}" c++ -O1 -- one.o
printf '%s bogus\n' "$(cut -d' ' -f1 good.cfg)" >one.cfg
expect 1 'malformed sidecar' "${check[@]}" c++ -O1 -- one.o
mv good.cfg one.cfg
rm "$NIFT_INTREE_SIGNATURE"
expect 1 'missing signature' "${check[@]}" --sets build one.o
printf 'invalid signature\n' >"$NIFT_INTREE_SIGNATURE"
expect 1 'malformed signature' "${check[@]}" --sets build one.o
: >"$NIFT_INTREE_SIGNATURE"
expect 1 'empty signature' "${check[@]}" --sets build one.o two.o

# A multi-call compiler shim resolves several invocation names to one path but
# reports a different --version per name (Homebrew's cc shim is the real case).
# The version cache must not reuse gcc's hash for g++ when both resolve alike.
mkdir -p shim
cat >shim/cc <<'SH'
#!/bin/sh
case "${1:-}" in
  --version) printf 'shim %s 1.0\n' "$(basename "$0")"; exit 0 ;;
esac
exec /usr/bin/cc "$@"
SH
chmod +x shim/cc
ln -s cc shim/gcc
ln -s cc shim/g++
resolved_a=$(readlink -f shim/gcc 2>/dev/null || true)
resolved_b=$(readlink -f shim/g++ 2>/dev/null || true)
if [ -n "$resolved_a" ] && [ "$resolved_a" = "$resolved_b" ]; then
  shim_a=$("$BASH" -c '. "$1/config-id.sh"; config_text "$2/gcc" -O1' _ "$build" "$tmp/shim")
  shim_b=$("$BASH" -c '. "$1/config-id.sh"; config_text "$2/g++" -O1' _ "$build" "$tmp/shim")
  shim_a=${shim_a#*version-sha256 }; shim_a=${shim_a%%$'\n'*}
  shim_b=${shim_b#*version-sha256 }; shim_b=${shim_b%%$'\n'*}
  if [ -z "$shim_a" ] || [ -z "$shim_b" ] || [ "$shim_a" = "$shim_b" ]; then
    echo 'FAIL shim compiler version cache (same hash for distinct compiler names)' >&2
    exit 1
  fi
  echo 'PASS shim compiler version cache'
else
  echo 'SKIP shim compiler version cache (readlink -f does not unify the symlinks here)'
fi
