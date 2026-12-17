#!/bin/sh
# Reproduce the GCC-free Linux 6.12.122 kernel build + QEMU smoke boot.
#
# From a clean state (the extracted tree is recreated from the pinned
# tarball) this script:
#   1. downloads linux-6.12.122.tar.xz if absent into build/src and checks
#      its sha256 against the kernel.org hash,
#   2. extracts a fresh tree, runs mrproper, and installs
#      configs/boot-cproc.config,
#   3. applies the minimal cproc kernel compatibility patch (see below),
#   4. builds olddefconfig + bzImage through tools/build-kernel.sh with
#      failing gcc/cc/g++/clang PATH wrappers and CPROC_GCC=/bin/false,
#      recording every cc-cproc compile result,
#   5. builds the smoke-test initramfs and boots the kernel in QEMU,
#   6. exits 0 only when the serial log contains CPROC_BOOT: RESULT OK.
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

fail() {
	echo "verify-kernel: $*" >&2
	exit 1
}

# --- prerequisites -------------------------------------------------------
for tool in make tar xz sha256sum qemu-system-x86_64 gcc patch; do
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

# --- minimal cproc kernel compatibility patch ----------------------------
# The pristine 6.12.122 tree fails to build with this cproc/QBE toolchain:
#   * cproc defines no __int128/__SIZEOF_INT128__, so u128 is undeclared;
#   * cproc does not fold local const/parameter values into asm "i"
#     operands in non-inlined helper bodies (WARN flags, static_cpu_has,
#     rip_rel_ptr, alternative_msr_write);
#   * cproc emits references from unused/unreachable static inline code
#     (fxsr converters, scoped-seqlock canary);
#   * alternative.c references __*_sites linker symbols even when
#     CONFIG_CPU_MITIGATIONS=n leaves their linker-script sections out.
# Each change is either __cproc__-guarded or semantically equivalent.
patch -p1 -d "$KDIR" <<'CPROC_KERNEL_PATCH'
--- a/include/linux/types.h
+++ b/include/linux/types.h
@@ -13,6 +13,8 @@
 #ifdef __SIZEOF_INT128__
 typedef __s128 s128;
 typedef __u128 u128;
+#else
+typedef struct { __u64 low, high; } __aligned(16) u128;
 #endif
 
 typedef u32 __kernel_dev_t;
--- a/arch/x86/include/asm/bug.h
+++ b/arch/x86/include/asm/bug.h
@@ -91,9 +91,8 @@
  */
 #define __WARN_FLAGS(flags)					\
 do {								\
-	__auto_type __flags = BUGFLAG_WARNING|(flags);		\
 	instrumentation_begin();				\
-	_BUG_FLAGS(ASM_UD2, __flags, ASM_REACHABLE);		\
+	_BUG_FLAGS(ASM_UD2, BUGFLAG_WARNING|(flags), ASM_REACHABLE);	\
 	instrumentation_end();					\
 } while (0)
 
--- a/arch/x86/include/asm/cpufeature.h
+++ b/arch/x86/include/asm/cpufeature.h
@@ -175,6 +175,12 @@
  */
 static __always_inline bool _static_cpu_has(u16 bit)
 {
+#ifdef __cproc__
+	/* cproc cannot fold a function parameter into an asm immediate
+	 * inside an out-of-line __always_inline body.  The runtime check is
+	 * equivalent, only without the alternatives static patching. */
+	return boot_cpu_has(bit);
+#else
 	asm goto(ALTERNATIVE_TERNARY("jmp 6f", %c[feature], "", "jmp %l[t_no]")
 		".pushsection .altinstr_aux,\"ax\"\n"
 		"6:\n"
@@ -190,6 +196,7 @@
 	return true;
 t_no:
 	return false;
+#endif
 }
 
 #define static_cpu_has(bit)					\
--- a/arch/x86/include/asm/asm.h
+++ b/arch/x86/include/asm/asm.h
@@ -117,9 +117,14 @@
 #ifndef __pic__
 static __always_inline __pure void *rip_rel_ptr(void *p)
 {
+#ifdef __cproc__
+	/* qbe's kernel cmodel already emits RIP-relative symbol addresses. */
+	return p;
+#else
 	asm("leaq %c1(%%rip), %0" : "=r"(p) : "i"(p));
 
 	return p;
+#endif
 }
 #define RIP_REL_REF(var)	(*(typeof(&(var)))rip_rel_ptr(&(var)))
 #else
--- a/arch/x86/include/asm/nospec-branch.h
+++ b/arch/x86/include/asm/nospec-branch.h
@@ -595,6 +595,21 @@
 	SPEC_STORE_BYPASS_SECCOMP,
 };
 
+#ifdef __cproc__
+/* cproc cannot fold a function parameter into an asm immediate inside an
+ * __always_inline body; expand at call sites where feature is constant. */
+#define alternative_msr_write(msr, val, feature)			\
+do {									\
+	unsigned int __msr = (msr);					\
+	u64 __val = (val);						\
+	asm volatile(ALTERNATIVE("", "wrmsr", %c[feat])			\
+		: : "c" (__msr),					\
+		    "a" ((u32)__val),					\
+		    "d" ((u32)(__val >> 32)),				\
+		    [feat] "i" (feature)				\
+		: "memory");						\
+} while (0)
+#else
 static __always_inline
 void alternative_msr_write(unsigned int msr, u64 val, unsigned int feature)
 {
@@ -605,6 +620,7 @@
 		    [feature] "i" (feature)
 		: "memory");
 }
+#endif
 
 extern u64 x86_pred_cmd;
 
--- a/arch/x86/kernel/vmlinux.lds.S
+++ b/arch/x86/kernel/vmlinux.lds.S
@@ -266,7 +266,7 @@
 	}
 #endif
 
-#ifdef CONFIG_MITIGATION_RETPOLINE
+#if 1 /* CONFIG_MITIGATION_RETPOLINE symbols referenced unconditionally */
 	/*
 	 * List of instructions that call/jmp/jcc to retpoline thunks
 	 * __x86_indirect_thunk_*(). These instructions can be patched along
@@ -294,7 +294,7 @@
 	}
 #endif
 
-#ifdef CONFIG_X86_KERNEL_IBT
+#if 1 /* CONFIG_X86_KERNEL_IBT symbols referenced unconditionally */
 	. = ALIGN(8);
 	.ibt_endbr_seal : AT(ADDR(.ibt_endbr_seal) - LOAD_OFFSET) {
 		__ibt_endbr_seal = .;
@@ -303,7 +303,7 @@
 	}
 #endif
 
-#ifdef CONFIG_FINEIBT
+#if 1 /* CONFIG_FINEIBT symbols referenced unconditionally */
 	. = ALIGN(8);
 	.cfi_sites : AT(ADDR(.cfi_sites) - LOAD_OFFSET) {
 		__cfi_sites = .;
--- a/arch/x86/kernel/fpu/regset.c
+++ b/arch/x86/kernel/fpu/regset.c
@@ -256,7 +256,7 @@
 }
 #endif /* CONFIG_X86_USER_SHADOW_STACK */
 
-#if defined CONFIG_X86_32 || defined CONFIG_IA32_EMULATION
+#if defined CONFIG_X86_32 || defined CONFIG_IA32_EMULATION || defined __cproc__
 
 /*
  * FPU tag word conversions.
--- a/include/linux/seqlock.h
+++ b/include/linux/seqlock.h
@@ -1209,7 +1209,11 @@
 		spin_unlock_irqrestore(sst->lock_irqsave, sst->data);
 }
 
+#ifdef __cproc__
+static inline void __scoped_seqlock_invalid_target(void) { }
+#else
 extern void __scoped_seqlock_invalid_target(void);
+#endif
 
 #if (defined(CONFIG_CC_IS_GCC) && CONFIG_GCC_VERSION < 90000) || \
 	defined(CONFIG_KASAN) || defined(CONFIG_UBSAN_ALIGNMENT)
CPROC_KERNEL_PATCH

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

# --- 5. summary -----------------------------------------------------------
vmlinux=$KDIR/vmlinux
bzimage=$KDIR/arch/x86/boot/bzImage
vmlinux_bytes=$(wc -c < "$vmlinux" | tr -d ' ')
bzimage_bytes=$(wc -c < "$bzimage" | tr -d ' ')
initrd_bytes=$(wc -c < "$ROOT/build/initramfs.cpio" | tr -d ' ')
vmlinux_sha=$(sha256sum "$vmlinux" | awk '{print $1}')
bzimage_sha=$(sha256sum "$bzimage" | awk '{print $1}')

{
	echo "Cproc-Linux GCC-free kernel verification"
	echo "completed UTC: $(date -u +%FT%TZ)"
	echo "kernel: Linux $KVERSION"
	echo "tarball: $TARBALL"
	echo "tarball sha256: $actual_sha256 (OK)"
	echo "kernel tree: $KDIR (fresh extract + minimal cproc compatibility patch)"
	echo "build log: $LOG"
	echo "compile record: $RECORD"
	echo "build start/end UTC: $start_ts .. $end_ts"
	echo "kernel build wall time: ${build_elapsed}s"
	echo "compile results: $ok cproc ok ($target_c target C + $host_c host-tool C), $cerr cproc errors, $fallback gcc-fallback"
	echo "forbidden host compiler invocations (gcc/cc/g++/clang): none"
	echo "vmlinux: $vmlinux_bytes bytes sha256 $vmlinux_sha"
	echo "bzImage: $bzimage_bytes bytes sha256 $bzimage_sha"
	echo "initramfs: $initrd_bytes bytes"
	echo "QEMU boot harness rc: $boot_harness_rc"
	echo "QEMU log: $ROOT/build/boot-probe.log"
	echo "--- QEMU log tail ---"
	tail -n 15 "$ROOT/build/boot-probe.log"
} > "$SUMMARY"

echo "CPROC_BOOT: RESULT OK (QEMU log: build/boot-probe.log)"
echo "summary: $SUMMARY"
exit 0
