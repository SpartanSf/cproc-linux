# Cproc-Linux

![Cproc-Linux](assets/wordmark.svg)

**A compact, self-contained C toolchain and Linux system built on cproc + QBE — unmodified Linux 7.4-rc7 or 6.12.122, cproc-built musl libc, and cproc-built BusyBox, booting to a shell in QEMU.**

Cproc-Linux is a C compiler and Linux toolchain fork built on
[cproc](https://git.sr.ht/~mcf/cproc) and [QBE](https://c9x.me/compile/),
with a standalone `cpp`, custom x86_64/ELF `as`/`ld`/`ar`/`nm`/`objcopy`/
`readelf` replacements, and a bootstrap path that compiles unmodified
Linux, static musl, and BusyBox without invoking GCC or Clang for their C
code. No kernel source patches are needed for the verified kernels. The
compiler and replacement binutils themselves are built with a host C
compiler for bootstrap.

- **Version:** `0.3.6` (`VERSION`)
- **Compiler identity:** `cproc-linux 0.3.6 (x86_64-linux-gnu) [cproc + QBE]`
- **Supported host/target:** x86_64 Linux host building x86_64 Linux systems
- **Status and limitations:** [docs/status.md](docs/status.md)

## Headline result

A single QEMU command boots a system whose kernel, libc, shell, and core
utilities were all produced by cproc/QBE:

```text
Linux version 7.4.0-rc7 (devuan@devuan)
  (cproc-linux 0.3.6 (x86_64-linux-gnu) [cproc + QBE], GNU ld 2.44)
CPROC_SYSTEM: busybox BusyBox v1.37.0 multi-call binary.
CPROC_SYSTEM: proc_version Linux version 7.4.0-rc7 ...
CPROC_SYSTEM: applets ok
CPROC_SYSTEM: RESULT OK
```

- **Linux 7.4-rc7:** 683 `CC` + 18 `HOSTCC` invocations, **0 gcc fallback,
  0 forbidden compiler calls**, boot verified in QEMU.
- **Linux 6.12.122 LTS:** 681 cproc-compiled C files (630 target + 51
  host-tool), **0 gcc fallback**, boot verified.
- **Userland:** static musl 1.2.5 (`libc.a`, 1280 objects, 218 headers) with
  a 7-test `tests/musl` suite, and BusyBox 1.37.0 (61 applets,
  433,112-byte / 423 KiB static ELF), both compiled by cproc/QBE.
- **Boot image:** 454,144-byte (443.5 KiB) initramfs; BusyBox `ash` shell
  and applets run against the cproc-built musl on the cproc-built kernel.

## Quick start

Prerequisites: a POSIX shell with standard Unix utilities, `make`, a host
C compiler (GCC or equivalent) to **bootstrap** the compiler/binutils
sources and to build build-system host tools (Kconfig, `gen_init_cpio`),
plus `qemu-system-x86_64` for boot tests. The kernel verifiers build static
smoke binaries, so the host compiler must be able to link `-static` (install
a static host libc); `HOSTCC` (or `HOST_CC`) selects it. GCC/Clang are not
used to compile the kernel, musl, or BusyBox C code in the paths below.

```sh
# 1. Build the host toolchain (cpp, cproc, cproc-qbe, qbe, cc-cproc)
./tools/build-toolchain.sh

# 2. Build the replacement binutils (as, ld, ar, nm, objcopy, readelf)
./tools/build-binutils.sh

# 3. Run the compiler/driver self-tests
./tests/self-test.sh

# 4. Reproduce a cproc-built kernel + QEMU boot
./tools/verify-kernel-7.4.sh      # Linux 7.4-rc7, downloads + verifies
./tools/verify-kernel.sh          # Linux 6.12.122 LTS

# 5. Build the userland and boot the full system
./tools/build-musl.sh             # static musl with cproc
./tools/verify-musl.sh            # tests/musl userland suite
./tools/build-busybox.sh          # static BusyBox with cproc + musl
./tools/build-system.sh           # initramfs: BusyBox + /init
./tools/verify-system.sh          # QEMU boot, CPROC_SYSTEM: RESULT OK
```

To explore the system interactively, add `cproc.mode=interactive` to the
kernel command line (the init script then execs `/bin/sh` instead of
running the self-checks and powering off):

```sh
qemu-system-x86_64 -machine pc -m 512M -smp 1 -no-reboot \
  -kernel build/src/linux-7.4-rc7/arch/x86/boot/bzImage \
  -initrd build/system/initramfs.cpio \
  -append "console=ttyS0 loglevel=7 cproc.mode=interactive" \
  -display none -serial stdio -monitor none
```

No Linux, musl, or BusyBox source tree is bundled. The verifier scripts
download pinned releases into `build/src/`, verify their pinned SHA-256
values (official URLs with documented byte-identical mirror fallback), and
extract only after the hash check passes. Generated outputs (`build/`,
`tools/cc-cproc`) are ignored by Git.

`tools/cc-cproc --version`, `-dumpmachine`, and `-dumpversion` expose the
compiler identity expected by Linux Kbuild. See
[docs/building.md](docs/building.md) for prerequisites, environment
variables, PGO, and replacement-binutils usage.

## Demos, CI, and releases

- **No-compiler container demo:** `tools/container/run.sh` builds Linux
  6.12.122 and 7.4-rc7 inside a Debian image that has no compiler
  executables (the toolchain is prebuilt in a separate builder stage),
  then boots both kernels on the host. See
  [tools/container/README.md](tools/container/README.md).
- **CI:** `ci/check.sh --fast` builds the toolchain and replacement
  binutils, then runs the self-tests, cproc golden suite, and QBE suite
  without QEMU. `ci/check.sh --kernel 6.12.122 --boot` (or `--all`) runs
  the repository verifiers on a fresh checkout. GitHub Actions and
  Codeberg/Forgejo examples are in [`.github/workflows/ci.yml`](.github/workflows/ci.yml)
  and [`.forgejo/workflows/ci.yml`](.forgejo/workflows/ci.yml); see
  [ci/README.md](ci/README.md).
- **Release archive:** `tools/make-release.sh` writes a versioned source
  tarball, SHA-256 file, and manifest under `dist/`, refusing a dirty tree
  unless `--allow-dirty` is given. It never publishes. See
  [DEMO.md](DEMO.md).

Bootstrap still needs a host C compiler: only the kernel, musl, and BusyBox
C code are compiled without GCC or Clang.

## Compiling Linux with Cproc-Linux

Cproc-Linux compiles the kernel's target C, its native host tools, and
assembly with cproc/QBE plus the replacement `as`/`ld`. A host C compiler is
needed only once to bootstrap the compiler and binutils binaries themselves
(and to build Kbuild's Kconfig host tools); it is not used for kernel C.

### Recommended: one-command build + boot

After building the toolchain and binutils:

```sh
./tools/verify-kernel-7.4.sh     # Linux 7.4-rc7
./tools/verify-kernel.sh         # Linux 6.12.122 LTS
```

Each verifier:

1. downloads the pinned kernel tarball into `build/src/` and verifies its
   SHA-256;
2. extracts a fresh tree, applies the baseline config, and runs
   `olddefconfig` (the 7.4 script also disables `CONFIG_CRC_OPTIMIZATIONS`,
   which the current cproc/QBE path does not build);
3. builds with `CC=HOSTCC=tools/cc-cproc`, failing fake
   `gcc`/`cc`/`g++`/`clang` wrappers in `PATH`, and
   `CPROC_GCC=/bin/false`;
4. requires a per-file compile record with zero errors and zero
   fallbacks, builds a static smoke initramfs, and boots it in QEMU.

The image is left at
`build/src/linux-7.4-rc7/arch/x86/boot/bzImage` (or the 6.12 path) and the
run summary at `build/linux74-work/verify-kernel-7.4-summary.txt` (or
`build/kernel-verify-summary.txt`).

### Manual build of a Linux tree

The tested manual path is Linux 6.12.x. Linux 7.4-rc7 needs the Kconfig
GCC-version probe spoofed, which `tools/verify-kernel-7.4.sh` handles; use
that script for 7.4 rather than this manual path.

```sh
# 0. Build the host toolchain and replacement binutils once
./tools/build-toolchain.sh
./tools/build-binutils.sh

# 1. Get a tree and start from the baseline configuration
tar -xJf build/src/linux-6.12.122.tar.xz -C build/src
KERNEL=$PWD/build/src/linux-6.12.122
make -C "$KERNEL" ARCH=x86_64 mrproper
cp configs/boot-cproc.config "$KERNEL/.config"

# 2. Configure and build with the cproc driver
./tools/build-kernel.sh "$KERNEL" olddefconfig bzImage

# Result:
ls -l "$KERNEL/arch/x86/boot/bzImage" "$KERNEL/vmlinux"
```

`tools/build-kernel.sh` passes `ARCH=x86_64`, `CC=HOSTCC=$PWD/tools/cc-cproc`,
`LD=$PWD/build/binutils/bin/ld`, the replacement
`AR/NM/OBJCOPY/READELF`, and the replacement `as` through `CPROC_AS`. It
passes `HOSTCFLAGS=-D__GNUC__=4 -D__GNUC_MINOR__=2
-D__GNUC_PATCHLEVEL__=0` for the glibc host-tool header view and defaults
`CPROC_GCC=/bin/false`, so an accidental fallback fails loudly. Override
`JOBS` for parallelism and `HOSTCFLAGS` only if you know the host headers
need it.

No kernel source patch is applied for the verified trees. The compatibility
patch files under `tools/patches/kernel-*.patch` are empty slots for future
issues.

### Boot the kernel you built

The quickest boot test uses the project's static smoke initramfs:

```sh
LINUX_SRC="$KERNEL" ./tools/mk-initramfs.sh
./tools/boot-qemu.sh "$KERNEL/arch/x86/boot/bzImage" mykernel 90
```

The harness writes `build/boot-mykernel.log` and `.rc`, and succeeds when
the serial log contains `CPROC_BOOT: RESULT OK`. To boot the full
cproc-built BusyBox userland instead, build `musl`/BusyBox/system as in the
quick start and use `tools/verify-system.sh`, or pass `cproc.mode=interactive`
on the QEMU command line for a shell.

### Kernel build notes

- The shipped configuration is deliberately small: x86_64, single CPU,
  no loadable modules, no networking. SMP, modules, and other architectures
  are not validated.
- Other kernel versions may need new config symbols, compiler features, or
  build-script adjustments. The verified targets are Linux 6.12.122 and
  7.4-rc7.
- 7.4-rc7 currently produces non-fatal `objtool`/modpost warnings; the
  kernel links and boots, but warning-clean codegen is still work in
  progress.
- The build invokes no GCC/Clang for kernel or userland C, but is not bootstrap-free: cproc/QBE/cpp/binutils and
  Kbuild host tools are compiled by the host C compiler selected with
  `HOSTCC`.

## Verification at a glance

| Check | Result |
|---|---|
| `tests/self-test.sh` | 205 passed, 0 failed |
| cproc upstream golden `runtests` | 213/213 passed |
| QBE `tools/test.sh all` (amd64) | All is fine (93 `.ssa` cases) |
| cproc-built Linux 7.4-rc7 build + boot | 683 CC + 18 HOSTCC, 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| cproc-built Linux 6.12.122 build + boot | 681 cproc ok (630 + 51), 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| cproc-built musl | static `libc.a` + crt; `tests/musl` 7/7 (args/env, malloc, stdio, qsort, file I/O, stat, errno, setjmp, fork/exec, pthread, TLS) |
| cproc-built BusyBox | 61 applets, 433,112-byte static ELF, ash/applet smoke tests pass |
| Full cproc system boot | Linux 7.4-rc7 + cproc musl + cproc BusyBox: `CPROC_SYSTEM: RESULT OK` |

All kernel builds use failing fake `gcc`/`cc`/`g++`/`clang` wrappers,
`CPROC_GCC=/bin/false`, and per-file compile records; the verifiers report
zero fallbacks and zero forbidden compiler invocations.

## Known caveats

- **No kernel source patches are needed for the verified kernels.** Linux
  6.12.122 and 7.4-rc7 build from unmodified tarballs (the compatibility
  patch files are empty). Everything once patched is now handled by the
  toolchain: constant-parameter `__always_inline` expansion for asm
  immediates, `__int128`, `_Pragma`, `__builtin_strlen`, dead-argument
  elision, post-inline branch folding, and SSE/SSSE3/AVX/AVX2/SHA
  assembly. The frontend inlining mechanism has documented boundaries
  (e.g. scalar returns up to 8 bytes, no shared static locals across
  expansions) in `toolchain/cproc/doc/inline.md`.
- **7.4-rc7 produces 1,753 non-fatal `objtool` warnings** (unreachable
  instructions, sibling-call/stack-frame and UACCESS patterns) plus 13
  modpost section-mismatch warnings and 0 compiler warnings. The kernel
  links and boots; the warnings are not yet clean.
- **Bootstrap still needs a host C compiler** for the toolchain/binutils
  sources and build-system host tools. The kernel/musl/BusyBox C code
  themselves are compiled without GCC/Clang.
- **Userland link uses host GNU `ld`.** Static userland executables link
  with host GNU `ld`; the replacement `ld` is scoped to kernel
  static/relocatable links. Replacement `as` currently lacks TLS
  relocations, so TLS-using user objects need host `as` (`musl-cc` handles
  the tested paths).
- **Language gaps:** in the default host/kernel mode `long double` is
  16-byte and initialized `long double` values are rejected at codegen;
  musl mode (`CPROC_MUSL_PREFIX`) maps `long double` to 8-byte `double`.
  `_Complex` is not supported, and aggregate `va_arg` is limited. These
  match the current cproc frontend/QBE capabilities and are visible in the
  musl/BusyBox build patches.
- **Scope:** single-CPU (`-smp 1`), no kernel modules, x86_64 only. SMP,
  modules, other architectures, and arbitrary hosted C projects are not
  validated.

See [docs/status.md](docs/status.md) for the full scope, caveats, and
explicit non-claims.

## Repository layout

```text
README.md                 Project overview, quick start, headline results
DEMO.md                   Demo, CI, and release checklist pointers
VERSION                   Canonical project version (0.3.6)
LICENSE                   Licensing overview for the combined project
THIRD_PARTY_NOTICES.md    Upstream cproc/QBE licenses and fork lineage
CHANGELOG.md              0.3.6 release notes
assets/                   SVG brand mark and wordmark
docs/                     Architecture, building, testing, status, branding, attribution
ci/                       Provider-neutral CI entry point + forge examples
toolchain/
  cproc/                  Vendored cproc frontend + fork patches (ISC)
  qbe/                    Vendored QBE backend + fork patches (MIT)
  cpp/                    Standalone preprocessor (fork lineage cpp)
  binutils/               x86_64/ELF as, ld, ar, nm, objcopy, readelf replacements
  inc/                    Minimal freestanding headers for the guest path
tools/                    Build/driver/kernel/userland/system scripts and patches
  container/              No-compiler Debian image demo (Dockerfile + README)
  make-release.sh         Versioned source archive, SHA-256, manifest
tests/                    Compiler/driver self-tests (205 assertions)
tests/musl/               musl userland test programs (verify-musl.sh)
configs/                  Canonical kernel configs (6.12.122 baseline)
```

`tools/` includes the verification and build entry points:

- `build-toolchain.sh`, `build-binutils.sh` — bootstrap the host toolchain.
- `verify-kernel.sh`, `verify-kernel-7.4.sh` — download, build, and boot
  unmodified Linux 6.12.122 / 7.4-rc7 with the cproc toolchain.
- `fetch-verified.sh` — SHA-256-checked release download helper.
- `build-musl.sh`, `musl-cc`, `verify-musl.sh` — build static musl with
  cproc and compile/run the `tests/musl` userland suite.
- `build-busybox.sh` — build static BusyBox with cproc + musl.
- `build-system.sh`, `verify-system.sh` — assemble and boot the full
  cproc kernel + musl + BusyBox system.
- `container/` — no-compiler Debian image demo for both verified kernels.
- `make-release.sh` — versioned source archive, SHA-256, and manifest
  (manual publish only).

The generated `build/` directory (host tools, binutils, downloaded sources,
kernel outputs, musl/BusyBox, initramfs, boot logs) and the generated
`tools/cc-cproc` binary are not part of the source tree and are listed in
`.gitignore`.

## Documentation

- [DEMO.md](DEMO.md) — container demo, CI, and release-script pointers.
- [docs/architecture.md](docs/architecture.md) — pipeline, components, and
  the kernel and userland build paths.
- [docs/building.md](docs/building.md) — building the toolchain, musl,
  BusyBox, kernels, initramfs, and boot tests.
- [docs/testing.md](docs/testing.md) — self-tests, upstream suites, and the
  kernel/userland verification procedure.
- [docs/status.md](docs/status.md) — supported scope, verification status,
  and known caveats.
- [docs/announcement.md](docs/announcement.md) — 0.3.6 release announcement
  and project narrative.
- [docs/branding.md](docs/branding.md) — name, tagline, palette,
  typography, mark usage, and upstream/fork lineage.
- [docs/attribution.md](docs/attribution.md) — licenses and provenance.

## Attribution

Cproc-Linux is built on upstream cproc (ISC, © 2019-2026 Michael Forney; see
`toolchain/cproc/LICENSE`) and QBE (MIT, © 2015-2026 Quentin Carbonneaux; see
`toolchain/qbe/LICENSE`), with the standalone `cpp`, replacement binutils, and related tools as part
of this project. See [LICENSE](LICENSE) and
[docs/attribution.md](docs/attribution.md). musl is MIT-licensed and BusyBox is GPL-2.0; both are
fetched separately from official release URLs with pinned SHA-256 checks
(musl with a small compatibility patch), not bundled.
The upstream license files are preserved unchanged. See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), [LICENSE](LICENSE), and
[docs/attribution.md](docs/attribution.md).
