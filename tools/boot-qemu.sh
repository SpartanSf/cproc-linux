#!/bin/sh
# Boot a kernel image in QEMU with the smoke-test initramfs.
#
#   tools/boot-qemu.sh <bzImage> <tag> [timeout-seconds]
#
# INITRAMFS overrides the initramfs path (default build/initramfs.cpio);
# tools/container/run.sh uses it to boot a container-built kernel with the
# container-built smoke initramfs.
#
# Writes build/boot-<tag>.log and build/boot-<tag>.rc.
# Exit status: 0 when the serial log shows CPROC_BOOT: RESULT OK, 1 when the
# kernel ran but userspace checks failed or the boot did not complete, and 2
# when QEMU itself did not start.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
kernel=${1:?usage: boot-qemu.sh <bzImage> <tag> [timeout]}
tag=${2:?usage: boot-qemu.sh <bzImage> <tag> [timeout]}
timeout_s=${3:-90}
initrd=${INITRAMFS:-$root/build/initramfs.cpio}
log=$root/build/boot-$tag.log
rcfile=$root/build/boot-$tag.rc

[ -f "$kernel" ] || { echo "no kernel: $kernel" >&2; exit 2; }
[ -f "$initrd" ] || "$root/tools/mk-initramfs.sh" "$initrd" >/dev/null

mkdir -p "$root/build"
set +e
set -- -machine pc -m 512M -smp 1 -no-reboot
if [ -n "${QEMU_CPU:-}" ]; then
	set -- "$@" -cpu "$QEMU_CPU"
fi
set -- "$@" \
	-kernel "$kernel" -initrd "$initrd" \
	-append "console=ttyS0 earlyprintk=serial panic=-1 loglevel=7" \
	-display none -serial stdio -monitor none \
	-device isa-debug-exit,iobase=0xf4,iosize=0x04
timeout -k 5 "$timeout_s" qemu-system-x86_64 "$@" >"$log" 2>&1
qrc=$?
set -e

# QEMU returns 33 when init wrote 0x10 to isa-debug-exit.
if grep -q 'CPROC_BOOT: RESULT OK' "$log"; then
	rc=0
elif [ "$qrc" -eq 127 ] || [ "$qrc" -eq 126 ]; then
	rc=2
elif grep -q 'CPROC_BOOT:' "$log"; then
	rc=1
else
	rc=1
fi
echo "$rc" > "$rcfile"
echo "qemu rc=$qrc harness rc=$rc log=$log"
exit "$rc"
