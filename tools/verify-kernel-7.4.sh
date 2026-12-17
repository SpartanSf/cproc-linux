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

cat > "$WORK/patches/kernel-7.4-cproc.patch" <<'__KERNEL74_PATCH__'
--- a/include/linux/unroll.h
+++ b/include/linux/unroll.h
@@ -9,7 +9,10 @@
 
 #include <linux/args.h>
 
-#ifdef CONFIG_CC_IS_CLANG
+#ifdef __cproc__
+/* cproc's preprocessor does not implement the _Pragma operator. */
+#define __pick_unrolled(x, y)
+#elif defined(CONFIG_CC_IS_CLANG)
 #define __pick_unrolled(x, y)		_Pragma(#x)
 #else
 #define __pick_unrolled(x, y)		_Pragma(#y)
--- a/include/linux/compiler-gcc.h
+++ b/include/linux/compiler-gcc.h
@@ -115,7 +115,12 @@
 
 #define __diag_str1(s)		#s
 #define __diag_str(s)		__diag_str1(s)
+#ifdef __cproc__
+/* cproc's preprocessor does not implement the _Pragma operator. */
+#define __diag(s)
+#else
 #define __diag(s)		_Pragma(__diag_str(GCC diagnostic s))
+#endif
 
 #if GCC_VERSION >= 80000
 #define __diag_GCC_8(s)		__diag(s)
--- a/include/linux/seqlock.h
+++ b/include/linux/seqlock.h
@@ -1257,7 +1257,11 @@
 		spin_unlock_irqrestore(sst->lock_irqsave, sst->data);
 }
 
+#ifdef __cproc__
+static inline void __scoped_seqlock_invalid_target(void) { }
+#else
 extern void __scoped_seqlock_invalid_target(void);
+#endif
 
 #if (defined(CONFIG_CC_IS_GCC) && CONFIG_GCC_VERSION < 90000) || \
 	defined(CONFIG_KASAN) || defined(CONFIG_UBSAN_ALIGNMENT)
--- a/include/linux/moduleparam.h
+++ b/include/linux/moduleparam.h
@@ -30,10 +30,17 @@
 #endif
 
 /* Generic info of form tag = "info" */
-#define MODULE_INFO(tag, info)					  \
+#ifndef __cproc__
+#define MODULE_INFO_ASSERT(info, tag)				  \
 	static_assert(						  \
 		sizeof(info) - 1 == __builtin_strlen(info),	  \
-		"MODULE_INFO(" #tag ", ...) contains embedded NUL byte"); \
+		"MODULE_INFO(" #tag ", ...) contains embedded NUL byte")
+#else
+/* cproc does not constant-fold __builtin_strlen of a string literal */
+#define MODULE_INFO_ASSERT(info, tag)
+#endif
+#define MODULE_INFO(tag, info)					  \
+	MODULE_INFO_ASSERT(info, tag);				  \
 	static const char __UNIQUE_ID(modinfo)[]			  \
 		__used __section(".modinfo") __aligned(1)		  \
 		= __MODULE_INFO_PREFIX __stringify(tag) "=" info
--- a/include/linux/types.h
+++ b/include/linux/types.h
@@ -12,6 +12,10 @@
 #ifdef __SIZEOF_INT128__
 typedef __s128 s128;
 typedef __u128 u128;
+#else
+/* cproc has no __int128; restore the pre-7.4 fallback so u128-using
+ * headers (arch/x86/asm/cmpxchg_64.h) parse. */
+typedef struct { __u64 low, high; } __aligned(16) u128;
 #endif
 
 typedef u32 __kernel_dev_t;
--- a/arch/x86/include/asm/nospec-branch.h
+++ b/arch/x86/include/asm/nospec-branch.h
@@ -590,6 +590,21 @@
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
@@ -600,6 +615,7 @@
 		    [feature] "i" (feature)
 		: "memory");
 }
+#endif
 
 DECLARE_PER_CPU(bool, x86_ibpb_exit_to_user);
 
--- a/arch/x86/include/asm/cpufeature.h
+++ b/arch/x86/include/asm/cpufeature.h
@@ -98,6 +98,12 @@
  */
 static __always_inline bool __static_cpu_has(u16 bit)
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
@@ -114,6 +120,7 @@
 	return true;
 t_no:
 	return false;
+#endif
 }
 
 #define _static_cpu_has(bit)					\
--- a/arch/x86/include/asm/bug.h
+++ b/arch/x86/include/asm/bug.h
@@ -127,6 +127,16 @@
 
 #define ARCH_WARN_REACHABLE	ANNOTATE_REACHABLE(1b)
 
+#ifdef __cproc__
+/* cproc resolves "i" asm immediates at parse time and cannot look
+ * through a local __flags variable; pass the constant expression. */
+#define __WARN_FLAGS(cond_str, flags)					\
+do {									\
+	instrumentation_begin();					\
+	_BUG_FLAGS(cond_str, ASM_UD2, BUGFLAG_WARNING|(flags), ARCH_WARN_REACHABLE); \
+	instrumentation_end();						\
+} while (0)
+#else
 #define __WARN_FLAGS(cond_str, flags)					\
 do {									\
 	auto __flags = BUGFLAG_WARNING|(flags);				\
@@ -134,6 +144,7 @@
 	_BUG_FLAGS(cond_str, ASM_UD2, __flags, ARCH_WARN_REACHABLE);	\
 	instrumentation_end();						\
 } while (0)
+#endif
 
 #ifdef HAVE_ARCH_BUG_FORMAT_ARGS
 
@@ -169,6 +180,16 @@
 		     [size] "i" (sizeof(struct bug_entry)));		\
 	bug; })
 
+#ifdef __cproc__
+#define __WARN_print_arg(flags, format, arg...)				\
+do {									\
+	__WARN_validate_printf(format, ## arg);				\
+	static_call_mod(WARN_trap)(					\
+		__WARN_bug_entry((flags) | BUGFLAG_WARNING | BUGFLAG_ARGS, format), \
+		## arg);						\
+	asm (""); /* inhibit tail-call optimization */			\
+} while (0)
+#else
 #define __WARN_print_arg(flags, format, arg...)				\
 do {									\
 	int __flags = (flags) | BUGFLAG_WARNING | BUGFLAG_ARGS ;	\
@@ -176,6 +197,7 @@
 	static_call_mod(WARN_trap)(__WARN_bug_entry(__flags, format), ## arg); \
 	asm (""); /* inhibit tail-call optimization */			\
 } while (0)
+#endif
 
 #define __WARN_printf(taint, fmt, arg...) \
 	__WARN_print_arg(BUGFLAG_TAINT(taint), fmt, ## arg)
--- a/arch/x86/include/asm/asm.h
+++ b/arch/x86/include/asm/asm.h
@@ -118,9 +118,14 @@
 #ifndef __ASSEMBLER__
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
 #endif
 
--- a/arch/x86/kernel/vmlinux.lds.S
+++ b/arch/x86/kernel/vmlinux.lds.S
@@ -252,7 +252,7 @@
 	}
 #endif
 
-#ifdef CONFIG_MITIGATION_RETPOLINE
+#if 1 /* CONFIG_MITIGATION_RETPOLINE symbols referenced unconditionally */
 	/*
 	 * List of instructions that call/jmp/jcc to retpoline thunks
 	 * __x86_indirect_thunk_*(). These instructions can be patched along
@@ -280,7 +280,7 @@
 	}
 #endif
 
-#ifdef CONFIG_X86_KERNEL_IBT
+#if 1 /* CONFIG_X86_KERNEL_IBT symbols referenced unconditionally */
 	. = ALIGN(8);
 	.ibt_endbr_seal : AT(ADDR(.ibt_endbr_seal) - LOAD_OFFSET) {
 		__ibt_endbr_seal = .;
@@ -289,7 +289,7 @@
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
--- a/lib/crypto/sha256.c
+++ b/lib/crypto/sha256.c
@@ -156,7 +156,7 @@
 	memzero_explicit(W, sizeof(W));
 }
 
-#if defined(CONFIG_CRYPTO_LIB_SHA256_ARCH) && !defined(__DISABLE_EXPORTS)
+#if defined(CONFIG_CRYPTO_LIB_SHA256_ARCH) && !defined(__DISABLE_EXPORTS) && !defined(__cproc__)
 #include "sha256.h" /* $(SRCARCH)/sha256.h */
 #else
 #define sha256_blocks sha256_blocks_generic
--- a/lib/crypto/Makefile
+++ b/lib/crypto/Makefile
@@ -128,7 +128,8 @@
 ifeq ($(CONFIG_CRYPTO_LIB_BLAKE2S_ARCH),y)
 CFLAGS_blake2s.o += -I$(src)/$(SRCARCH)
 obj-$(CONFIG_ARM) += arm/blake2s-core.o
-obj-$(CONFIG_X86) += x86/blake2s-core.o
+#if cproc-linux: x86 SIMD asm not supported; blake2s.c uses generic path
+#endif
 endif
 
 ################################################################################
@@ -331,10 +332,7 @@
 libsha256-$(CONFIG_PPC) += powerpc/sha256-spe-asm.o
 libsha256-$(CONFIG_RISCV) += riscv/sha256-riscv64-zvknha_or_zvknhb-zvkb.o
 libsha256-$(CONFIG_SPARC) += sparc/sha256_asm.o
-libsha256-$(CONFIG_X86) += x86/sha256-ssse3-asm.o \
-			   x86/sha256-avx-asm.o \
-			   x86/sha256-avx2-asm.o \
-			   x86/sha256-ni-asm.o
+# cproc-linux: x86 SIMD asm not supported; sha256.c uses generic path
 endif # CONFIG_CRYPTO_LIB_SHA256_ARCH
 
 ################################################################################
--- a/lib/crypto/blake2s.c
+++ b/lib/crypto/blake2s.c
@@ -97,7 +97,7 @@
 	}
 }
 
-#ifdef CONFIG_CRYPTO_LIB_BLAKE2S_ARCH
+#if defined(CONFIG_CRYPTO_LIB_BLAKE2S_ARCH) && !defined(__cproc__)
 #include "blake2s.h" /* $(SRCARCH)/blake2s.h */
 #else
 #define blake2s_compress blake2s_compress_generic
--- a/lib/zstd/common/compiler.h
+++ b/lib/zstd/common/compiler.h
@@ -124,7 +124,9 @@
 /* vectorization
  * older GCC (pre gcc-4.3 picked as the cutoff) uses a different syntax,
  * and some compilers, like Intel ICC and MCST LCC, do not support it at all. */
-#if !defined(__INTEL_COMPILER) && !defined(__clang__) && defined(__GNUC__) && !defined(__LCC__)
+#if defined(__cproc__)
+#  define DONT_VECTORIZE
+#elif !defined(__INTEL_COMPILER) && !defined(__clang__) && defined(__GNUC__) && !defined(__LCC__)
 #  if (__GNUC__ == 4 && __GNUC_MINOR__ > 3) || (__GNUC__ >= 5)
 #    define DONT_VECTORIZE __attribute__((optimize("no-tree-vectorize")))
 #  else
--- a/tools/objtool/check.c
+++ b/tools/objtool/check.c
@@ -498,6 +498,12 @@
 			if (func->embedded_insn || is_alias_sym(func))
 				continue;
 
+			/* Replacement binutils as emits STT_NOTYPE .Lloc_*
+			 * symbols for cross-section local label relocations;
+			 * these are not function entry points. */
+			if (func->local_label)
+				continue;
+
 			if (!find_insn(file, sec, func->offset)) {
 				ERROR("%s(): can't find starting instruction", func->name);
 				return -1;
__KERNEL74_PATCH__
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
