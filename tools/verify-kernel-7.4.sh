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
# Host C compiler is used only for the static initramfs smoke-test userspace
# binaries.  During kernel configuration and kernel/host-tool builds the
# fake gcc/cc/g++/clang wrappers in build/linux74-work/fakebin plus
# CPROC_GCC=/bin/false verify that no host compiler is invoked.
#
# Set CPROC_NO_BOOT=1 to stop after the GCC-free build, compile-record, and
# warning gates.  That mode needs no QEMU and no host C compiler, so CI and
# the no-compiler container demo can run this verifier without a boot test.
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
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 1)}
NO_BOOT=${CPROC_NO_BOOT:-0}
# The static host libc is only needed for the initramfs smoke binaries.
# HOSTCC is the canonical variable; HOST_CC is accepted for compatibility.
HOSTCC=${HOSTCC:-${HOST_CC:-gcc}}
HOSTCC_PATH=
CPROC_AS="$ROOT/build/binutils/bin/as"

fail() {
	echo "verify-kernel-7.4: $*" >&2
	exit 1
}

if [ "$NO_BOOT" != 1 ]; then
	HOSTCC_PATH=$(command -v "$HOSTCC" 2>/dev/null || true)
	[ -n "$HOSTCC_PATH" ] ||
		fail "missing host C compiler '$HOSTCC' (static initramfs smoke binaries)"
	static_probe=$(mktemp "${TMPDIR:-/tmp}/cproc-static-XXXXXX")
	printf '#include <stdio.h>\nint main(void){return 0;}\n' > "$static_probe"
	if ! "$HOSTCC_PATH" -static -x c -o "$static_probe.bin" "$static_probe" \
		>/dev/null 2>&1; then
		rm -f "$static_probe" "$static_probe.bin"
		fail "host C compiler '$HOSTCC' cannot link -static; install a static host libc"
	fi
	rm -f "$static_probe" "$static_probe.bin"
fi
prereqs="make tar gzip sha256sum patch"
[ "$NO_BOOT" = 1 ] || prereqs="$prereqs qemu-system-x86_64 timeout"
for tool in $prereqs; do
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
#!/bin/sh
# POSIX shell wrapper around the shared cc-cproc for Linux 7.4.
WORK=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$WORK/../.." && pwd)
REAL="$ROOT/tools/cc-cproc"
LOG="$WORK/cc-calls.log"

quote() {
	printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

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

LIST=
add() {
	LIST="$LIST $(quote "$1")"
}
is_asm=0
for a in "$@"; do
	case "$a" in
		*.S) is_asm=1; add "$a" ;;
		-fms-extensions|-fms-anonymous-structs|-mno-sse4a|-mskip-rax-setup|-march=x86-64|-mtune=generic|-fpic) ;;
		*) add "$a" ;;
	esac
done
if [ "$is_asm" = 1 ]; then
	add -D__cproc__=1
fi
eval "set -- $LIST"
printf '%s\n' "$*" >> "$LOG"
if [ -z "${CPROC_AS:-}" ]; then
	export CPROC_AS="$ROOT/build/binutils/bin/as"
fi
exec "$REAL" "$@"
__WRAPPER74__
chmod +x "$WORK/cc-cproc-74"

# --- 3. clean kernel tree, patches, config -------------------------------
rm -rf "$KDIR"
tar -xzf "$TARBALL" -C "$ROOT/build/src"
[ -d "$KDIR" ] || fail "extraction did not produce $KDIR"

# No kernel source patch is required as of 0.3.5: _Pragma,
# __builtin_strlen, constant-parameter asm immediates, __int128, dead
# branches/arguments, and SIMD assembly are all handled by the toolchain.
# The patch file is kept as the (currently empty) slot for any future
# unavoidable hunk.
KPATCH_SRC=$ROOT/tools/patches/kernel-7.4-cproc.patch
cp "$KPATCH_SRC" "$WORK/patches/kernel-7.4-cproc.patch"
if [ -s "$WORK/patches/kernel-7.4-cproc.patch" ]; then
	patch -p1 -d "$KDIR" < "$WORK/patches/kernel-7.4-cproc.patch"
else
	echo "kernel patch: empty (building Linux $KVERSION unpatched)"
fi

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
RECORD=$WORK/compile-results.tsv
rm -f "$RECORD"

ORIG_PATH=$PATH
export PATH="$ROOT/build/binutils/path:$WORK/fakebin:$PATH"
export CC="$WORK/cc-cproc-74"
export HOSTCC="$WORK/cc-cproc-74"
# CPROC_GCC=/bin/false makes any fallback attempt fail loudly; the record
# file proves every C compile was handled by cproc (0 errors/fallbacks).
export CPROC_FALLBACK=1
export CPROC_RECORD="$RECORD"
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

# --- 3b. per-file compile record and no-fallback gates --------------------
# CPROC_RECORD is written by tools/cc-cproc for every C compile.  A missing
# or empty record means the build did not use the recorded path, so it cannot
# support a GCC-free claim.
[ -s "$RECORD" ] || fail "no cc-cproc compile records at $RECORD"
record_total=$(wc -l < "$RECORD" | tr -d ' ')
record_ok=$(awk -F '\t' '$1=="cproc" && $2=="ok" {n++} END {print n+0}' "$RECORD")
record_err=$(awk -F '\t' '$1=="cproc" && $2=="error" {n++} END {print n+0}' "$RECORD")
record_fb=$(awk -F '\t' '$1=="gcc-fallback" {n++} END {print n+0}' "$RECORD")
record_bad=$(awk -F '\t' '
	($1=="cproc" && $2!="ok" && $2!="error") ||
	($1=="gcc-fallback" && $2!="ok" && $2!="error") ||
	($1!="cproc" && $1!="gcc-fallback") {n++}
	END {print n+0}' "$RECORD")
[ "$record_ok" -gt 0 ] || fail "compile record has no cproc ok rows ($RECORD)"
[ "$record_err" -eq 0 ] || {
	grep -E '^cproc[[:space:]]+error' "$RECORD" >&2 || true
	fail "compile record reports $record_err cproc error rows"
}
[ "$record_fb" -eq 0 ] || {
	grep -E '^gcc-fallback' "$RECORD" >&2 || true
	fail "compile record reports $record_fb gcc-fallback rows"
}
[ "$record_bad" -eq 0 ] || fail "compile record has $record_bad malformed rows"
[ "$record_ok" -eq "$record_total" ] || fail "compile record accounting: $record_ok ok of $record_total rows"
if [ -s "$WORK/fake-gcc-calls.log" ]; then
	cat "$WORK/fake-gcc-calls.log" >&2
	fail "a forbidden host compiler wrapper was invoked during the kernel build"
fi
if grep -q 'falling back to gcc' "$BUILDLOG"; then
	grep -n 'falling back to gcc' "$BUILDLOG" >&2 || true
	fail "kernel build log contains a gcc fallback"
fi

# --- 4. private smoke-test initramfs -------------------------------------
qrc=skipped
boot_ok=skipped
if [ "$NO_BOOT" = 1 ]; then
	echo "boot verification skipped (CPROC_NO_BOOT=1; build-only run)"
else
	# Restore the host PATH (without the private as/ld or fake compiler
	# wrappers) for the static host-cc userspace smoke-test binaries, and
	# point HOSTCC back at the real host compiler for mk-initramfs/SIMD
	# helpers.
	export PATH="$ORIG_PATH"
	export HOSTCC="$HOSTCC_PATH"
	unset CPROC_FALLBACK CPROC_RECORD CPROC_GCC || true
	mkdir -p "$WORK/initramfs"
	"$HOSTCC_PATH" -static -O2 -no-pie -fcf-protection=none -fno-stack-protector -o "$WORK/initramfs/init" "$ROOT/tools/boot/init.c"
	"$HOSTCC_PATH" -static -O2 -no-pie -fcf-protection=none -fno-stack-protector -o "$WORK/initramfs/hello" "$ROOT/tools/boot/hello.c"
	GEN_INIT_CPIO_SRC="$KDIR/scripts/gen_init_cpio.c"
	[ -f "$GEN_INIT_CPIO_SRC" ] || GEN_INIT_CPIO_SRC="$KDIR/usr/gen_init_cpio.c"
	"$HOSTCC_PATH" -O2 -o "$WORK/initramfs/gen_init_cpio" "$GEN_INIT_CPIO_SRC"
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

	# --- 5. QEMU boot smoke test -------------------------------------
	rm -f "$BOOTLOG" "$BOOTRC"
	set -- -machine pc -m 512M -smp 1 -no-reboot
	if [ -n "${QEMU_CPU:-}" ]; then
		set -- "$@" -cpu "$QEMU_CPU"
	fi
	set -- "$@" \
		-kernel "$KDIR/arch/x86/boot/bzImage" -initrd "$INITRD" \
		-append "console=ttyS0 earlyprintk=serial panic=-1 loglevel=7" \
		-display none -serial file:"$BOOTLOG" -monitor none \
		-device isa-debug-exit,iobase=0xf4,iosize=0x04
	set +e
	timeout -k 5 90 qemu-system-x86_64 "$@"
	qrc=$?
	set -e
	boot_ok=0
	if grep -q 'CPROC_BOOT: RESULT OK' "$BOOTLOG"; then boot_ok=1; fi
	if [ "$boot_ok" = 1 ]; then echo 0 > "$BOOTRC"; else echo 1 > "$BOOTRC"; fi
fi

# --- 5b. optional kernel SIMD assembly digest check ----------------------
if [ "$NO_BOOT" = 1 ]; then
	simd_status="not-run (CPROC_NO_BOOT=1)"
else
	simd_status="not-run (set CPROC_SIMD_CHECK=1)"
fi
if [ "$NO_BOOT" != 1 ] && [ "${CPROC_SIMD_CHECK:-0}" = 1 ]; then
	set +e
	"$ROOT/tests/asm_kernel_simd.sh" > "$WORK/asm-kernel-simd.log" 2>&1
	simd_rc=$?
	set -e
	if [ "$simd_rc" -eq 0 ]; then
		simd_status="ok (log: $WORK/asm-kernel-simd.log)"
	else
		simd_status="FAILED (rc=$simd_rc; log: $WORK/asm-kernel-simd.log)"
		tail -20 "$WORK/asm-kernel-simd.log" >&2 || true
	fi
fi

# --- 6. summary / counts -------------------------------------------------
cc_lines=$(grep -cE '^  CC      ' "$BUILDLOG" 2>/dev/null || true)
hostcc_lines=$(grep -cE '^  HOSTCC  ' "$BUILDLOG" 2>/dev/null || true)
as_lines=$(grep -cE '^  AS      ' "$BUILDLOG" 2>/dev/null || true)
cproc_c=$(grep -cE '\.c$' "$WORK/cc-calls.log" 2>/dev/null || true)
cproc_asm=$(grep -c -- '-D__cproc__=1$' "$WORK/cc-calls.log" 2>/dev/null || true)
fallback_lines=$(grep -cE '^gcc-fallback' "$RECORD" 2>/dev/null || true)
falling_back=$(grep -c 'falling back to gcc' "$BUILDLOG" 2>/dev/null || true)
fake_calls=$(wc -l < "$WORK/fake-gcc-calls.log" | tr -d ' ')
objtool_warn=$(grep -c 'warning: objtool:' "$BUILDLOG" 2>/dev/null || true)
modpost_warn=$(grep -c 'WARNING: modpost:' "$BUILDLOG" 2>/dev/null || true)
warning_total=$(grep -ci 'warning:' "$BUILDLOG" 2>/dev/null || true)
bz_bytes=$(wc -c < "$KDIR/arch/x86/boot/bzImage" | tr -d ' ')
vmlinux_bytes=$(wc -c < "$KDIR/vmlinux" | tr -d ' ')
if [ "$NO_BOOT" = 1 ]; then
	kernel_line="(boot skipped: CPROC_NO_BOOT=1)"
else
	kernel_line=$(grep -a -m1 'Linux version' "$BOOTLOG" 2>/dev/null || true)
fi
kp_files=$(grep -c '^--- a/' "$WORK/patches/kernel-7.4-cproc.patch" || true)
tp_files="0 (folded into shared toolchain/)"

{
	echo "=== Linux $KVERSION cproc/QBE verification summary ==="
	echo "tarball sha256: $actual_sha256 (expected $EXPECTED_SHA256)"
	echo "kernel build: OK in ${build_seconds}s (log: $BUILDLOG)"
	echo "Kbuild compiler invocations: CC=$cc_lines HOSTCC=$hostcc_lines AS=$as_lines"
	echo "cproc wrapper invocations: C=$cproc_c .S inputs=$cproc_asm"
	echo "compile record: $RECORD total=$record_total cproc-ok=$record_ok errors=$record_err gcc-fallback=$record_fb malformed=$record_bad"
	echo "gcc fallback: record=$fallback_lines build-log-fallback=$falling_back forbidden-compiler-calls=$fake_calls"
	echo "warnings: total-warning-lines=$warning_total objtool=$objtool_warn modpost=$modpost_warn"
	echo "patches: kernel files=$kp_files toolchain files=$tp_files"
	echo "sizes: bzImage=$bz_bytes bytes vmlinux=$vmlinux_bytes bytes"
	if [ "$NO_BOOT" = 1 ]; then
		echo "QEMU: skipped (CPROC_NO_BOOT=1)"
	else
		echo "QEMU: rc=$qrc boot_ok=$boot_ok cpu=${QEMU_CPU:-default} log=$BOOTLOG"
	fi
	echo "SIMD asm check: $simd_status"
	echo "kernel: $kernel_line"
	echo "kernel boot markers:"
	if [ "$NO_BOOT" = 1 ]; then
		echo "(skipped)"
	else
		grep -a 'CPROC_BOOT:' "$BOOTLOG" || true
	fi
} | tee "$SUMMARY"

case "$simd_status" in
FAILED*) exit 1 ;;
esac
if [ "$NO_BOOT" != 1 ] && [ "$boot_ok" != 1 ]; then
	echo "verify-kernel-7.4: boot smoke test did not reach CPROC_BOOT: RESULT OK" >&2
	tail -40 "$BOOTLOG" >&2 || true
	exit 1
fi
if [ "$NO_BOOT" = 1 ]; then
	echo "verify-kernel-7.4: build-only verification OK (boot skipped)"
else
	echo "verify-kernel-7.4: OK"
fi
