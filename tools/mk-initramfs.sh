#!/bin/sh
# Build a minimal initramfs for the cproc-linux boot smoke test.
#
#   tools/mk-initramfs.sh [output.cpio]
#
# Uses glibc static binaries (the boot kernel has no dynamic loader) and
# the kernel's own usr/gen_init_cpio to create device nodes without root.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=${1:-$root/build/initramfs.cpio}
bld=$root/build/initramfs
linux=${LINUX_SRC:-$root/linux}
CC=${HOSTCC:-${HOST_CC:-${CC:-gcc}}}

if [ ! -f "$linux/usr/gen_init_cpio.c" ]; then
	echo "mk-initramfs: Linux source tree not found at $linux; set LINUX_SRC=/path/to/linux" >&2
	exit 2
fi

mkdir -p "$bld"

"$CC" -static -O2 -no-pie -fcf-protection=none -fno-stack-protector -o "$bld/init" "$root/tools/boot/init.c"
"$CC" -static -O2 -no-pie -fcf-protection=none -fno-stack-protector -o "$bld/hello" "$root/tools/boot/hello.c"

# Rebuild the generator unconditionally: the kernel tree is re-extracted by
# the verifier, and POSIX test has no -nt comparison.
"$CC" -O2 -o "$bld/gen_init_cpio" "$linux/usr/gen_init_cpio.c"

spec=$bld/initramfs.spec
cat > "$spec" <<EOF
dir /dev 755 0 0
nod /dev/console 600 0 0 c 5 1
nod /dev/ttyS0 600 0 0 c 4 64
nod /dev/null 666 0 0 c 1 3
nod /dev/zero 666 0 0 c 1 5
dir /proc 755 0 0
dir /sys 755 0 0
dir /tmp 1777 0 0
dir /bin 755 0 0
file /init $bld/init 755 0 0
file /bin/hello $bld/hello 755 0 0
EOF

"$bld/gen_init_cpio" "$spec" > "$out"
echo "initramfs: $out ($(wc -c < "$out") bytes)"
