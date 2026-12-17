#!/bin/sh
# Build host-runnable Cproc-Linux binutils replacements (as, ld, ar, nm,
# objcopy, readelf) into build/binutils/bin/.  Self-contained: sources live
# in toolchain/binutils/ with minimal headers in toolchain/binutils/inc/.
# as/ld/ar are ported from the Cproc-Linux toolchain lineage; --version output
# keeps GNU Binutils 2.44-compatible strings so Linux Kconfig/LD parsing works.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/toolchain/binutils
OUT=$ROOT/build/binutils
CC=${HOSTCC:-${HOST_CC:-gcc}}
mkdir -p "$OUT/bin" "$OUT/obj"

# as/ld/ar are ported from the Cproc-Linux toolchain and use Cproc-Linux's packed/
# ELF headers.  Non-synthetic tools include support code only.
for tool in as ld ar nm objcopy readelf; do
    "$CC" -std=gnu11 -O2 -w -I"$SRC/inc" -c "$SRC/$tool.c" -o "$OUT/obj/$tool.o"
    "$CC" "$OUT/obj/$tool.o" -o "$OUT/bin/$tool"
done
# PATH directory for the kernel build: expose replacements that are safe for
# host-side links too (as/native tools).  ld is intentionally not symlinked
# here because host-tool links via cc-cproc still use the host dynamic linker;
# tools/build-kernel.sh passes LD=.../bin/ld explicitly for target kernel links.
mkdir -p "$OUT/path"
for tool in as ar nm objcopy readelf; do
    ln -sf "../bin/$tool" "$OUT/path/$tool"
done
echo "built: $OUT/bin/{as,ld,ar,nm,objcopy,readelf}"
