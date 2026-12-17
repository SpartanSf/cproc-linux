# Changelog

All notable changes to Cproc-Linux are recorded here. The project version
is tracked in `VERSION`.

## 0.3.0 — 2026-12-17

The first release that boots a complete GCC-free Linux system: a Linux
7.4-rc7 or 6.12.122 kernel, a cproc-built static musl, and a cproc-built
static BusyBox, running together in QEMU.

### Kernel support

- Linux 7.4-rc7 builds and boots with cproc/QBE: 683 `CC` + 18 `HOSTCC`
  invocations, 0 gcc fallback, `bzImage` 1,520,640 bytes, QEMU
  `CPROC_BOOT: RESULT OK`. It needs a 16-file kernel compatibility patch
  and produces 1,644 non-fatal `objtool` warnings plus 11 modpost
  warnings.
- Linux 6.12.122 LTS remains verified end-to-end: 681 cproc-compiled
  files (630 target + 51 host-tool), 0 fallbacks, `bzImage` 1,246,208
  bytes, QEMU boot OK.
- Added `tools/verify-kernel-7.4.sh`; both verifier scripts now use the
  shared toolchain, download and hash-check the kernel tarball, apply the
  compatibility patch, build, boot, and assert the result.

### Toolchain fixes folded in

- cproc: empty inner initializer `{ {} }` for incomplete arrays,
  over-aligned (>16) stack locals, `_Pragma` and MS anonymous tagged-struct
  fallbacks, `__cproc__`/kernel constructs found by 6.12/7.4.
- QBE: `foldscale` stale temporary definitions, over-aligned codegen,
  no-check `get_user`/`put_user` asm-goto lowering with `__ex_table`
  fixups, string literals emitted into non-mergeable `.rodata` (GNU ld
  merged embedded-NUL option strings).
- cpp: token-boundary preservation, macro-argument rescan/hide-set fixes
  for BusyBox struct-via-macro and `##` idioms, with a corrected
  object-like-only fallback that preserves nested macro expansion in the
  kernel.
- binutils: duplicate archive-member basenames (`ar`), integer suffixes in
  assembly immediates, long-branch layout, `cmov` condition aliases, x87
  segment prefixes (`as`/`ld`/`objcopy`).
- Upstream golden suites remain green: cproc 196/196, QBE all fine,
  self-tests 96/96.

### Userland and system

- `tools/build-musl.sh` + `tools/musl-cc`: static musl 1.2.5 built with
  cproc/QBE/replacement `as`; 1,280 objects, `libc.a`, crt files, 218
  headers. Patches cover 8-byte `long double`, one aggregate `va_arg`
  case, and x86_64 math/complex exclusions. GCC is used only to bootstrap
  the local patched build tools.
- `tools/build-busybox.sh` + `tools/busybox-cproc.config`: static BusyBox
  1.37.0 with 61 applets (433,088-byte ELF), built against the
  cproc-built musl with no GCC/Clang compiling BusyBox C.
- `tools/build-system.sh` + `tools/verify-system.sh`: bootable initramfs
  (458,240 bytes) with a BusyBox `/init`, applet self-checks, interactive
  `cproc.mode=interactive` shell, and a cproc-built `cproc-exit` helper
  for deterministic QEMU shutdown.
- Verified system boot on both Linux 7.4-rc7 and 6.12.122:
  `CPROC_SYSTEM: RESULT OK`.

### Documentation

- Recreated `docs/`, `assets/`, and release notes; README rewritten around
  the GCC-free system result, with honest caveats for remaining kernel
  patches, objtool warnings, language gaps, and bootstrap requirements.

### Version

- `VERSION` and all tool version strings bumped to `0.3.0`.

## 0.2.0 — 2026-12-17

First documented release of the Cproc-Linux 0.2.0 baseline in this
repository.

### Toolchain and components

- Forked and integrated cproc (upstream commit
  `d1c53ddf56571573a7025324c8dd5c6d547a4d1f`, ISC) with 22 modified
  upstream source/header files plus Makefile changes and new
  `asstdin.c`, `config.h`, `x86asm.h`, and `ZEHNIX-PORT.md`. The fork adds
  volatile IL emission, GNU/C23 extensions (statement expressions,
  `__label__` labels, `__auto_type`, cleanup attributes, packed/FAM/
  transparent-union handling, overflow builtins), inline asm lowering,
  kernel-oriented code generation and QBE IL extensions, and Zehnix
  guest-compatibility patches.
- Forked and integrated QBE (upstream tag `v1.3`, commit
  `c0818978acec60ebb6167fade60fb7012cbf20ca`, MIT) with the Zehnix patch
  set and later Cproc-Linux changes: `inline.c` optimization passes
  (small-function inliner, pre-SSA loop rotation, SSA peepholes,
  global-address materialization, local list scheduling), kernel-mode
  codegen controls (`QBE_CMODEL_KERNEL`, `QBE_NO_ENDBR`, `QBE_CODE16`,
  `QBE_REGPARM3`), volatile IL support, raw asm/BUG metadata/alias/weak/
  hidden/used/section emission, fixed-register markers, tailcalls, rotate
  folding, i386 backend, and added tests. The tree builds 37 compiled
  sources.
- Added the standalone Zehnix-lineage `cpp` (`toolchain/cpp/`) with its
  own command-line driver, dependency generation (`-M`/`-MM`/`-MD`/
  `-MMD`, `-MF`/`-MT`/`-MQ`/`-MP`/`-MG`, `-dM`), host/multiarch include
  search, and preprocessing fixes (including multi-line function-like
  macro invocations and `#include_next`).
- Added C x86_64/ELF replacement binutils in `toolchain/binutils/`:
  `as` (Zehnix-lineage dual-architecture AT&T x86/x86-64 ELF assembler),
  `ld` (minimal GNU-compatible ELF linker for kernel static/relocatable
  links), `ar`, `nm`, `objcopy`, and `readelf`, with minimal headers in
  `toolchain/binutils/inc/`. Version output reports GNU Binutils 2.44 for
  Linux Kconfig/Kbuild compatibility.
- Replaced the old Python wrapper with the C driver `tools/cc-cproc.c`
  (`tools/cc-cproc`), which embeds host include/lib paths at build time
  and handles GCC-dialect Kbuild flags, `-mcmodel=kernel`, `-m16`/`-m32`/
  `-m64`, `.S`/`.s` preprocessing and assembly, dependency files,
  fail-closed rejection of unsupported flags, and compiler probes without
  invoking host GCC. Optional `CPROC_FALLBACK=1` records `cproc`/
  `gcc-fallback` rows to a TSV file.
- Added build, kernel, and boot scripts: `tools/build-toolchain.sh`
  (optional PGO via `CPROC_PGO_DIR`), `tools/build-binutils.sh`,
  `tools/build-kernel.sh`, `tools/mk-initramfs.sh`, `tools/boot-qemu.sh`,
  and `tools/boot/{init,hello}.c`.
- Added captured x86_64 Linux 6.12.122 kernel configurations:
  `configs/boot-cproc.config`, `configs/cproc-tiny.config`, and
  `configs/boot-tiny.config` (GCC reference).
- Added the Cproc-Linux self-test suite (`tests/self-test.sh` plus test
  sources) covering compiler/driver regressions, inline asm, kernel
  codegen, dependency files, no-GCC assembly/preprocessing, fallback
  recording, and host-tool compile/link.

### Documentation and branding

- Added `docs/architecture.md`, `docs/building.md`, `docs/testing.md`,
  `docs/status.md`, `docs/branding.md`, and `docs/attribution.md`.
- Added `assets/wordmark.svg` and `assets/mark.svg`.
- Updated `README.md` to fix the wording around host bootstrapping and
  the directory layout, and linked all documentation.
- Updated the stale `assets/logo.svg` reference in
  `THIRD_PARTY_NOTICES.md` to `assets/mark.svg`.

### Verification at release

- Self-tests: `tests/self-test.sh` — **96 passed, 0 failed**
  (re-verified on 2026-12-17).
- Upstream cproc golden `runtests` — **196/196 passed** (re-verified on
  2026-12-17).
- QBE `tools/test.sh all` on native amd64 — **All is fine!** (re-verified
  on 2026-12-17).
- Reported GCC-free Linux 6.12.122 kernel build with
  `configs/boot-cproc.config` and failing fake `gcc`/`cc`/`g++`/`clang`
  wrappers — **681 cproc ok (630 target C + 51 host-tool C), 0
  gcc-fallback, 0 cproc errors** (as reported for 0.2.0; not re-run in
  the 2026-12-17 documentation pass).
- Reported QEMU smoke boot — **QEMU rc 33**, serial log
  **`CPROC_BOOT: RESULT OK`** (as reported for 0.2.0; not re-run in the
  2026-12-17 documentation pass).

### Known limitations

- Bootstrapping the host toolchain, replacement binutils, and initramfs
  still requires a host C compiler.
- Replacement `ld` is scoped to kernel static/relocatable links;
  host-tool final dynamic links use host GNU `ld`.
- Replacement `as`/`ld` kernel builds produce non-fatal `objtool`
  warnings and a larger `vmlinux`.
- SMP, kernel modules, and non-x86_64 architectures are not validated.
- No Linux kernel source tree is bundled; configurations target Linux
  6.12.122.
- cproc rejects `_Atomic`, `_Complex`, and `long double` in code
  generation and is not a general drop-in GCC replacement.
- GCC fallback is opt-in (`CPROC_FALLBACK=1`) and disabled by default;
  toolchain identity strings emulate GCC 5.1/Binutils 2.44 for Kbuild.

See [docs/status.md](docs/status.md) for the full scope and caveats.
