# Architecture

Cproc-Linux 0.3.5 is a fork and integration around
[cproc](https://git.sr.ht/~mcf/cproc) and [QBE](https://c9x.me/compile/),
with a standalone preprocessor, x86_64/ELF binutils replacements, and a
GCC-free path for building an x86_64 Linux kernel (both target C and native
host tools) and a static musl/BusyBox userland. The supported release
host/target is an x86_64 Linux host building x86_64 Linux systems; see [status.md](status.md) for scope and
caveats.

## Pipeline

The normal compile/link flow is:

```text
C source (.c)
  -> standalone cpp            (preprocess)
  -> cproc-qbe                (C frontend, emits QBE IL)
  -> QBE IL
  -> qbe                       (QBE backend, emits x86_64 AT&T asm)
  -> as                        (replacement ELF assembler)
  -> ELF object (.o)
  -> ld                        (linker)
  -> ELF executable / relocatable object / shared object
```

Assembly inputs (`.s`, `.S`) enter at the assembler; `.S` is preprocessed
with `-D__ASSEMBLER__=1`. Preprocessed C (`.i`) enters at `cproc-qbe`; QBE IL
(`.qbe`) enters at `qbe`.

Two drivers sit in front of this pipeline:

- **`tools/cc-cproc`** (built from `tools/cc-cproc.c`) is the GCC-dialect
  Kbuild driver. It accepts Linux Kbuild's compiler flags, rejects
  semantic-looking unsupported flags rather than silently ignoring them,
  handles `-mcmodel=kernel`, `-m16`/`-m32`/`-m64`, `.S`/`.s` preprocessing
  and assembly, dependency files, and compiler probes. For C sources it
  invokes `build/bin/cproc`; for assembly inputs it runs the standalone
  `cpp` and replacement `as` directly. It sets `QBE_NO_ENDBR=1`, sets
  `QBE_CMODEL_KERNEL=1` for `-mcmodel=kernel`, and sets
  `QBE_CODE16`/`QBE_REGPARM3` for `-m16`.
- **`build/bin/cproc`** is the cproc driver (`toolchain/cproc/driver.c`). It
  orchestrates the preprocess, compile, codegen, assemble, and link stages
  for C sources and links host executables using the generated host
  configuration.

### Host and guest configurations

The vendored `toolchain/cproc/config.h` is the hand-written Zehnix guest
configuration (`x86_64-zehnix`, `/bin/cpp`, `/bin/qbe`, `/bin/cproc-as`,
`/bin/ld` with the guest linker script). It is left untouched by host
builds. `tools/build-toolchain.sh` generates a host configuration from
`tools/config.h.in` into `build/obj/cproc/config.h` and compiles the cproc
driver with `CPROC_HOST_CONFIG_PATH` pointing at it. That host config
contains the discovered host include/library paths, GCC-compatible
predefined macros (`__GNUC__=5`, `__GNUC_MINOR__=1`, `__STDC_VERSION__=201112L`,
`__STDC_HOSTED__=0`, x86_64/LP64 and Linux definitions), and the host
start/end files and linker command (`-l :crt1.o`, `-l :crti.o`,
`-l :crtbegin.o`, ..., `-l c`, `-l :crtend.o`, `-l :crtn.o`).

Because the host configuration is generated at build time, the driver and
`cc-cproc` can answer `--version`, `-dumpmachine`, `-dumpversion`,
`-dM -E`, and `-print-file-name=` queries without executing host GCC.
`-dumpmachine` reports `x86_64-linux-gnu`, `-dumpversion` reports `5.1.0`
for Kbuild's GCC probe, and the wrapper identity is
`cproc-linux 0.3.5 (x86_64-linux-gnu) [cproc + QBE]`.

## Components

### Standalone `cpp` (`toolchain/cpp/`)

`cpp.c` is the Zehnix-lineage C preprocessor (no `main` of its own);
`cpp_main.c` provides the standalone `cpp` command-line driver. The host
build compiles both into `build/bin/cpp`.

Implemented behavior includes macro expansion (including function-like
macro invocations whose `(` is on the next source line), conditionals
including `#elif`/`#elifdef`/`#elifndef`, `#error`, `#warning`, ignored
`#pragma`, `#include_next`, and `__has_include()` in `#if`.
`__FILE__`/`__LINE__` are expanded dynamically. The driver accepts
`-I/-D/-U/-include/-isystem/-idirafter/-iquote/-nostdinc`, `-o`, input
files or `-` (stdin is copied to a private temporary file), `-m32`/`-m64`,
`-funsigned-char`/`-fsigned-char`/`-fshort-wchar`, and
`-x assembler-with-cpp`. It also implements dependency generation:
`-M`, `-MM`, `-MD`, `-MMD`, `-MF`, `-MT`, `-MQ`, `-MP`, `-MG`, with
system-header filtering for the `-MM`/`-MMD` variants, and `-dM` macro
dumps.

Default system include search is `/usr/include` (with the host's
multiarch include directory, e.g. `/usr/include/x86_64-linux-gnu`,
inserted before it when present at build time). `ZEHNIX_CPP_SYSINC`
overrides the system include directory. The preprocessor defines
`__ZEHNIX__`.

### cproc frontend (`toolchain/cproc/`)

Vendored from upstream cproc commit
`d1c53ddf56571573a7025324c8dd5c6d547a4d1f` (2026-06-01) and extended by
the Zehnix port and later Cproc-Linux changes. The host build produces the
driver `build/bin/cproc` and the frontend `build/bin/cproc-qbe`.
`cproc-qbe` consumes C (after preprocessing) and emits QBE IL with
`-t x86_64-sysv`; it also supports `-o FILE` and writing to stdout for
upstream `runtests`.

The fork adds 22 modified upstream source/header files plus modifications
to the `Makefile`, and adds `asstdin.c`, `config.h`, `x86asm.h`, and
`ZEHNIX-PORT.md`. The full patch/lineage notes are in
[toolchain/cproc/ZEHNIX-PORT.md](../toolchain/cproc/ZEHNIX-PORT.md).
Highlights relevant to the kernel build:

- volatile loads/stores in the frontend and QBE IL;
- GNU statement expressions, `__label__` block-scoped labels, `__auto_type`,
  cleanup attributes, packed/transparent-union/flexible-array-member
  handling, C23 attributes and keyword spellings, overflow builtins, and
  various GNU attributes;
- native `__int128` (16-byte two-word value model, arithmetic, shifts,
  comparisons, SysV register ABI; division/float conversions unsupported);
- inline asm lowering shared with QBE through `x86asm.h`, including
  kernel-oriented ops, barriers, raw top-level asm, BUG metadata, and
  usercopy/put-user patterns;
- kernel code generation support (kernel code model, no-SSE, stack/frame
  handling, fixed-register constraints, tail calls) driven by QBE IL
  extensions and environment controls;
- Zehnix guest compatibility patches (`_USERLAND` guards, portable
  `strtod`, fork/exec spawning, `asstdin.c` stdin wrapper).

Upstream `test/` is preserved. The upstream golden suite runs against
`cproc-qbe`; see [testing.md](testing.md).

### QBE backend (`toolchain/qbe/`)

Vendored from QBE tag `v1.3` (commit
`c0818978acec60ebb6167fade60fb7012cbf20ca`, 2026-05-12) with the original
Zehnix patches (volatile IL loads/stores, an i386 backend, guest-build
`_USERLAND` compatibility, and associated fixes) plus later Cproc-Linux
changes.

Per [toolchain/qbe/ZEHNIX-PORT.md](../toolchain/qbe/ZEHNIX-PORT.md), the
fork modifies 28 upstream files and adds `inline.c`, `x86asm.h`,
`config.h`, the `i386/` backend files, and additional tests under
`test/`. `make -s src` lists 37 compiled sources. Notable additions:

- `inline.c` passes: small-function inliner, pre-SSA loop rotation,
  small SSA peepholes before GCM/isel, global-address materialization
  feeding `Oadd`, and local list scheduling after GCM;
- amd64 kernel-mode codegen (`QBE_CMODEL_KERNEL`) for kernel stack/frame
  and call handling, CET `endbr64` suppression (`QBE_NO_ENDBR`), and
  `-m16`-oriented codegen controls (`QBE_CODE16`, `QBE_REGPARM3`);
- QBE IL additions for volatile accesses, raw asm, BUG metadata, alias /
  weak / hidden / used / section emission, fixed-register markers,
  barriers, kernel memory-operation lowering, tail calls, rotate folding,
  and kernel load/address operations;
- the i386 backend and retained arm64/rv64 backends.

Only the amd64/x86_64 Linux path is validated for this release; arm64 and
rv64 remain in the tree but other architectures are not validated for the
GCC-free kernel path. See [status.md](status.md).

### Replacement binutils (`toolchain/binutils/`)

Six self-contained C programs replace the corresponding GNU binutils tools
for the kernel build. They deliberately print GNU Binutils 2.44-compatible
`--version` strings so Linux Kconfig and linker-version probes parse them.

| Tool | Source | Role and supported subset |
|---|---|---|
| `as` | `as.c` | Zehnix-lineage dual-architecture AT&T x86/x86-64 ELF assembler. Handles ELF32/ELF64, `.macro`/conditionals and GAS control directives, sections, weak/hidden/alias symbols, data directives, `.incbin`, relocations, RISC-V opt-in plumbing, and GAS compatibility options. Also encodes the SSE2/SSSE3/SSE4.1/AVX/AVX2/SHA crypto subset used by the kernel (packed integer, shuffles, shifts, VEX/EVEX forms), with GAS-compatible 2/3-byte VEX selection. Invoked with `--32`/`--64`. |
| `ld` | `ld.c` | Minimal GNU-compatible ELF linker for x86-64/i386: `-r` relocatable links, normal and GNU thin archives, `--whole-archive`/`--start-group`, linker scripts (`SECTIONS`, `PHDRS`, `ENTRY`, `PROVIDE`, `VERSION`, `ASSERT`, `KEEP`/`SORT`, assignments), `ET_EXEC` and `ET_DYN`/`-shared`/`-pie` with dynamic sections, `--build-id=sha1`, `--emit-relocs`, `--strip-debug`, `--no-undefined`, `-Bsymbolic`, `-soname`, `-z max-page-size=`/`noexecstack`, `--orphan-handling`. |
| `ar` | `ar.c` | Minimal `ar` supporting classic and GNU thin archives and the kernel Kbuild operations (`cDPrST`, `mPiT`, `t/x/p/d/s`), flattening nested thin archives. |
| `nm` | `nm.c` | Minimal `nm` for ELF32/ELF64 objects, executables, shared objects, and archives; options used by Kbuild (`-n/-v`, `-S`, `-u`, `-D`, `-p`, `-r`, `-g`, `--defined-only`, `-t`, `-A/-o`). |
| `objcopy` | `objcopy.c` | Minimal `objcopy` for ELF32/ELF64: `-O binary`, `-R`, `-j`, `--set-section-flags`, `-S`, `--strip-debug`. |
| `readelf` | `readelf.c` | Minimal `readelf` with the kernel-build requirement `-rW` plus basic `-h`, `-S`, `-l`, `-d`, `-s`, `-V` output. |

Minimal headers for these sources live in `toolchain/binutils/inc/`
(`sys/elf.h`, `sys/packed.h`, `zehnix.h`). `toolchain/inc/` holds a
separate set of Zehnix guest freestanding headers (`limits.h`, `stdarg.h`,
`stdbool.h`, `stddef.h`, `stdint.h`).

`tools/build-binutils.sh` builds all six into `build/binutils/bin/` and
creates `build/binutils/path/` with symlinks for `as`, `ar`, `nm`,
`objcopy`, and `readelf` — intentionally **not** `ld`. The replacement
`ld` is scoped to the kernel's static/relocatable target links, which
`tools/build-kernel.sh` drives by passing `LD=build/binutils/bin/ld`.
Host-tool final dynamic links continue to use the host GNU `ld` through the
generated cproc host configuration.

## GCC-free Linux kernel build path

`tools/build-kernel.sh <kernel-tree> [make arguments...]` configures and
builds a separate Linux kernel tree without invoking host GCC, after the
host toolchain and replacement binutils have been bootstrapped. It runs:

```text
make -C <kernel-tree> ARCH=x86_64 \
  CC=tools/cc-cproc HOSTCC=tools/cc-cproc \
  HOSTCFLAGS="-D__GNUC__=4 -D__GNUC_MINOR__=2 -D__GNUC_PATCHLEVEL__=0" \
  LD=build/binutils/bin/ld AR=... NM=... OBJCOPY=... READELF=... \
  -j<jobs> <make arguments...>
```

with `PATH` prepended by `build/binutils/path/` and `CPROC_AS` set to
`build/binutils/bin/as` when the replacement tools exist. Key details:

- **Target C** is compiled by `tools/cc-cproc` → `build/bin/cproc` →
  `build/bin/cproc-qbe` → `build/bin/qbe` → replacement `as`, with
  `-mcmodel=kernel`, `-mno-sse`, `-fno-pie` and the fork's kernel codegen.
- **Host-tool C** (kernel scripts, kconfig, etc.) is also compiled by
  `tools/cc-cproc` (`HOSTCC=...`). It uses host glibc headers under the
  GCC-4.2 compatibility view selected by `HOSTCFLAGS`
  (`-D__GNUC__=4 -D__GNUC_MINOR__=2 -D__GNUC_PATCHLEVEL__=0`), while its
  final dynamic linking uses the host GNU `ld` and host startfiles/libc
  from the generated cproc configuration.
- **Target final links** use the replacement `ld` supplied as `LD=...` to
  kbuild; `ar`, `nm`, `objcopy`, and `readelf` come from the replacement
  set via both explicit make variables and `PATH`.
- **No accidental GCC fallback.** `cc-cproc` never invokes GCC unless
  `CPROC_FALLBACK=1` is explicitly set. `tools/build-kernel.sh` sets
  `CPROC_GCC=/bin/false` by default and does not enable fallback, so
  compiler probes and fallback paths cannot silently call GCC. The 0.3.5
  verification additionally used failing fake `gcc`/`cc`/`g++`/`clang`
  wrappers on `PATH` and a required `CPROC_RECORD` TSV: every row must be
  `cproc ok`, with zero `cproc error`, `gcc-fallback`, or malformed rows,
  and an empty fake-wrapper log.
- **Kconfig compatibility.** `configs/boot-cproc.config` and
  `configs/cproc-tiny.config` record cproc's GCC-compatible identity and
  GCC-5.1-compatible `CONFIG_CC_IS_GCC=y`/`CONFIG_CC_VERSION_TEXT`, and
  `CONFIG_AS_IS_GNU=y`/`CONFIG_LD_IS_BFD=y` with Binutils 2.44 version
  numbers, because the replacement tools present that interface to Linux
  Kbuild. This is a compatibility shim, not a claim that GCC was invoked.

## GCC-free userland and system path

On top of the kernel path, the same compiler pipeline builds a complete
minimal system:

```text
musl 1.2.5 C sources
  -> build/bin/cpp -> build/bin/cproc-qbe -> build/bin/qbe
  -> replacement as -> ar -> libc.a/crt*.o

BusyBox 1.37.0 C sources
  -> build/bin/cpp -> build/bin/cproc-qbe -> build/bin/qbe
  -> replacement as -> host GNU ld (static link with musl)

tools/system/exitqemu.c
  -> tools/musl-cc -> static helper using isa-debug-exit

initramfs = BusyBox root + /init + /sbin/cproc-exit
  -> boot with the cproc-built kernel in QEMU
```

- `tools/build-musl.sh` builds static musl with the shared toolchain and
  installs headers, `libc.a`, and crt objects into `build/musl/`. It
  verifies the pinned musl release tarball's SHA-256 before extraction and
  applies a small compatibility patch (`tools/patches/musl-cproc.patch`)
  for cproc's musl-mode 8-byte `long double`, one aggregate `va_arg` case,
  and x86_64 math/complex exclusions. `tools/verify-musl.sh` then runs the
  `tests/musl` suite (argc/argv, environment, malloc, stdio, qsort, file
  I/O, stat, errno, setjmp, fork/waitpid, execl, pthread, TLS).
- `tools/musl-cc` is the userland compiler driver: cpp -> cproc-qbe -> qbe
  -> replacement `as` -> host GNU `ld`, with musl headers/crt/libc. It
  invokes no GCC/Clang for C compilation.
- `tools/build-busybox.sh` builds BusyBox statically against the
  cproc-built musl from unmodified sources (`_Pragma` is handled by the
  compiler now). BusyBox's Kconfig host tools are the only
  host-compiler-built pieces.
- `tools/build-system.sh` stages an initramfs (sorted paths, `cpio
  --reproducible`) and `tools/verify-system.sh` boots it. `/init` mounts
  proc/sys/devtmpfs, runs applet checks, prints
  `CPROC_SYSTEM: RESULT OK`, and exits QEMU through the cproc-built
  `cproc-exit` helper; with `cproc.mode=interactive` it execs `ash`.

In the default host/kernel mode `long double` is 16-byte and initialized
values are rejected at codegen; musl mode maps it to 8-byte `double`
(not x86-64 80-bit). `_Complex` is excluded, and TLS-using user objects are
assembled with host `as`; see [status.md](status.md) for the userland
caveats. The toolchain fixes needed by musl and BusyBox (cpp macro
rescan/hide-set, `.rodata` merge semantics, duplicate archive members) are
folded into `toolchain/` and archived under `tools/patches/folded/`.

## Kernels, configs, and boot test

No Linux kernel source tree is bundled in the repository. `configs/`
contains three captured x86_64 6.12.122 kernel configurations:

- `configs/boot-cproc.config` — the canonical boot configuration used for
  the GCC-free kernel build and QEMU smoke test (initrd enabled, SMP and
  modules disabled, `PREEMPT_NONE`, `DEBUG_INFO_NONE`, `OBJTOOL` enabled).
- `configs/cproc-tiny.config` — a smaller cproc-generated configuration
  without initrd/printk/multiuser features.
- `configs/boot-tiny.config` — a captured host-GCC 14.2.0 reference
  configuration.

`tools/verify-kernel.sh` and `tools/verify-kernel-7.4.sh` download the
unmodified kernel tarballs (SHA-256 pinned; the compatibility patch files
are empty slots), run `olddefconfig`, build `bzImage`, and boot it. Linux
6.12.122 and 7.4-rc7 need no kernel source patches with the current
toolchain. The 6.12.122 manual path remains available through
`tools/build-kernel.sh`. `QEMU_CPU=<model>` selects a QEMU CPU model, and
`CPROC_SIMD_CHECK=1` adds the `tests/asm_kernel_simd.sh` digest check.

`tools/mk-initramfs.sh` builds a legacy glibc-static smoke initramfs from
`tools/boot/init.c` and `tools/boot/hello.c`; `tools/build-system.sh`
builds the cproc userland initramfs from BusyBox plus `/init`. `tools/boot-qemu.sh` boots
the `bzImage` in `qemu-system-x86_64` with that initramfs; `init` runs
userspace sanity checks (console, `/proc`, `/sys`, tmpfs, mmap, malloc,
pipes, fork/waitpid, execve, timers, file I/O), prints
`CPROC_BOOT: RESULT OK`, and exits QEMU through `isa-debug-exit` so the
host QEMU status is 33 while the harness reports success. See
[building.md](building.md) and [testing.md](testing.md).

## Directory layout

```text
toolchain/cproc/     Vendored cproc frontend/driver + fork patches + upstream tests
toolchain/qbe/       Vendored QBE backend + fork patches + upstream/fork tests
toolchain/cpp/       Standalone preprocessor (Zehnix-lineage cpp + CLI)
toolchain/binutils/  Replacement as, ld, ar, nm, objcopy, readelf + minimal headers
toolchain/inc/       Zehnix guest freestanding headers
tools/system/        Small C helpers built with tools/musl-cc (QEMU exit)
tools/               Build scripts, cc-cproc.c, kernel/userland/system scripts, patches
tests/               Cproc-Linux self-test sources and self-test.sh
configs/             Captured x86_64 Linux 6.12.122 kernel configurations
docs/                Project documentation
assets/              SVG wordmark and mark
```

Generated outputs (`build/`, including host binaries, replacement binutils,
initramfs, boot logs, and optional kernel build outputs, plus the generated
`tools/cc-cproc` binary) are ignored by Git.
