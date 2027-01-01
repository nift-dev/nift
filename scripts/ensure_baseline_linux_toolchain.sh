#!/usr/bin/env bash
# Ubuntu 26.04 GitHub runners default to amd64v3 architecture-variant packages.
# Even with explicit -march=x86-64, the linked startup objects from libc6-dev /
# libgcc-15-dev carry x86-64-v2/v3 ELF ISA notes. Replace those development
# packages with their baseline amd64 variants before building release artifacts.
set -euo pipefail
if [ "$(uname -s)" != "Linux" ] || [ "$(uname -m)" != "x86_64" ]; then
  exit 0
fi

crt_files() {
  for f in "$(gcc -print-file-name=Scrt1.o)" "$(gcc -print-file-name=crti.o)" \
           "$(gcc -print-file-name=crtn.o)" "$(gcc -print-file-name=crtbeginS.o)" \
           "$(gcc -print-file-name=crtendS.o)"; do
    [ -e "$f" ] && printf '%s\n' "$f"
  done
}

needs_baseline=0
if apt-config dump 2>/dev/null | grep -qi 'Architecture-Variants.*amd64v3'; then
  needs_baseline=1
fi
if crt_files | xargs -r readelf -n 2>/dev/null | grep 'x86 ISA needed:' | grep -Eq 'x86-64-v[234]'; then
  needs_baseline=1
fi
if [ "$needs_baseline" = 0 ]; then
  echo "baseline x86-64 development toolchain already active"
  exit 0
fi

sudo apt-get -o APT::Architecture-Variants= update -qq
sudo apt-get -o APT::Architecture-Variants= install --reinstall -y -qq \
  libc6-dev libgcc-15-dev

bad="$(crt_files | xargs -r readelf -n 2>/dev/null | grep 'x86 ISA needed:' | grep -E 'x86-64-v[234]' || true)"
if [ -n "$bad" ]; then
  echo "FAIL: startup objects still require newer x86 ISA: $bad" >&2
  exit 1
fi
echo "baseline x86-64 development toolchain active"
