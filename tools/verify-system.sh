#!/bin/sh
# Boot the cproc-built system (kernel + cproc/musl/BusyBox initramfs) in QEMU
# and verify that the BusyBox userland runs.
#
#   tools/verify-system.sh [kernel.bzImage] [timeout-seconds]
#
# Default kernel: the 7.4-rc7 bzImage if present, else the 6.12.122 one.
# Writes build/system/boot.log and build/system/boot.rc.
# Exit status: 0 when the serial log contains "CPROC_SYSTEM: RESULT OK".
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/build
KERNEL=${1:-}
TIMEOUT=${2:-60}

if [ -z "$KERNEL" ]; then
	for k in \
		"$BUILD/src/linux-7.4-rc7/arch/x86/boot/bzImage" \
		"$BUILD/src/linux-6.12.122/arch/x86/boot/bzImage"
	do
		if [ -f "$k" ]; then
			KERNEL=$k
			break
		fi
	done
fi
[ -n "$KERNEL" ] && [ -f "$KERNEL" ] || {
	echo "verify-system: kernel not found (run tools/verify-kernel-7.4.sh or pass a bzImage)" >&2
	exit 2
}

"$ROOT/tools/build-system.sh" >/dev/null
INITRD=$BUILD/system/initramfs.cpio
LOG=$BUILD/system/boot.log
RCF=$BUILD/system/boot.rc

mkdir -p "$BUILD/system"
set +e
set -- -machine pc -m 512M -smp 1 -no-reboot
if [ -n "${QEMU_CPU:-}" ]; then
	set -- "$@" -cpu "$QEMU_CPU"
fi
set -- "$@" \
	-kernel "$KERNEL" -initrd "$INITRD" \
	-append "console=ttyS0 earlyprintk=serial panic=-1 loglevel=7 cproc.mode=test" \
	-display none -serial stdio -monitor none \
	-device isa-debug-exit,iobase=0xf4,iosize=0x04
timeout -k 5 "$TIMEOUT" qemu-system-x86_64 "$@" >"$LOG" 2>&1
qrc=$?
set -e

if grep -q 'CPROC_SYSTEM: RESULT OK' "$LOG"; then
	rc=0
else
	rc=1
fi
echo "$rc" > "$RCF"
echo "verify-system: kernel $KERNEL"
echo "verify-system: qemu rc=$qrc harness rc=$rc log=$LOG"
grep -E 'Linux version|CPROC_SYSTEM:' "$LOG" | tail -20 || true
exit "$rc"
