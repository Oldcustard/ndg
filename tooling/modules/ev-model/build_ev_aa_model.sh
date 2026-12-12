#!/usr/bin/env bash
# Build ev_aa_model.so (v2, runtime-hooking) for the Inster head unit (x86-64, glibc-2.25).
#
# Built inside debian:jessie (glibc 2.19 < the car's 2.25) so the .so cannot pull a GLIBC symbol
# version the car lacks. Pure C: only libc + libdl + libpthread. The libstdc++ / libreceiver-lib
# symbols the shim needs are resolved at runtime (dl_iterate_phdr + dlsym) and validated.
# v2 exports NOTHING the vendor code could bind to (-fvisibility=hidden): hooks are installed by
# swapping validated GOT/vtable slots at load time, so the same .so works when ndg_inject dlopen()s
# it into the running AppProjection (primary) or when it is LD_PRELOADed (legacy).
#
# Output: dev/tooling/bin/ev_aa_model.so
# Usage: ./build_ev_aa_model.sh              (docker debian:jessie -- for the car)
#        NO_DOCKER=1 ./build_ev_aa_model.sh  (host gcc; syntax check only)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUTDIR="$(cd "$HERE/../../bin" && pwd)"
CC_ARGS='-O2 -fPIC -shared -std=gnu99 -Wall -Wextra -fvisibility=hidden -fno-stack-protector -D_FORTIFY_SOURCE=0'
LD_ARGS='-ldl -lpthread'

if [ -n "${CAR_LIBS:-}" ]; then
  # CAR_LIBS=<dir with the head unit's libc.so.6, libdl.so.2, libpthread.so.0> (e.g. a firmware rootfs /lib):
  # host gcc for the code, but every symbol binds to the car's own glibc 2.25 versions. No docker needed.
  echo "[build] host gcc, linked against the car's glibc in $CAR_LIBS"
  gcc $CC_ARGS -include "$HERE/carlibc_compat.h" -nostdlib -o "$OUTDIR/ev_aa_model.so" "$HERE/ev_aa_model_shim.c" \
      "$CAR_LIBS/libc.so.6" "$CAR_LIBS/libdl.so.2" "$CAR_LIBS/libpthread.so.0"
  strip --strip-unneeded "$OUTDIR/ev_aa_model.so"
  if objdump -T "$OUTDIR/ev_aa_model.so" | grep -E 'GLIBC_2\.(1[8-9]|2[0-9]|3[0-9])'; then echo "[build] FAIL: symbol newer than 2.17"; exit 1; fi
elif [ "${NO_DOCKER:-0}" = "1" ]; then
  echo "[build] host gcc (NOT glibc-2.25-safe; syntax check only)"
  gcc $CC_ARGS -o "$OUTDIR/ev_aa_model.so" "$HERE/ev_aa_model_shim.c" $LD_ARGS
else
  echo "[build] docker debian:jessie (glibc 2.19)"
  docker run --rm -v "$HERE":/src:ro -v "$OUTDIR":/out debian:jessie /bin/sh -c "
    set -e
    if ! command -v gcc >/dev/null 2>&1; then
      sed -i 's|deb.debian.org|archive.debian.org|g; s|security.debian.org|archive.debian.org|g; /jessie-updates/d' /etc/apt/sources.list 2>/dev/null || true
      apt-get -o Acquire::Check-Valid-Until=false update >/dev/null 2>&1 || true
      apt-get -o Acquire::Check-Valid-Until=false --allow-unauthenticated --force-yes install -y --no-install-recommends gcc libc6-dev binutils >/dev/null
    fi
    gcc $CC_ARGS -o /out/ev_aa_model.so /src/ev_aa_model_shim.c $LD_ARGS
    strip --strip-unneeded /out/ev_aa_model.so
    chown $(id -u):$(id -g) /out/ev_aa_model.so
  "
fi

OUT="$OUTDIR/ev_aa_model.so"
echo "[build] wrote $OUT"
echo "[verify] sha256: $(sha256sum "$OUT" | cut -c1-64)"
echo "[verify] max GLIBC symbol version (must be <= 2.25):"
objdump -T "$OUT" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1
echo "[verify] exported symbols (expect only ev_aa_model_state):"
nm -D --defined-only "$OUT" 2>/dev/null | grep -v ' [AW] ' || true
