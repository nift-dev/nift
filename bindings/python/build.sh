#!/usr/bin/env bash
# Build the Nift Python binding native extension (nift/_nift<abi>.so).
#
# Locates Python headers via python3-config, compiles the frozen C ABI
# sources into a PER-INVOCATION temporary pic directory and statically links
# them into the extension. Intermediate objects are never shared between
# concurrent build invocations or with the main Makefile, and the final
# artifact is published atomically, so same-binding concurrent builds are
# safe. A fail-fast import check turns a malformed artifact into a build
# failure instead of a first-user-run surprise.
set -euo pipefail
cd "$(dirname "$0")"
EMBED="$(cd ../../ && pwd)"
CC="${CC:-gcc}"
CXX="${CXX:-g++}"
export LC_ALL=C

PYTHON="${PYTHON:-python3}"
PY_INCLUDES="$("$PYTHON" -c 'import sysconfig; print(sysconfig.get_paths()["include"])')"
if [ ! -f "$PY_INCLUDES/Python.h" ]; then
  echo "error: Python headers not found (install python3-dev; set PYTHON=...)" >&2
  exit 1
fi
SUFFIX="$("$PYTHON" -c 'import sysconfig; print(sysconfig.get_config_var("EXT_SUFFIX"))')"

echo "using python headers: $PY_INCLUDES"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/nift-py-build.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT
OBJ="$TMP/cabi-pic"
mkdir -p "$OBJ" nift
CC="$CC" CXX="$CXX" CFLAGS="-O2 -fPIC" bash "$EMBED/scripts/build_vendored_libffi.sh" "$TMP/libffi"
LIBFFI_INCLUDE="$TMP/libffi/install/include"
LIBFFI_A="$TMP/libffi/install/lib/libffi.a"
case "$(uname -s)" in
  Darwin)
    SHARED_FLAGS=(-bundle -Wl,-undefined,dynamic_lookup)
    PRIVATE_FFI_LDFLAGS=(-Wl,-dead_strip)
    ;;
  MINGW*|MSYS*|CYGWIN*)
    SHARED_FLAGS=(-shared)
    PRIVATE_FFI_LDFLAGS=(-Wl,--exclude-libs,ALL)
    ;;
  *)
    SHARED_FLAGS=(-shared)
    PRIVATE_FFI_LDFLAGS=(-Wl,--exclude-libs,ALL -Wl,-Bsymbolic)
    ;;
esac

PARSER_SOURCES=""
for source in "$EMBED"/src/Parser*.cpp; do
  [ -f "$source" ] || continue
  PARSER_SOURCES="$PARSER_SOURCES src/${source##*/}"
done
[ -n "$PARSER_SOURCES" ] || { echo "error: no src/Parser*.cpp sources found" >&2; exit 1; }
# The CP10 parser and CP13 prevalidator that src/ParserScript.cpp calls
# (shared list, src/rt/parser-sources.txt).
[ -f "$EMBED/src/rt/parser-sources.txt" ] || { echo "error: src/rt/parser-sources.txt missing" >&2; exit 1; }
RT_PARSER_SOURCES="$(grep -v '^#' "$EMBED/src/rt/parser-sources.txt" | tr '\n' ' ')"
PARSER_SOURCES="$PARSER_SOURCES $RT_PARSER_SOURCES"
# The CP16 Host layer, CP17 handle table and PageObserver that the legacy
# engine calls (shared list, src/rt/host-sources.txt).
[ -f "$EMBED/src/rt/host-sources.txt" ] || { echo "error: src/rt/host-sources.txt missing" >&2; exit 1; }
RT_HOST_SOURCES="$(grep -v '^#' "$EMBED/src/rt/host-sources.txt" | tr '\n' ' ')"
PARSER_SOURCES="$PARSER_SOURCES $RT_HOST_SOURCES"
# ABI 1.4 programs need the accepted VM/compiler as well as the parser.
for source in "$EMBED"/src/rt/*.cpp "$EMBED"/src/rt/natives/*.cpp; do
  [ -f "$source" ] || continue
  PARSER_SOURCES="$PARSER_SOURCES ${source#"$EMBED"/}"
done
PARSER_SOURCES="$(printf '%s\n' $PARSER_SOURCES | LC_ALL=C sort -u)"

CABI_SOURCES="src/ProjectOwnership.cpp src/PackageTransaction.cpp src/embed/Engine.cpp src/embed/Context.cpp src/RuntimeValue.cpp src/Value.cpp \
  src/FileSystem.cpp src/Sha256.cpp src/JsonFile.cpp src/JsonSchema.cpp src/EmbeddedMinify.cpp \
  markuppp/src/Markup.cpp markuppp/src/AsciiDoc.cpp markuppp/src/ReStructuredText.cpp \
  $PARSER_SOURCES src/Ast.cpp src/Automation.cpp src/Process.cpp src/Hooks.cpp src/ProjectInfo.cpp src/ProjectRead.cpp src/tasks/TaskModel.cpp src/ProjectState.cpp \
  src/WatchList.cpp src/BuildProgress.cpp src/embed/c_abi.cpp src/embed/program_api.cpp"
MARKUP_C_NAMES="blocks buffer cmark cmark_ctype houdini_href_e houdini_html_e houdini_html_u \
  html inlines iterator node references render scanners utf8"
PIC_OBJECTS=""
compile_object() {
  local src="$1"
  local obj="$2"
  case "$src" in
    *.c)
      "$CC" -std=c99 -O2 -fPIC -I"$EMBED/markuppp/vendor/cmark" -c "$EMBED/$src" -o "$obj"
      ;;
    *)
      "$CXX" -std=c++17 -O2 -fPIC -I"$LIBFFI_INCLUDE" -I"$EMBED/include" -I"$EMBED/src" -I"$EMBED/minifypp/include" \
          -I"$EMBED/minifypp/src" -I"$EMBED/markuppp/include" -I"$EMBED/markuppp/vendor/cmark" \
          -c "$EMBED/$src" -o "$obj"
      ;;
  esac
}
for src in $CABI_SOURCES; do
  obj="$OBJ/$(echo "$src" | tr '/' '_')"
  obj="${obj%.*}.o"
  compile_object "$src" "$obj"
  PIC_OBJECTS="$PIC_OBJECTS $obj"
done
for name in $MARKUP_C_NAMES; do
  src="markuppp/vendor/cmark/$name.c"
  obj="$OBJ/markuppp_vendor_cmark_${name}.o"
  compile_object "$src" "$obj"
  PIC_OBJECTS="$PIC_OBJECTS $obj"
done

"$CXX" -std=c++17 -O2 -fPIC "${SHARED_FLAGS[@]}" \
  -I"$PY_INCLUDES" -I"$EMBED/include" \
  src/nift_module.cc $PIC_OBJECTS "$LIBFFI_A" "${PRIVATE_FFI_LDFLAGS[@]}" -pthread \
  -o "$TMP/_nift$SUFFIX"

# Fail-fast: the extension must load with all symbols resolved (catches a torn
# or incomplete link at build time).
"$PYTHON" -c "
import importlib.util, sys
spec = importlib.util.spec_from_file_location('_nift', '$TMP/_nift$SUFFIX')
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
" || { echo "error: built extension does not load (torn link?)" >&2; exit 1; }

mv -f "$TMP/_nift$SUFFIX" "nift/_nift$SUFFIX"
bash "$EMBED/scripts/audit_no_dynamic_libffi.sh" "nift/_nift$SUFFIX"
bash "$EMBED/scripts/audit_private_libffi.sh" "nift/_nift$SUFFIX"
echo "built nift/_nift$SUFFIX"
