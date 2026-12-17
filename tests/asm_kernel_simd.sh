#!/bin/sh
# Link the kernel's replacement-assembler-built SIMD crypto objects against
# the reference SHA-256/BLAKE2s implementations in tests/asm_kernel_simd.c
# and compare digests for 1..40 blocks.
#
# Needs a completed 7.4 kernel verifier build (tools/verify-kernel-7.4.sh)
# and a host CPU with SSSE3/AVX/AVX2/SHA-NI; the harness itself only calls
# the variants the CPU supports (checked through /proc/cpuinfo).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
KX86=${KX86:-$ROOT/build/src/linux-7.4-rc7/lib/crypto/x86}
HOSTCC=${HOST_CC:-gcc}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/cproc-kernel-simd.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM

[ -d "$KX86" ] || {
	echo "asm_kernel_simd: skip (no kernel build at $KX86; run tools/verify-kernel-7.4.sh)"
	exit 0
}
flags=$(grep -m1 '^flags' /proc/cpuinfo 2>/dev/null || true)
for f in ssse3 avx avx2 sha_ni; do
	case " $flags " in
	*" $f "*) ;;
	*)
		echo "asm_kernel_simd: skip (host CPU has no $f)"
		exit 0
		;;
	esac
done

objs=""
for o in sha256-ssse3-asm sha256-avx-asm sha256-avx2-asm sha256-ni-asm \
	 blake2s-core; do
	[ -f "$KX86/$o.o" ] || {
		echo "asm_kernel_simd: missing $KX86/$o.o (run tools/verify-kernel-7.4.sh)"
		exit 1
	}
	objs="$objs $KX86/$o.o"
done

# shellcheck disable=SC2086
"$HOSTCC" -O1 -static -o "$TMP/harness" "$ROOT/tests/asm_kernel_simd.c" $objs
"$TMP/harness"
