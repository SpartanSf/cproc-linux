#!/bin/sh
# Reproduce the GNU-free Linux 7.4-rc7 kernel build + QEMU smoke boot
# using the shared Cproc-Linux toolchain (build/bin/cpp, build/bin/cproc,
# build/bin/cproc-qbe, build/bin/qbe, build/binutils/bin/*) built by
# tools/build-toolchain.sh and tools/build-binutils.sh.
#
# The cproc/QBE/cpp/binutils fixes needed for Linux 7.4 live in the shared
# toolchain sources under toolchain/ (the historical patch set is archived
# at tools/patches/folded/toolchain-7.4-cproc.patch).  This script keeps
# only the kernel-side compatibility patch (embedded below) and the
# small GCC-dialect wrapper for Linux 7.4's version probe/flags.  The
# kernel tree, logs, initramfs and QEMU boot log live under build/.
#
# Host gcc is used only for the static initramfs smoke-test userspace
# binaries.  During kernel configuration and kernel/host-tool builds the
# fake gcc/cc/g++/clang wrappers in build/linux74-work/fakebin plus
# CPROC_GCC=/bin/false verify that no host compiler is invoked.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
KVERSION=7.4-rc7
WORK=$ROOT/build/linux74-work
KDIR=$ROOT/build/src/linux-$KVERSION
TARBALL=$ROOT/build/src/linux-$KVERSION.tar.gz
URL=https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/snapshot/linux-$KVERSION.tar.gz
EXPECTED_SHA256=cd2dcf0b09e287d82d400897db820882f87e7a3b4824d8ea58513e0d41a0f0e4
BUILDLOG=$WORK/build-final.log
BOOTLOG=$ROOT/build/boot-7.4-rc7.log
BOOTRC=$ROOT/build/boot-7.4-rc7.rc
INITRD=$WORK/initramfs/initramfs.cpio
SUMMARY=$WORK/verify-kernel-7.4-summary.txt
JOBS=$(nproc 2>/dev/null || echo 1)
HOST_CC=${HOST_CC:-gcc}
HOST_CC_PATH=$(command -v "$HOST_CC" 2>/dev/null || true)
CPROC_AS="$ROOT/build/binutils/bin/as"

fail() {
	echo "verify-kernel-7.4: $*" >&2
	exit 1
}

[ -n "$HOST_CC_PATH" ] || fail "missing host C compiler ($HOST_CC) for initramfs smoke binaries"
for tool in make tar gzip sha256sum patch qemu-system-x86_64 timeout; do
	command -v "$tool" >/dev/null 2>&1 || fail "missing required tool: $tool"
done
for f in tools/cc-cproc build/bin/cpp build/bin/cproc build/bin/cproc-qbe \
	build/bin/qbe build/binutils/bin/as build/binutils/bin/ld \
	build/binutils/bin/ar build/binutils/bin/nm build/binutils/bin/objcopy \
	build/binutils/bin/readelf tools/boot/init.c tools/boot/hello.c \
	configs/boot-cproc.config; do
	[ -e "$ROOT/$f" ] || fail "missing required build artifact/source: $f (build the shared toolchain first: tools/build-toolchain.sh && tools/build-binutils.sh)"
done

mkdir -p "$ROOT/build/src" "$WORK/patches"

# --- 1. download + verify the 7.4-rc7 tarball ----------------------------
if [ ! -f "$TARBALL" ]; then
	echo "downloading $URL"
	if command -v curl >/dev/null 2>&1; then
		curl -fL --retry 3 -o "$TARBALL.part" "$URL"
	elif command -v wget >/dev/null 2>&1; then
		wget -O "$TARBALL.part" "$URL"
	else
		fail "neither curl nor wget available to download $URL"
	fi
	mv "$TARBALL.part" "$TARBALL"
else
	echo "using existing tarball $TARBALL"
fi
actual_sha256=$(sha256sum "$TARBALL" | awk '{print $1}')
echo "linux-$KVERSION.tar.gz sha256: $actual_sha256"
[ "$actual_sha256" = "$EXPECTED_SHA256" ] ||
	fail "sha256 mismatch (expected $EXPECTED_SHA256)"
echo "sha256 check: OK"

# --- 2. GCC-dialect wrapper around the shared cc-cproc -----------------
# Linux 7.4 requires GCC >= 8.1 (scripts/cc-version.sh probe); cproc
# presents itself as GCC 5.1.0, so the probe is spoofed here.  The wrapper
# also drops flags cproc rejects, defines __cproc__ for assembly files,
# logs invocations, and uses the shared replacement as.
cat > "$WORK/cc-cproc-74" <<'__WRAPPER74__'
#!/bin/bash
WORK=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$WORK/../.." && pwd)
REAL="$ROOT/tools/cc-cproc"
LOG="$WORK/cc-calls.log"

if [ "$#" -eq 5 ] && [ "$1" = "-E" ] && [ "$2" = "-P" ] && \
   [ "$3" = "-x" ] && [ "$4" = "c" ] && [ "$5" = "-" ]; then
	tmp=$(mktemp "${TMPDIR:-/tmp}/cc74probe.XXXXXX") || exit 2
	cat > "$tmp"
	if grep -q '__clang_major__' "$tmp" 2>/dev/null; then
		rm -f "$tmp"
		printf 'GCC\t8\t1\t0\n'
		exit 0
	fi
	rc=0
	"$REAL" "$@" < "$tmp" || rc=$?
	rm -f "$tmp"
	exit "$rc"
fi

args=()
is_asm=0
for a in "$@"; do
	case "$a" in
		*.S) is_asm=1; args+=("$a") ;;
		-fms-extensions|-fms-anonymous-structs|-mno-sse4a|-mskip-rax-setup|-march=x86-64|-mtune=generic|-fpic) ;;
		*) args+=("$a") ;;
	esac
done
if [ "$is_asm" = 1 ]; then
	args+=("-D__cproc__=1")
fi
printf '%s\n' "${args[*]}" >> "$LOG"
if [ -z "${CPROC_AS:-}" ]; then
	export CPROC_AS="$ROOT/build/binutils/bin/as"
fi
exec "$REAL" "${args[@]}"
__WRAPPER74__
chmod +x "$WORK/cc-cproc-74"

# --- 3. clean kernel tree, patches, config -------------------------------
rm -rf "$KDIR"
tar -xzf "$TARBALL" -C "$ROOT/build/src"
[ -d "$KDIR" ] || fail "extraction did not produce $KDIR"

# The kernel compatibility patch lives in
# tools/patches/kernel-7.4-cproc.patch (copied here so the summary can count
# its files).  Retired hunks that this toolchain no longer needs:
#   * _Pragma is handled by the cpp (include/linux/unroll.h,
#     include/linux/compiler-gcc.h);
#   * __builtin_strlen folds string literals (include/linux/moduleparam.h);
#   * asm "i" operands fold constant-initialised locals
#     (arch/x86/include/asm/bug.h);
#   * unused attributes/clobbers: __attribute__((optimize())) is accepted and
#     ignored (lib/zstd/common/compiler.h);
#   * QBE elides dead call arguments, so vmlinux.lds.S needs no unconditional
#     section symbols and objtool needs no .Lloc_* workaround;
#   * the replacement assembler encodes the x86 SIMD crypto primitives, so
#     lib/crypto/{sha256.c,blake2s.c,Makefile} use their SHA-256/BLAKE2s asm.
# What remains: no __int128 (types.h) and asm "i" operands taken from function
# parameters, which needs call-site constant propagation into the body
# (cpufeature.h, asm.h, nospec-branch.h; see toolchain/cproc/doc/inline.md).
# Post-inline dead code is handled by QBE now, so seqlock.h and
# fpu/regset.c no longer need a hunk.
cp "$ROOT/tools/patches/kernel-7.4-cproc.patch" "$WORK/patches/kernel-7.4-cproc.patch"
patch -p1 -d "$KDIR" < "$WORK/patches/kernel-7.4-cproc.patch"

# Forbidden compiler wrappers and build environment for the kernel build.
mkdir -p "$WORK/fakebin"
cat > "$WORK/fakebin/gcc" <<EOF
#!/bin/sh
echo "FAKE gcc CALLED: \$*" >> "$WORK/fake-gcc-calls.log"
exit 127
EOF
for bad in cc g++ clang; do
	ln -sf gcc "$WORK/fakebin/$bad"
done
chmod +x "$WORK/fakebin/gcc"
: > "$WORK/fake-gcc-calls.log"
: > "$WORK/cc-calls.log"
rm -f "$WORK/compile-results.tsv"

ORIG_PATH=$PATH
export PATH="$ROOT/build/binutils/path:$WORK/fakebin:$PATH"
export CC="$WORK/cc-cproc-74"
export HOSTCC="$WORK/cc-cproc-74"
export CPROC_FALLBACK=
export CPROC_GCC=/bin/false
export CPROC_AS
export HOSTCFLAGS="-D__GNUC__=4 -D__GNUC_MINOR__=2 -D__GNUC_PATCHLEVEL__=0"
kmake() {
	make -C "$KDIR" ARCH=x86_64 \
		CC="$CC" HOSTCC="$HOSTCC" HOSTCFLAGS="$HOSTCFLAGS" \
		LD="$ROOT/build/binutils/bin/ld" \
		OBJCOPY="$ROOT/build/binutils/bin/objcopy" \
		AR="$ROOT/build/binutils/bin/ar" \
		NM="$ROOT/build/binutils/bin/nm" \
		READELF="$ROOT/build/binutils/bin/readelf" "$@"
}

kmake mrproper > "$WORK/mrproper.log" 2>&1 || fail "mrproper failed (see $WORK/mrproper.log)"
cp "$ROOT/configs/boot-cproc.config" "$KDIR/.config"
kmake olddefconfig > "$WORK/olddefconfig-1.log" 2>&1 || fail "olddefconfig failed"
"$KDIR/scripts/config" --file "$KDIR/.config" --disable CRC_OPTIMIZATIONS
kmake olddefconfig > "$WORK/olddefconfig-2.log" 2>&1 || fail "second olddefconfig failed"
cp "$KDIR/.config" "$WORK/linux-7.4.config"

build_start=$(date +%s)
if ! kmake -j"$JOBS" bzImage > "$BUILDLOG" 2>&1; then
	echo "verify-kernel-7.4: kernel build failed; tail of $BUILDLOG:" >&2
	tail -40 "$BUILDLOG" >&2
	exit 1
fi
build_seconds=$(( $(date +%s) - build_start ))
[ -f "$KDIR/arch/x86/boot/bzImage" ] || fail "bzImage not produced"
[ -f "$KDIR/vmlinux" ] || fail "vmlinux not produced"

# --- 4. private smoke-test initramfs -------------------------------------
# Restore the host PATH (without the private as/ld or fake compiler wrappers)
# for the host-gcc userspace smoke-test binaries.
export PATH="$ORIG_PATH"
mkdir -p "$WORK/initramfs"
"$HOST_CC_PATH" -static -O2 -no-pie -o "$WORK/initramfs/init" "$ROOT/tools/boot/init.c"
"$HOST_CC_PATH" -static -O2 -no-pie -o "$WORK/initramfs/hello" "$ROOT/tools/boot/hello.c"
GEN_INIT_CPIO_SRC="$KDIR/scripts/gen_init_cpio.c"
[ -f "$GEN_INIT_CPIO_SRC" ] || GEN_INIT_CPIO_SRC="$KDIR/usr/gen_init_cpio.c"
"$HOST_CC_PATH" -O2 -o "$WORK/initramfs/gen_init_cpio" "$GEN_INIT_CPIO_SRC"
cat > "$WORK/initramfs/spec" <<EOF
dir /dev 755 0 0
nod /dev/console 600 0 0 c 5 1
nod /dev/ttyS0 600 0 0 c 4 64
nod /dev/null 666 0 0 c 1 3
nod /dev/zero 666 0 0 c 1 5
dir /proc 755 0 0
dir /sys 755 0 0
dir /tmp 1777 0 0
dir /bin 755 0 0
file /init $WORK/initramfs/init 755 0 0
file /bin/hello $WORK/initramfs/hello 755 0 0
EOF
"$WORK/initramfs/gen_init_cpio" "$WORK/initramfs/spec" > "$INITRD"

# --- 5. QEMU boot smoke test ---------------------------------------------
rm -f "$BOOTLOG" "$BOOTRC"
set +e
timeout -k 5 90 qemu-system-x86_64 \
	-machine pc -m 512M -smp 1 -no-reboot \
	-kernel "$KDIR/arch/x86/boot/bzImage" -initrd "$INITRD" \
	-append "console=ttyS0 earlyprintk=serial panic=-1 loglevel=7" \
	-display none -serial file:"$BOOTLOG" -monitor none \
	-device isa-debug-exit,iobase=0xf4,iosize=0x04
qrc=$?
set -e
boot_ok=0
if grep -q 'CPROC_BOOT: RESULT OK' "$BOOTLOG"; then boot_ok=1; fi
if [ "$boot_ok" = 1 ]; then echo 0 > "$BOOTRC"; else echo 1 > "$BOOTRC"; fi

# --- 6. summary / counts -------------------------------------------------
cc_lines=$(grep -cE '^  CC      ' "$BUILDLOG" 2>/dev/null || true)
hostcc_lines=$(grep -cE '^  HOSTCC  ' "$BUILDLOG" 2>/dev/null || true)
as_lines=$(grep -cE '^  AS      ' "$BUILDLOG" 2>/dev/null || true)
cproc_c=$(grep -cE '\.c$' "$WORK/cc-calls.log" 2>/dev/null || true)
cproc_asm=$(grep -c -- '-D__cproc__=1$' "$WORK/cc-calls.log" 2>/dev/null || true)
fallback_lines=$(grep -cE '^gcc-fallback' "$WORK/compile-results.tsv" 2>/dev/null || true)
[ -f "$WORK/compile-results.tsv" ] || fallback_lines=0
falling_back=$(grep -c 'falling back to gcc' "$BUILDLOG" 2>/dev/null || true)
fake_calls=$(wc -l < "$WORK/fake-gcc-calls.log" | tr -d ' ')
objtool_warn=$(grep -c 'warning: objtool:' "$BUILDLOG" 2>/dev/null || true)
modpost_warn=$(grep -c 'WARNING: modpost:' "$BUILDLOG" 2>/dev/null || true)
warning_total=$(grep -ci 'warning:' "$BUILDLOG" 2>/dev/null || true)
bz_bytes=$(wc -c < "$KDIR/arch/x86/boot/bzImage" | tr -d ' ')
vmlinux_bytes=$(wc -c < "$KDIR/vmlinux" | tr -d ' ')
kernel_line=$(grep -a -m1 'Linux version' "$BOOTLOG" 2>/dev/null || true)
kp_files=$(grep -c '^--- a/' "$WORK/patches/kernel-7.4-cproc.patch" || true)
tp_files="0 (folded into shared toolchain/)"

{
	echo "=== Linux $KVERSION cproc/QBE verification summary ==="
	echo "tarball sha256: $actual_sha256 (expected $EXPECTED_SHA256)"
	echo "kernel build: OK in ${build_seconds}s (log: $BUILDLOG)"
	echo "Kbuild compiler invocations: CC=$cc_lines HOSTCC=$hostcc_lines AS=$as_lines"
	echo "cproc wrapper invocations: C=$cproc_c asm.preproc=$cproc_asm"
	echo "gcc fallback: compile-results=$fallback_lines build-log-fallback=$falling_back forbidden-compiler-calls=$fake_calls"
	echo "warnings: total-warning-lines=$warning_total objtool=$objtool_warn modpost=$modpost_warn"
	echo "patches: kernel files=$kp_files toolchain files=$tp_files"
	echo "sizes: bzImage=$bz_bytes bytes vmlinux=$vmlinux_bytes bytes"
	echo "QEMU: rc=$qrc boot_ok=$boot_ok log=$BOOTLOG"
	echo "kernel: $kernel_line"
	echo "kernel boot markers:"
	grep -a 'CPROC_BOOT:' "$BOOTLOG" || true
} | tee "$SUMMARY"

if [ "$boot_ok" != 1 ]; then
	echo "verify-kernel-7.4: boot smoke test did not reach CPROC_BOOT: RESULT OK" >&2
	tail -40 "$BOOTLOG" >&2 || true
	exit 1
fi
echo "verify-kernel-7.4: OK"
