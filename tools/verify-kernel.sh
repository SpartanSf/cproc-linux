#!/bin/sh
# Reproduce the GCC-free Linux 6.12.122 kernel build + QEMU smoke boot.
#
# From a clean state (the extracted tree is recreated from the pinned
# tarball) this script:
#   1. downloads linux-6.12.122.tar.xz if absent into build/src and checks
#      its sha256 against the kernel.org hash,
#   2. extracts a fresh tree, runs mrproper, and installs
#      configs/boot-cproc.config,
#   3. optionally applies a kernel compatibility patch (currently empty),
#   4. builds olddefconfig + bzImage through tools/build-kernel.sh with
#      failing gcc/cc/g++/clang PATH wrappers and CPROC_GCC=/bin/false,
#      recording every cc-cproc compile result,
#   5. builds the smoke-test initramfs and boots the kernel in QEMU,
#   6. exits 0 only when the serial log contains CPROC_BOOT: RESULT OK.
#
# Set CPROC_NO_BOOT=1 to stop after the GCC-free build and compile-record
# gates.  That mode needs no QEMU and no host C compiler (only the static
# initramfs smoke binaries need the latter), so CI and the no-compiler
# container demo can run the exact same verifier.
#
# Host gcc is used only by tools/mk-initramfs.sh to link the static
# userspace smoke-test binaries, never during the kernel build itself.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
KVERSION=6.12.122
KDIR=$ROOT/build/src/linux-$KVERSION
TARBALL=$ROOT/build/src/linux-$KVERSION.tar.xz
URL=https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$KVERSION.tar.xz
# From https://cdn.kernel.org/pub/linux/kernel/v6.x/sha256sums.asc
EXPECTED_SHA256=9996dbb27157f37ead16b49d64fef540a5a49e87165aeb129dd088d1dfc18f3a
LOG=$ROOT/build/kernel-build.log
RECORD=$ROOT/build/kernel-compile-results.tsv
FORBIDDEN_DIR=$ROOT/build/no-host-gcc
FORBIDDEN_LOG=$ROOT/build/forbidden-compiler.log
SUMMARY=$ROOT/build/kernel-verify-summary.txt
NO_BOOT=${CPROC_NO_BOOT:-0}

fail() {
	echo "verify-kernel: $*" >&2
	exit 1
}

# Host C compiler for the static initramfs smoke binaries.  HOSTCC is the
# canonical variable; HOST_CC is accepted as an alias.  A build-only run
# (CPROC_NO_BOOT=1) never reaches the initramfs step.
if [ "$NO_BOOT" != 1 ]; then
	HOSTCC=${HOSTCC:-${HOST_CC:-gcc}}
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
	export HOSTCC
fi

# --- prerequisites -------------------------------------------------------
prereqs="make tar xz sha256sum patch"
[ "$NO_BOOT" = 1 ] || prereqs="$prereqs qemu-system-x86_64"
for tool in $prereqs; do
	command -v "$tool" >/dev/null 2>&1 || fail "missing required tool: $tool"
done
for f in tools/cc-cproc build/bin/cpp build/bin/cproc build/bin/cproc-qbe \
	build/bin/qbe build/binutils/bin/as build/binutils/bin/ld \
	build/binutils/bin/ar build/binutils/bin/nm build/binutils/bin/objcopy \
	build/binutils/bin/readelf configs/boot-cproc.config; do
	[ -e "$ROOT/$f" ] || fail "missing required build artifact: $f (build the toolchain first)"
done

mkdir -p "$ROOT/build/src"

# --- 1. download + sha256 ------------------------------------------------
if [ ! -f "$TARBALL" ]; then
	echo "downloading $URL"
	if command -v curl >/dev/null 2>&1; then
		curl -fL --retry 3 -o "$TARBALL.part" "$URL"
	elif command -v wget >/dev/null 2>&1; then
		wget -O "$TARBALL.part" "$URL"
	else
		fail "neither curl nor wget available"
	fi
	mv "$TARBALL.part" "$TARBALL"
else
	echo "using existing tarball $TARBALL"
fi

actual_sha256=$(sha256sum "$TARBALL" | awk '{print $1}')
echo "linux-$KVERSION.tar.xz sha256: $actual_sha256"
[ "$actual_sha256" = "$EXPECTED_SHA256" ] ||
	fail "sha256 mismatch (expected $EXPECTED_SHA256)"
echo "sha256 check: OK"

# --- 2. clean extract, mrproper, config ----------------------------------
rm -rf "$KDIR"
tar -xJf "$TARBALL" -C "$ROOT/build/src"
[ -d "$KDIR" ] || fail "extraction did not produce $KDIR"
make -C "$KDIR" ARCH=x86_64 mrproper > "$ROOT/build/kernel-mrproper.log" 2>&1 ||
	fail "mrproper failed (see build/kernel-mrproper.log)"
cp "$ROOT/configs/boot-cproc.config" "$KDIR/.config"

# --- optional kernel compatibility patch --------------------------------
# The historical cproc workarounds are retired: no kernel source changes
# are needed.  tools/patches/kernel-6.12-cproc.patch is kept as the
# (currently empty) slot for any future unavoidable hunk.
KPATCH=$ROOT/tools/patches/kernel-6.12-cproc.patch
if [ -s "$KPATCH" ]; then
	patch -p1 -d "$KDIR" < "$KPATCH"
else
	echo "kernel patch: empty (building Linux $KVERSION unpatched)"
fi
# --- 3. GCC-free kernel build --------------------------------------------
rm -f "$RECORD" "$FORBIDDEN_LOG"
mkdir -p "$FORBIDDEN_DIR"
for name in gcc cc g++ clang; do
	wrapper=$FORBIDDEN_DIR/$name
	cat > "$wrapper" <<EOF
#!/bin/sh
echo "FORBIDDEN host $name invoked: \$*" >> "$FORBIDDEN_LOG"
exit 1
EOF
	chmod +x "$wrapper"
done

echo "building kernel (olddefconfig bzImage) with cc-cproc..."
start_ts=$(date -u +%FT%TZ)
start_s=$(date +%s)
set +e
env PATH="$FORBIDDEN_DIR:$PATH" \
	CPROC_FALLBACK=1 CPROC_RECORD="$RECORD" CPROC_GCC=/bin/false \
	"$ROOT/tools/build-kernel.sh" "$KDIR" olddefconfig bzImage > "$LOG" 2>&1
build_rc=$?
set -e
end_s=$(date +%s)
end_ts=$(date -u +%FT%TZ)
build_elapsed=$((end_s - start_s))

if [ "$build_rc" -ne 0 ]; then
	echo "kernel build FAILED (rc=$build_rc, ${build_elapsed}s); log: $LOG" >&2
	tail -n 40 "$LOG" >&2 || true
	exit 1
fi
if [ -s "$FORBIDDEN_LOG" ]; then
	echo "ERROR: a host compiler was invoked during the kernel build:" >&2
	cat "$FORBIDDEN_LOG" >&2
	exit 1
fi
[ -f "$KDIR/arch/x86/boot/bzImage" ] || fail "bzImage missing after build"
[ -s "$RECORD" ] || fail "no cc-cproc compile records produced"

total=$(wc -l < "$RECORD" | tr -d ' ')
ok=$(awk -F '\t' '$1=="cproc" && $2=="ok" { n++ } END { print n+0 }' "$RECORD")
cerr=$(awk -F '\t' '$1=="cproc" && $2=="error" { n++ } END { print n+0 }' "$RECORD")
fallback=$(awk -F '\t' '$1=="gcc-fallback" { n++ } END { print n+0 }' "$RECORD")
split=$(awk -F '\t' -v root="$KDIR" '
function host(p) {
	if (p ~ /^tools\//) return 1
	if (p ~ /^scripts\/kconfig\//) return 1
	if (p == "scripts/basic/fixdep") return 1
	if (p == "scripts/kallsyms" || p == "scripts/sorttable") return 1
	if (p ~ /^scripts\/mod\// && p != "scripts/mod/empty.o" &&
	    p != "scripts/mod/devicetable-offsets.s") return 1
	if (p ~ /^arch\/x86\/tools\//) return 1
	if (p == "arch/x86/boot/tools/build") return 1
	if (p == "usr/gen_init_cpio") return 1
	if (p == "arch/x86/entry/vdso/vdso2c" ||
	    p == "drivers/tty/vt/conmakehash" ||
	    p == "lib/gen_crc32table" ||
	    p == "arch/x86/boot/mkcpustr" ||
	    p == "arch/x86/boot/compressed/mkpiggy") return 1
	return 0
}
{
	p = $4
	if (substr(p, 1, length(root) + 1) == root "/")
		p = substr(p, length(root) + 2)
	if (host(p)) h++; else t++
}
END { print t+0, h+0 }
' "$RECORD")
target_c=${split% *}
host_c=${split#* }

echo "kernel build: OK in ${build_elapsed}s ($start_ts .. $end_ts)"
echo "cproc ok: $ok (target C: $target_c, host-tool C: $host_c), cproc errors: $cerr, gcc-fallback: $fallback, forbidden host compilers: none"
if [ "$cerr" -ne 0 ] || [ "$fallback" -ne 0 ] || [ "$ok" -ne "$total" ] || [ "$ok" -eq 0 ]; then
	echo "ERROR: compile result accounting failed (total=$total ok=$ok errors=$cerr fallback=$fallback)" >&2
	tail -n 40 "$LOG" >&2 || true
	exit 1
fi

# --- 4. initramfs + QEMU boot --------------------------------------------
boot_harness_rc=skipped
if [ "$NO_BOOT" = 1 ]; then
	echo "boot verification skipped (CPROC_NO_BOOT=1; build-only run)"
else
	echo "building smoke-test initramfs..."
	if ! LINUX_SRC="$KDIR" "$ROOT/tools/mk-initramfs.sh" > "$ROOT/build/mk-initramfs.log" 2>&1; then
		echo "initramfs build FAILED (log: build/mk-initramfs.log)" >&2
		cat "$ROOT/build/mk-initramfs.log" >&2 || true
		exit 1
	fi
	cat "$ROOT/build/mk-initramfs.log"

	echo "booting bzImage in QEMU..."
	set +e
	"$ROOT/tools/boot-qemu.sh" "$KDIR/arch/x86/boot/bzImage" probe 90
	boot_harness_rc=$?
	set -e
	if [ "$boot_harness_rc" -ne 0 ] ||
	   ! grep -q 'CPROC_BOOT: RESULT OK' "$ROOT/build/boot-probe.log"; then
		echo "QEMU boot verification FAILED (harness rc=$boot_harness_rc); log tail:" >&2
		tail -n 40 "$ROOT/build/boot-probe.log" >&2 || true
		exit 1
	fi
fi

# --- 5. summary -----------------------------------------------------------
vmlinux=$KDIR/vmlinux
bzimage=$KDIR/arch/x86/boot/bzImage
vmlinux_bytes=$(wc -c < "$vmlinux" | tr -d ' ')
bzimage_bytes=$(wc -c < "$bzimage" | tr -d ' ')
if [ "$NO_BOOT" = 1 ]; then
	initrd_bytes="skipped"
else
	initrd_bytes=$(wc -c < "$ROOT/build/initramfs.cpio" | tr -d ' ')
fi
vmlinux_sha=$(sha256sum "$vmlinux" | awk '{print $1}')
bzimage_sha=$(sha256sum "$bzimage" | awk '{print $1}')

{
	echo "Cproc-Linux GCC-free kernel verification"
	echo "completed UTC: $(date -u +%FT%TZ)"
	echo "kernel: Linux $KVERSION"
	echo "tarball: $TARBALL"
	echo "tarball sha256: $actual_sha256 (OK)"
	if [ -s "$KPATCH" ]; then
		echo "kernel tree: $KDIR (fresh extract + compatibility patch)"
	else
		echo "kernel tree: $KDIR (fresh extract, unpatched)"
	fi
	echo "build log: $LOG"
	echo "compile record: $RECORD"
	echo "build start/end UTC: $start_ts .. $end_ts"
	echo "kernel build wall time: ${build_elapsed}s"
	echo "compile results: $ok cproc ok ($target_c target C + $host_c host-tool C), $cerr cproc errors, $fallback gcc-fallback"
	echo "forbidden host compiler invocations (gcc/cc/g++/clang): none"
	echo "vmlinux: $vmlinux_bytes bytes sha256 $vmlinux_sha"
	echo "bzImage: $bzimage_bytes bytes sha256 $bzimage_sha"
	if [ "$NO_BOOT" = 1 ]; then
		echo "initramfs: skipped"
	else
		echo "initramfs: $initrd_bytes bytes"
	fi
	if [ "$NO_BOOT" = 1 ]; then
		echo "QEMU: skipped (CPROC_NO_BOOT=1)"
	else
		echo "QEMU boot harness rc: $boot_harness_rc"
		echo "QEMU log: $ROOT/build/boot-probe.log"
		echo "--- QEMU log tail ---"
		tail -n 15 "$ROOT/build/boot-probe.log"
	fi
} > "$SUMMARY"

if [ "$NO_BOOT" = 1 ]; then
	echo "build-only verification OK (boot skipped; summary: $SUMMARY)"
else
	echo "CPROC_BOOT: RESULT OK (QEMU log: build/boot-probe.log)"
fi
echo "summary: $SUMMARY"
exit 0
