# Cproc-Linux

![Cproc-Linux](assets/wordmark.svg)

**A GCC-free Linux system built on cproc + QBE — kernel 7.4-rc7, a cproc-built musl libc, and a cproc-built BusyBox, booting to a shell in QEMU.**

Cproc-Linux is a C compiler and Linux toolchain fork built on
[cproc](https://git.sr.ht/~mcf/cproc) and [QBE](https://c9x.me/compile/),
with a standalone `cpp`, custom x86_64/ELF `as`/`ld`/`ar`/`nm`/`objcopy`/
`readelf` replacements, and a bootstrap path that compiles Linux, static
musl, and BusyBox without invoking GCC or Clang for their C code. The
compiler and replacement binutils themselves are built with a host C
compiler for bootstrap.

- **Version:** `0.3.4` (`VERSION`)
- **Compiler identity:** `cproc-linux 0.3.4 (x86_64-linux-gnu) [cproc + QBE]`
- **Supported host/target:** x86_64 Linux host building x86_64 Linux systems
- **Status and limitations:** [docs/status.md](docs/status.md)

## Headline result

A single QEMU command boots a system whose kernel, libc, shell, and core
utilities were all produced by cproc/QBE:

```text
Linux version 7.4.0-rc7 (devuan@devuan)
  (cproc-linux 0.3.4 (x86_64-linux-gnu) [cproc + QBE], GNU ld 2.44)
CPROC_SYSTEM: busybox BusyBox v1.37.0 multi-call binary.
CPROC_SYSTEM: proc_version Linux version 7.4.0-rc7 ...
CPROC_SYSTEM: applets ok
CPROC_SYSTEM: RESULT OK
```

- **Linux 7.4-rc7:** 683 `CC` + 18 `HOSTCC` invocations, **0 gcc fallback,
  0 forbidden compiler calls**, boot verified in QEMU.
- **Linux 6.12.122 LTS:** 681 cproc-compiled C files (630 target + 51
  host-tool), **0 gcc fallback**, boot verified.
- **Userland:** static musl 1.2.5 (`libc.a`, 1280 objects, 218 headers) and
  BusyBox 1.37.0 (61 applets, 423 KiB static ELF), both compiled by
  cproc/QBE.
- **Boot image:** 458 KiB initramfs; BusyBox `ash` shell and applets run
  against the cproc-built musl on the cproc-built kernel.

## Quick start

Prerequisites: a POSIX shell, `make`, a host C compiler (GCC or equivalent)
to **bootstrap** the compiler/binutils sources and to build build-system
host tools (Kconfig, `gen_init_cpio`), plus `qemu-system-x86_64` for boot
tests. GCC/Clang are not used to compile the kernel, musl, or BusyBox C
code in the paths below.

```sh
# 1. Build the host toolchain (cpp, cproc, cproc-qbe, qbe, cc-cproc)
./tools/build-toolchain.sh

# 2. Build the replacement binutils (as, ld, ar, nm, objcopy, readelf)
./tools/build-binutils.sh

# 3. Run the compiler/driver self-tests
./tests/self-test.sh

# 4. Reproduce a GCC-free kernel build + QEMU boot
./tools/verify-kernel-7.4.sh      # Linux 7.4-rc7, downloads + verifies
./tools/verify-kernel.sh          # Linux 6.12.122 LTS

# 5. Build the userland and boot the full system
./tools/build-musl.sh             # static musl with cproc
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
download pinned releases into `build/src/` and check hashes where
available. Generated outputs (`build/`, `tools/cc-cproc`) are ignored by
Git.

`tools/cc-cproc --version`, `-dumpmachine`, and `-dumpversion` expose the
compiler identity expected by Linux Kbuild. See
[docs/building.md](docs/building.md) for prerequisites, environment
variables, PGO, and replacement-binutils usage.

## Verification at a glance

| Check | Result |
|---|---|
| `tests/self-test.sh` | 110 passed, 0 failed |
| cproc upstream golden `runtests` | 206/206 passed |
| QBE `tools/test.sh all` (amd64) | All is fine (85 `.ssa` cases) |
| GCC-free Linux 7.4-rc7 build + boot | 683 CC + 18 HOSTCC, 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| GCC-free Linux 6.12.122 build + boot | 681 cproc ok (630 + 51), 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| cproc-built musl | static `libc.a` + crt; hello, malloc, stdio, fork/exec, pthread, setjmp, TLS tests pass |
| cproc-built BusyBox | 61 applets, 433,088-byte static ELF, ash/applet smoke tests pass |
| Full cproc system boot | Linux 7.4-rc7 + cproc musl + cproc BusyBox: `CPROC_SYSTEM: RESULT OK` |

All kernel builds use failing fake `gcc`/`cc`/`g++`/`clang` wrappers,
`CPROC_GCC=/bin/false`, and per-file compile records; the verifiers report
zero fallbacks and zero forbidden compiler invocations.

## Known caveats

- **Kernel compatibility patches are still required.** The verifiers embed
  minimal kernel-side patches (**3 files** for each of 6.12.122 and
  7.4-rc7) for gaps cproc does not cover yet. Former hunks retired:
  inline-asm immediates now fold constant locals/objects, `_Pragma` is
  supported, `__builtin_strlen` folds, unused same-TU parameters are
  elided, QBE folds integer identities and dead branches after inlining,
  the replacement `as` assembles the kernel's
  SSE/SSSE3/AVX/AVX2/SHA crypto primitives, and native `__int128` is
  implemented (two-word value model, full arithmetic/shifts/comparisons,
  SysV ABI; 128-bit division remains unsupported). Remaining: the three
  asm immediates that are `__always_inline` parameters
  (`cpufeature.h`, `asm.h`, `nospec-branch.h`), which need deferred
  second-pass function emission; see `toolchain/cproc/doc/inline.md`.
- **7.4-rc7 produces 1,572 non-fatal `objtool` warnings** (unreachable
  instructions, sibling-call/stack-frame and UACCESS patterns) plus 11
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
- **Language gaps:** `long double` is 8-byte `double`, `_Complex` is not
  supported, and aggregate `va_arg` is limited. These match the current
  cproc frontend/QBE capabilities and are visible in the musl/BusyBox
  build patches.
- **Scope:** single-CPU (`-smp 1`), no kernel modules, x86_64 only. SMP,
  modules, other architectures, and arbitrary hosted C projects are not
  validated.

See [docs/status.md](docs/status.md) for the full scope, caveats, and
explicit non-claims.

## Repository layout

```text
README.md                 Project overview, quick start, headline results
VERSION                   Canonical project version (0.3.4)
LICENSE                   Licensing overview for the combined project
THIRD_PARTY_NOTICES.md    Upstream cproc/QBE licenses and Zehnix lineage
CHANGELOG.md              0.3.4 release notes
assets/                   SVG brand mark and wordmark
docs/                     Architecture, building, testing, status, branding, attribution
toolchain/
  cproc/                  Vendored cproc frontend + fork patches (ISC)
  qbe/                    Vendored QBE backend + fork patches (MIT)
  cpp/                    Standalone preprocessor (Zehnix-lineage cpp)
  binutils/               x86_64/ELF as, ld, ar, nm, objcopy, readelf replacements
  inc/                    Minimal freestanding headers for the Zehnix guest path
tools/                    Build/driver/kernel/userland/system scripts and patches
tests/                    Compiler/driver self-tests (110 assertions)
configs/                  Canonical kernel configs (6.12.122 baseline)
```

`tools/` includes the verification and build entry points:

- `build-toolchain.sh`, `build-binutils.sh` — bootstrap the host toolchain.
- `verify-kernel.sh`, `verify-kernel-7.4.sh` — download, patch, build, and
  boot Linux 6.12.122 / 7.4-rc7 with the GCC-free path.
- `build-musl.sh`, `musl-cc` — build static musl with cproc and compile
  userland C against it.
- `build-busybox.sh` — build static BusyBox with cproc + musl.
- `build-system.sh`, `verify-system.sh` — assemble and boot the full
  cproc kernel + musl + BusyBox system.

The generated `build/` directory (host tools, binutils, downloaded sources,
kernel outputs, musl/BusyBox, initramfs, boot logs) and the generated
`tools/cc-cproc` binary are not part of the source tree and are listed in
`.gitignore`.

## Documentation

- [docs/architecture.md](docs/architecture.md) — pipeline, components, and
  the GCC-free kernel/userland paths.
- [docs/building.md](docs/building.md) — building the toolchain, musl,
  BusyBox, kernels, initramfs, and boot tests.
- [docs/testing.md](docs/testing.md) — self-tests, upstream suites, and the
  kernel/userland verification procedure.
- [docs/status.md](docs/status.md) — supported scope, verification status,
  and known caveats.
- [docs/announcement.md](docs/announcement.md) — 0.3.4 release announcement
  and project narrative.
- [docs/branding.md](docs/branding.md) — name, tagline, palette,
  typography, mark usage, and upstream/Zehnix lineage.
- [docs/attribution.md](docs/attribution.md) — licenses and provenance.

## Attribution

Cproc-Linux is built on upstream cproc (ISC, © 2019-2026 Michael Forney; see
`toolchain/cproc/LICENSE`) and QBE (MIT, © 2015-2026 Quentin Carbonneaux; see
`toolchain/qbe/LICENSE`), with Zehnix lineage for the fork's port, standalone
`cpp`, replacement binutils, and related tools. musl is MIT-licensed and
BusyBox is GPL-2.0; both are fetched separately and patched, not bundled.
The upstream license files are preserved unchanged. See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), [LICENSE](LICENSE), and
[docs/attribution.md](docs/attribution.md).
