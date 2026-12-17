# Status

**Release:** Cproc-Linux 0.3.4 (`VERSION`)
**Compiler identity:** `cproc-linux 0.3.4 (x86_64-linux-gnu) [cproc + QBE]`
**Supported host/target:** x86_64 Linux host building x86_64 Linux systems

0.3.4 extends the 0.2.0 kernel-only toolchain into a complete GCC-free
Linux system: Linux 7.4-rc7 and 6.12.122 kernels, a static musl libc, and
a static BusyBox, all compiled with cproc/QBE, booting to a BusyBox shell
in QEMU.

## Verification status

All results below were reproduced on 2026-12-17 against the committed
0.3.4 tree with prebuilt artifacts under `build/` (ignored by Git).

| Check | Command | Result |
|---|---|---|
| Self-test suite | `./tests/self-test.sh` | **110 passed, 0 failed** |
| Upstream cproc golden suite | `(cd toolchain/cproc && CCQBE="$PWD/../../build/bin/cproc-qbe" ./runtests)` | **206/206 tests passed** |
| QBE test suite (native amd64) | `(cd toolchain/qbe && ln -s ../../build/bin/qbe qbe && ./tools/test.sh all)` | **All is fine!** (85 `.ssa` cases) |
| Linux 7.4-rc7 GCC-free build + boot | `./tools/verify-kernel-7.4.sh` | **683 CC + 18 HOSTCC, 0 gcc fallback, `CPROC_BOOT: RESULT OK`** |
| Linux 6.12.122 GCC-free build + boot | `./tools/verify-kernel.sh` | **681 cproc ok (630 target + 51 host-tool), 0 gcc fallback, `CPROC_BOOT: RESULT OK`** |
| cproc-built static musl | `./tools/build-musl.sh` + `./tools/musl-cc` tests | **PASS**: libc.a/crt, 218 headers; hello, malloc, stdio, fork/exec, pthread, setjmp, TLS |
| cproc-built BusyBox | `./tools/build-busybox.sh` | **PASS**: 61 applets, 433,088-byte static ELF |
| Full cproc system boot | `./tools/verify-system.sh` | **PASS**: Linux 7.4-rc7 + cproc musl + cproc BusyBox, `CPROC_SYSTEM: RESULT OK` |
| Full system on 6.12.122 | `./tools/verify-system.sh build/src/linux-6.12.122/arch/x86/boot/bzImage` | **PASS**: `CPROC_SYSTEM: RESULT OK` |

The kernel verifiers arrange failing fake `gcc`/`cc`/`g++`/`clang`
wrappers on `PATH`, set `CPROC_GCC=/bin/false`, and record every C compile;
they report zero fallbacks and zero forbidden compiler invocations. The
musl and BusyBox builds are logged the same way and invoke no GCC/Clang
for their C code.

## Observed build figures

| Item | Linux 7.4-rc7 | Linux 6.12.122 |
|---|---|---|
| Kernel C compiles | 683 `CC` + 18 `HOSTCC` | 681 cproc ok (630 + 51) |
| cproc wrapper invocations | 715 C + 44 asm-preprocess | — |
| gcc fallback / forbidden calls | 0 / 0 | 0 / 0 |
| Kernel compatibility patch | 3 files | 3 files |
| `bzImage` | 1,520,640 bytes | 1,246,208 bytes |
| `vmlinux` | 10,937,608 bytes | 12,676,760 bytes |
| Build wall time (16 cores) | ~34 s | ~29 s |
| `objtool` warnings | 1,572 | — |
| modpost warnings | 11 | — |

System image: BusyBox 433,088 bytes, initramfs 458,240 bytes, 61 applets.
musl: `libc.a` ~2.6 MB, 1,280 objects, 218 headers, plus `crt1.o`,
`crti.o`, `crtn.o` and empty compatibility archives.

## Supported scope in 0.3.4

- **Host:** x86_64 Linux, using a host C compiler only to bootstrap the
  host toolchain, replacement binutils, `cc-cproc`, and build-system host
  tools. The kernel, musl, and BusyBox C code are compiled by
  `cc-cproc`/cproc/QBE.
- **Compiler:** cproc frontend (C11 plus fork/GNU/C23 extensions) emitting
  QBE IL, and the QBE backend with Cproc-Linux kernel-mode and optimization
  changes on amd64/x86_64.
- **Preprocessor:** standalone `cpp` with dependency generation, macro
  rescans/hide-set fixes for musl/BusyBox idioms, and host/multiarch
  include handling.
- **Kernel path:** x86_64 Linux 6.12.122 and 7.4-rc7 with
  `configs/boot-cproc.config` (SMP off, modules off, initrd enabled).
  Target C and native host-tool C are both built via `tools/cc-cproc`
  without invoking host GCC. Kernel final links use the replacement `ld`.
- **Userland path:** static musl 1.2.5 built with cproc/replacement `as`
  (host GNU `ld` for final static links), and BusyBox 1.37.0 built against
  it with the same compiler pipeline.
- **System path:** initramfs with a BusyBox `/init` that mounts
  proc/sys/devtmpfs, exercises the userland, and either powers off in test
  mode or execs an interactive `ash` with `cproc.mode=interactive`.

## Known limitations and caveats

- **Kernel compatibility patches remain, but are shrinking.**
  Both verifiers now apply a 3-file patch for their kernel (plus config
  tweaks such as disabling `CONFIG_CRC_OPTIMIZATIONS`). 0.3.1–0.3.3
  retired the asm-constant-local, `_Pragma`, `__builtin_strlen`,
  dead-argument, SIMD crypto, dead-branch, and empty
  initializer/alignment workarounds. 0.3.4 implemented native `__int128`
  (type, two-word value model, arithmetic/shifts/comparisons, SysV ABI,
  host differential tests against GCC) and retired the `u128` fallback.
  Remaining: the three asm immediates that are `__always_inline`
  parameters (`cpufeature.h`, `asm.h`, `nospec-branch.h`), needing
  deferred second-pass function emission
  (`toolchain/cproc/doc/inline.md`). Every hunk is classified in
  `tools/patches/kernel-hunks-audit.md`.
- **Non-fatal `objtool`/modpost warnings.** 7.4-rc7 builds with 1,572
  `objtool` warnings (unreachable instruction, sibling-call/stack-frame,
  UACCESS-related, etc.), 11 modpost section-mismatch warnings, and 0
  compiler warnings. The kernel links and boots; warning-clean codegen is not yet
  achieved.
- **Replacement `ld` is scoped to kernel links.** Static userland links use
  host GNU `ld`; the replacement `ld` is used for kernel
  static/relocatable target links. The replacement `as` lacks TLS
  relocations, so TLS-using user objects are assembled with host `as`
  (`musl-cc` handles the tested paths).
- **Language gaps.** `__int128` division/modulo and float conversions are
  unsupported (kernel paths need only multiply/shift/arithmetic/ABI).
  `long double` is implemented as 8-byte `double`
  (not x86-64 80-bit), `_Complex` is unsupported, and aggregate `va_arg`
  is limited. musl is patched accordingly (e.g. `LDBL_*`, one `semun`
  `va_arg` case). BusyBox now builds from unmodified sources after
  `_Pragma` support was added.
- **BusyBox is a minimal configuration.** 61 applets (ash, init, mount,
  core file/text utilities); networking, awk, and desktop features are
  excluded.
- **SMP and kernel modules are not validated.** The shipped kernel
  configurations disable SMP (`# CONFIG_SMP is not set`) and loadable
  modules (`# CONFIG_MODULES is not set`), and the boot test uses
  `-smp 1`.
- **Other architectures are not validated.** Only the x86_64/amd64 host
  and target path is validated. arm64/rv64 QBE backends and i386 plumbing
  remain in the tree but are not part of the validated system.
- **Bootstrap still needs a host C compiler.** `tools/build-toolchain.sh`
  compiles cproc/QBE/cpp/`cc-cproc` with `HOSTCC`/`CC` (default `gcc`);
  `tools/build-binutils.sh` compiles the replacement binutils;
  `tools/mk-initramfs.sh` and BusyBox's Kconfig use host tools. The
  *system C code* is GCC-free, but the toolchain itself is
  host-bootstrapped in 0.3.4.
- **Kbuild/GCC/binutils identity is a compatibility shim.** `cc-cproc`
  reports `-dumpversion` `5.1.0` and GCC-style macros to Kbuild; the
  replacement binutils report GNU Binutils 2.44 version strings; the
  captured configs record `CONFIG_CC_IS_GCC=y` and friends. This satisfies
  Kconfig/Kbuild parsing and does not mean GCC or GNU binutils ran.
- **GCC fallback is opt-in and disabled by default.** `cc-cproc` invokes a
  host compiler only when `CPROC_FALLBACK=1` is explicitly set. The
  verifiers keep it disabled and additionally place failing fake compiler
  wrappers on `PATH`.
- **Self-test harness uses host GCC.** `tests/self-test.sh` links test
  binaries with `CC` (default `gcc`), uses host object tools, and tests the
  explicit fallback path. Passing self-tests do not by themselves prove a
  GCC-free build; use the kernel/system verifiers.
- **No source trees are bundled.** Linux (GPL-2.0), musl (MIT), and BusyBox
  (GPL-2.0) are downloaded by the scripts and patched locally; their
  licenses are not changed by this project.
- **QEMU test images are minimal.** Single CPU, no modules, no persistent
  root filesystem, no networking configuration.

## Not claimed

Cproc-Linux 0.3.4 is not claimed to be a complete GCC replacement, a
drop-in replacement for GNU binutils outside the documented kernel subset,
a validated SMP/module kernel toolchain, a validated non-x86_64 toolchain,
a general-purpose hosted C environment, or a self-hosting build from source
without any host C compiler.
