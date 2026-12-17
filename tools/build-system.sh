#!/bin/sh
# Assemble a bootable initramfs from the cproc-built BusyBox + musl userland.
#
#   tools/build-system.sh [output.cpio]
#
# Layout:
#   build/system/rootfs/      staged root filesystem
#   build/system/initramfs.cpio
#
# The initramfs contains BusyBox (statically linked against the cproc-built
# musl), applet symlinks, and a /init script.  The script boots in test mode
# by default: it runs a set of BusyBox applets and prints CPROC_SYSTEM lines,
# ending with "CPROC_SYSTEM: RESULT OK".  Add cproc.mode=interactive to the
# kernel command line to get an interactive /bin/sh instead.
#
# Prerequisites:
#   ./tools/build-musl.sh      -> build/musl
#   ./tools/build-busybox.sh   -> build/busybox/{busybox,root}
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/build
BB=$BUILD/busybox
OUT=${1:-$BUILD/system/initramfs.cpio}
ROOTFS=$BUILD/system/rootfs

[ -x "$BB/busybox" ] || {
	echo "build-system: missing $BB/busybox (run tools/build-busybox.sh)" >&2
	exit 2
}
[ -d "$BB/root" ] || {
	echo "build-system: missing $BB/root (run tools/build-busybox.sh)" >&2
	exit 2
}

rm -rf "$ROOTFS"
mkdir -p "$ROOTFS/bin" "$ROOTFS/sbin" "$ROOTFS/usr/bin" "$ROOTFS/usr/sbin"
cp -a "$BB/root/." "$ROOTFS/"
mkdir -p "$ROOTFS/proc" "$ROOTFS/sys" "$ROOTFS/dev" "$ROOTFS/tmp" "$ROOTFS/etc"

# cproc-built helper: deterministic QEMU exit after the userland test.
[ -x "$ROOT/tools/musl-cc" ] && [ -f "$BUILD/musl/lib/libc.a" ] || {
	echo "build-system: missing tools/musl-cc or build/musl (run tools/build-musl.sh)" >&2
	exit 2
}
"$ROOT/tools/musl-cc" -O2 -s -o "$ROOTFS/sbin/cproc-exit" "$ROOT/tools/system/exitqemu.c"
chmod 755 "$ROOTFS/sbin/cproc-exit"
chmod 1777 "$ROOTFS/tmp"

cat > "$ROOTFS/init" <<'INIT'
#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
export HOME=/root
export TERM=vt100

fail() {
	echo "CPROC_SYSTEM: FAIL: $*"
	exec poweroff -f
}

mount -t proc proc /proc || echo "CPROC_SYSTEM: warn: mount /proc failed"
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true

echo "CPROC_SYSTEM: init start pid=$$"
echo "CPROC_SYSTEM: busybox $(busybox | head -n 1)"
uname -a || fail "uname"
if test -r /proc/version; then
	echo "CPROC_SYSTEM: proc_version $(cat /proc/version)"
else
	fail "read /proc/version"
fi
hostname cproc-linux 2>/dev/null || true
echo "CPROC_SYSTEM: hostname $(hostname 2>/dev/null || echo unknown)"

if grep -q 'cproc.mode=interactive' /proc/cmdline 2>/dev/null; then
	echo
	echo "Cproc-Linux: BusyBox shell (cproc kernel + cproc musl + cproc BusyBox)"
	echo
	exec sh
fi

# Test mode: exercise the userland, then report success.
mkdir -p /tmp/cproc
echo "hello from busybox" > /tmp/cproc/hello || fail "write /tmp/cproc/hello"
test "$(cat /tmp/cproc/hello)" = "hello from busybox" || fail "read back"
echo "alpha beta gamma" | tr ' ' '\n' | grep -q beta || fail "pipe tr|grep"
printf '%s\n' one two three | sed -n '2p' | grep -qx two || fail "pipe sed"
test "$(echo abcdef | cut -c2-4)" = "bcd" || fail "cut"
ls -l /bin/sh /bin/busybox >/dev/null 2>&1 || fail "ls symlinks"
chmod 600 /tmp/cproc/hello || fail "chmod"
ls -l /tmp/cproc/hello | grep -q '^-rw-------' || fail "chmod mode"
test -x /bin/busybox || fail "test -x"
test "$(echo $((6*7)))" = "42" || fail "shell arithmetic"
ps >/dev/null 2>&1 || fail "ps"
free >/dev/null 2>&1 || fail "free"
echo "CPROC_SYSTEM: applets ok"
echo "CPROC_SYSTEM: RESULT OK"
sync 2>/dev/null || true
exec cproc-exit
INIT
chmod 755 "$ROOTFS/init"

mkdir -p "$(dirname "$OUT")"
# Reproducible newc archive: sorted paths and cpio's --reproducible mode
# (uid/gid 0, zero mtimes), so repeated builds from the same staged tree
# are byte-identical.
(cd "$ROOTFS" && find . -print | LC_ALL=C sort | \
	cpio --quiet -o -H newc --reproducible) > "$OUT"

echo "build-system: rootfs $ROOTFS"
echo "build-system: initramfs $OUT ($(wc -c < "$OUT") bytes)"
