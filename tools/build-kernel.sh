#!/bin/sh
# Build a Linux kernel tree with the Cproc-Linux cproc/QBE toolchain for both
# target C and host tools, without invoking host GCC.  (Cproc-Linux lineage:
# cproc/QBE port and replacement binutils originated in the Cproc-Linux tree.)
#
# Usage: tools/build-kernel.sh <kernel-tree> [make arguments...]
# Example: tools/build-kernel.sh /tmp/linux-scratch bzImage
#
# HOSTCFLAGS selects the GCC-4.2 compatibility view of glibc headers so
# its _FloatN typedefs map to the base C types cproc supports; the
# vendored cproc/qbe sources themselves are built with the host compiler
# by tools/build-toolchain.sh beforehand.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
if [ "$#" -lt 1 ]; then
	echo "usage: $0 <kernel-tree> [make arguments...]" >&2
	exit 2
fi
KDIR=$1
shift
JOBS=${JOBS:-$(nproc)}
HOSTCFLAGS=${HOSTCFLAGS:-"-D__GNUC__=4 -D__GNUC_MINOR__=2 -D__GNUC_PATCHLEVEL__=0"}
CPROC_GCC=${CPROC_GCC:-/bin/false}
export CPROC_GCC HOSTCFLAGS
BINUTILS=$ROOT/build/binutils/bin
if [ -x "$BINUTILS/as" ] && [ -x "$BINUTILS/ld" ]; then
	BPATH=$ROOT/build/binutils/path
	PATH="$BPATH:$PATH"
	export PATH
	CPROC_AS=${CPROC_AS:-$BINUTILS/as}
	export CPROC_AS
	exec make -C "$KDIR" ARCH=x86_64 \
		CC="$ROOT/tools/cc-cproc" \
		HOSTCC="$ROOT/tools/cc-cproc" \
		HOSTCFLAGS="$HOSTCFLAGS" \
		LD="$BINUTILS/ld" \
		AR="$BINUTILS/ar" \
		NM="$BINUTILS/nm" \
		OBJCOPY="$BINUTILS/objcopy" \
		READELF="$BINUTILS/readelf" \
		-j"$JOBS" "$@"
fi
exec make -C "$KDIR" ARCH=x86_64 \
	CC="$ROOT/tools/cc-cproc" \
	HOSTCC="$ROOT/tools/cc-cproc" \
	HOSTCFLAGS="$HOSTCFLAGS" \
	-j"$JOBS" "$@"
