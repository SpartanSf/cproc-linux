# Status

**Release:** Cproc-Linux 0.3.6 (`VERSION`)
**Compiler identity:** `cproc-linux 0.3.6 (x86_64-linux-gnu) [cproc + QBE]`
**Supported host/target:** x86_64 Linux host building x86_64 Linux systems

0.3.6 extends the 0.2.0 kernel-only toolchain into a complete
cproc-built Linux system: Linux 7.4-rc7 and 6.12.122 kernels, a static musl libc, and
a static BusyBox, all compiled with cproc/QBE, booting to a BusyBox shell
in QEMU.

## Verification status

All results below were reproduced on 2026-12-17 against the committed
0.3.6 tree with prebuilt artifacts under `build/` (ignored by Git).

| Check | Command | Result |
|---|---|---|
| Self-test suite | `./tests/self-test.sh` | **205 passed, 0 failed** |
| Upstream cproc golden suite | `(cd toolchain/cproc && CCQBE="$PWD/../../build/bin/cproc-qbe" ./runtests)` | **213/213 tests passed** |
| QBE test suite (native amd64) | `(cd toolchain/qbe && ln -sf ../../build/bin/qbe qbe && ./tools/test.sh all)` | **All is fine!** (93 `.ssa` cases) |
| Linux 7.4-rc7 cproc-built build + boot | `./tools/verify-kernel-7.4.sh` | **683 CC + 18 HOSTCC, 0 gcc fallback, `CPROC_BOOT: RESULT OK`** |
| Linux 6.12.122 cproc-built build + boot | `./tools/verify-kernel.sh` | **681 cproc ok (630 target + 51 host-tool), 0 gcc fallback, `CPROC_BOOT: RESULT OK`** |
| cproc-built static musl | `./tools/build-musl.sh` + `./tools/verify-musl.sh` | **PASS**: libc.a/crt, 218 headers; 7/7 `tests/musl` tests |
| cproc-built BusyBox | `./tools/build-busybox.sh` | **PASS**: 61 applets, 433,112-byte static ELF |
| Full cproc system boot | `./tools/verify-system.sh` | **PASS**: Linux 7.4-rc7 + cproc musl + cproc BusyBox, `CPROC_SYSTEM: RESULT OK` |
| Full system on 6.12.122 | `./tools/verify-system.sh build/src/linux-6.12.122/arch/x86/boot/bzImage` | **PASS**: `CPROC_SYSTEM: RESULT OK` |

The kernel verifiers arrange failing fake `gcc`/`cc`/`g++`/`clang`
wrappers on `PATH`, set `CPROC_GCC=/bin/false`, and require a non-empty
per-file compile record with zero `cproc error`, `gcc-fallback`, or
malformed rows; they report zero fallbacks and zero forbidden compiler
invocations. The musl and BusyBox builds are logged the same way and invoke
no GCC/Clang for their C code. musl and BusyBox release tarballs are
verified against pinned SHA-256 values before extraction.

## Observed build figures

| Item | Linux 7.4-rc7 | Linux 6.12.122 |
|---|---|---|
| Kernel C compiles | 683 `CC` + 18 `HOSTCC` | 681 cproc ok (630 + 51) |
| cproc wrapper invocations | 715 C + 49 `.S` inputs (45 Kbuild `AS`) | — |
| gcc fallback / forbidden calls | 0 / 0 | 0 / 0 |
| Kernel compatibility patch | **none (0 files)** | **none (0 files)** |
| `bzImage` | 1,549,312 bytes | 1,311,744 bytes |
| `vmlinux` | 10,991,656 bytes | 12,712,352 bytes |
| Build wall time (16 cores) | ~40–80 s (load dependent) | ~30–45 s (load dependent) |
| `objtool` warnings | 1,753 | — |
| modpost warnings | 13 | — |

System image: BusyBox 433,112 bytes, initramfs 454,144 bytes, 61 applets.
musl: `libc.a` ~2.6 MB, 1,280 objects, 218 headers, plus `crt1.o`,
`crti.o`, `crtn.o` and empty compatibility archives.

## Supported scope in 0.3.6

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
  `configs/boot-cproc.config` (SMP off, modules off, initrd enabled),
  built unpatched from the released tarballs (plus `olddefconfig` and
  disabling `CONFIG_CRC_OPTIMIZATIONS` for 7.4).
  Target C and native host-tool C are both built via `tools/cc-cproc`
  without invoking host GCC. Kernel final links use the replacement `ld`.
- **Userland path:** static musl 1.2.5 built with cproc/replacement `as`
  (host GNU `ld` for final static links), and BusyBox 1.37.0 built against
  it with the same compiler pipeline.
- **System path:** initramfs with a BusyBox `/init` that mounts
  proc/sys/devtmpfs, exercises the userland, and either powers off in test
  mode or execs an interactive `ash` with `cproc.mode=interactive`.

## Known limitations and caveats

- **No kernel source patches remain.** Both Linux 6.12.122 and 7.4-rc7
  build from unmodified tarballs; `tools/patches/kernel-*.patch` are
  empty slots for any future unavoidable hunk. Everything once patched is
  handled by the toolchain: constant-parameter `__always_inline`
  expansion for asm immediates, native `__int128`, `_Pragma`,
  `__builtin_strlen`, dead-argument elision, post-inline branch folding,
  and SSE/SSSE3/AVX/AVX2/SHA assembly. Every historical hunk and its
  retirement is recorded in `tools/patches/kernel-hunks-audit.md`; the
  inlining mechanism and its boundary conditions are in
  `toolchain/cproc/doc/inline.md`.
- **Frontend inlining boundaries.** The `__always_inline` expansion used
  for constant asm immediates supports void and scalar/pointer returns up
  to 8 bytes; static locals in expanded bodies are not shared across
  multiple expansions, `__func__` resolves to the caller name, and taking
  the address of such a function leaves no out-of-line body. None of the
  verified kernel paths rely on those cases.
- **Non-fatal `objtool`/modpost warnings.** 7.4-rc7 builds with 1,753
  `objtool` warnings (unreachable instruction, sibling-call/stack-frame,
  UACCESS-related, etc.), 13 modpost section-mismatch warnings, and 0
  compiler warnings. The kernel links and boots; warning-clean codegen is
  not yet achieved.
- **Replacement `ld` is scoped to kernel links.** Static userland links use
  host GNU `ld`; the replacement `ld` is used for kernel
  static/relocatable target links. The replacement `as` lacks TLS
  relocations, so TLS-using user objects are assembled with host `as`
  (`musl-cc` handles the tested paths).
- **Language gaps.** `__int128` division/modulo and float conversions are
  unsupported (kernel paths need only multiply/shift/arithmetic/ABI).
  In the default host/kernel mode `long double` is 16-byte and initialized
  `long double` values are rejected at codegen; musl mode
  (`CPROC_MUSL_PREFIX`) maps it to 8-byte `double` (not x86-64 80-bit).
  `_Complex` is unsupported, and aggregate `va_arg` is limited. musl is
  patched accordingly (e.g. `LDBL_*`, one `semun` `va_arg` case).
  BusyBox now builds from unmodified sources after `_Pragma` support was
  added.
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
  *system C code* invokes no GCC/Clang, but the toolchain itself is
  host-bootstrapped in 0.3.6.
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
  cproc-built kernel; use the kernel/system verifiers.
- **No source trees are bundled.** Linux (GPL-2.0), musl (MIT), and BusyBox
  (GPL-2.0) are downloaded by the scripts and patched locally; their
  licenses are not changed by this project.
- **QEMU test images are minimal.** Single CPU, no modules, no persistent
  root filesystem, no networking configuration.

## Not claimed

Cproc-Linux 0.3.6 is not claimed to be a complete GCC replacement, a
drop-in replacement for GNU binutils outside the documented kernel subset,
a validated SMP/module kernel toolchain, a validated non-x86_64 toolchain,
a general-purpose hosted C environment, or a self-hosting build from source
without any host C compiler.
