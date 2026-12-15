#!/usr/bin/env bash
# Build bin/navi_mute.so (silences AppNavi's cluster frames while Android Auto guides; 3D-High) for the head unit
# (x86-64, glibc 2.25), then AUDIT it. Built in debian:jessie like build_aa_nav.sh. Pure C: libc + libdl + libpthread;
# AppNavi / Qt symbols are resolved at runtime and validated, never linked.
# Usage: ./build_navi_mute.sh   (NO_DOCKER=1: host gcc, syntax check only - NOT car-safe)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; OUTDIR="$(cd "$HERE/../../bin" && pwd)"
CC_ARGS='-O2 -fPIC -shared -std=gnu99 -Wall -Wextra -Wno-format-truncation -fvisibility=hidden -fno-stack-protector -D_FORTIFY_SOURCE=0'
if [ "${NO_DOCKER:-0}" = 1 ]; then
  gcc $CC_ARGS -o "$OUTDIR/navi_mute.so" "$HERE/navi_mute_shim.c" -ldl -lpthread
else
  docker run --rm -v "$HERE":/src:ro -v "$OUTDIR":/out debian:jessie /bin/sh -c "
    set -e
    if ! command -v gcc >/dev/null 2>&1; then
      sed -i 's|deb.debian.org|archive.debian.org|g; s|security.debian.org|archive.debian.org|g; /jessie-updates/d' /etc/apt/sources.list 2>/dev/null || true
      apt-get -o Acquire::Check-Valid-Until=false update >/dev/null 2>&1 || true
      apt-get -o Acquire::Check-Valid-Until=false --allow-unauthenticated --force-yes install -y --no-install-recommends gcc libc6-dev binutils >/dev/null
    fi
    gcc $CC_ARGS -o /out/navi_mute.so /src/navi_mute_shim.c -ldl -lpthread
    strip --strip-unneeded /out/navi_mute.so
    chown $(id -u):$(id -g) /out/navi_mute.so"
fi
SO="$OUTDIR/navi_mute.so"; echo "built $SO ($(stat -c %s "$SO") bytes) sha256 $(sha256sum "$SO" | cut -c1-64)"
echo "== AUDIT =="
V=$(objdump -T "$SO" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1); echo "  max GLIBC symbol: $V"
[ "$(printf '%s\nGLIBC_2.25\n' "$V" | sort -V | tail -1)" = GLIBC_2.25 ] && echo "  PASS: needs <= GLIBC_2.25" || { echo "  FAIL: needs $V"; exit 1; }
E=$(nm -D --defined-only "$SO" | grep -v ' [AW] ' | awk '{print $3}' | grep -vxE '__bss_start|_edata|_end|_init|_fini' | tr '\n' ' '); echo "  exported: $E"
[ "$E" = "navi_mute_probe " ] && echo "  PASS: exports only navi_mute_probe (the decision function, for host tests)" || { echo "  FAIL: unexpected exports"; exit 1; }
U=$(nm -D --undefined-only "$SO" | awk '{print $2}' | sed 's/@.*//' | tr '\n' ' '); echo "  imports: $U"
echo "$U" | grep -qwE 'socket|connect|sendto|sendmsg|ioctl|bind|popen|system|execve|execl|execvp|fork' && { echo "  FAIL: network/exec/ioctl import"; exit 1; } \
  || echo "  PASS: no socket/connect/send/ioctl/exec/fork/popen (sends nothing itself)"
# the only Qt symbols it may resolve: the call it wraps and QDBusMessage's default constructor (the empty reply)
Q=$(grep -oE '"_Z[A-Za-z0-9_]+"' "$HERE/navi_mute_shim.c" | sort -u | tr '\n' ' '); echo "  resolved at runtime: $Q"
[ "$(echo "$Q" | wc -w)" = 4 ] && echo "$Q" | grep -q '"_ZN12QDBusMessageC1Ev"' && echo "$Q" | grep -q '"_ZN22QDBusAbstractInterface4callEN5QDBus8CallMode' \
  && echo "  PASS: runtime symbols = QDBusAbstractInterface::call (wrapped), QDBusMessage() (empty reply), 2 AppNavi landmarks" || { echo "  FAIL: runtime symbol set"; exit 1; }
grep -q 'static const uint16_t MUTE_IDS\[\]  = { 0x4CC, 0x640, 0x4E8, 0x63E, 0x642, 0x0C7, 0x680, 0x681, 0x6E7 };' "$HERE/navi_mute_shim.c" \
  && echo "  PASS: muted IDs = 0x4CC 0x640 0x4E8 0x63E 0x642 0x0C7(no route only) 0x680 0x681 0x6E7" || { echo "  FAIL: mute ID list"; exit 1; }
