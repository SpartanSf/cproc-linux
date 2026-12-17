# Cproc-Linux

![Cproc-Linux](assets/wordmark.svg)

**A host-bootstrapped C compiler and Linux toolchain fork built on cproc + QBE — with a standalone `cpp`, custom x86_64/ELF binutils replacements, and a GCC-free Linux kernel build path.**

Cproc-Linux is a C compiler/toolchain fork built on [cproc](https://git.sr.ht/~mcf/cproc)
and [QBE](https://c9x.me/compile/), with a standalone `cpp`, custom x86_64/ELF
`as`/`ld`/`ar`/`nm`/`objcopy`/`readelf` replacements, and a Linux kernel build
path that compiles both target C and native host tools without invoking GCC.
The compiler and replacement binutils themselves are built with a host C
compiler for bootstrap.
It combines the Zehnix-lineage cproc/QBE port with fork-specific kernel-mode
code generation, C/GNU extensions, dependency-file integration, and
performance/code-size optimizations.

- **Version:** `0.2.0` (`VERSION`)
- **Compiler identity:** `cproc-linux 0.2.0 (x86_64-linux-gnu) [cproc + QBE]`
- **Supported host/target:** x86_64 Linux host building x86_64 Linux kernels
- **Status and limitations:** [docs/status.md](docs/status.md)

## Quick start

Prerequisites: a POSIX shell, `make`, and a host C compiler (GCC or equivalent)
to **bootstrap** the compiler/binutils sources themselves and to link the
host-side self-tests (the self-test harness defaults to `gcc` for linking and
fallback checks); `qemu-system-x86_64` and a static host C library only for
boot smoke tests. The kernel build performed by `tools/build-kernel.sh` does
not invoke host GCC.

```sh
# 1. Build the host toolchain (cpp, cproc, cproc-qbe, qbe, cc-cproc)
./tools/build-toolchain.sh

# 2. Build the host-runnable replacement binutils (as, ld, ar, nm, objcopy, readelf)
./tools/build-binutils.sh

# 3. Run the 96-assertion compiler/driver self-test suite
./tests/self-test.sh

# 4. Build a separate Linux kernel source tree with the GCC-free path
make -C /path/to/linux-tree ARCH=x86_64 mrproper
cp configs/boot-cproc.config /path/to/linux-tree/.config
./tools/build-kernel.sh /path/to/linux-tree olddefconfig bzImage

# 5. Optional QEMU smoke boot (writes build/boot-<tag>.{log,rc})
LINUX_SRC=/path/to/linux-tree ./tools/mk-initramfs.sh
./tools/boot-qemu.sh /path/to/linux-tree/arch/x86/boot/bzImage probe 90
```

No Linux kernel source tree is bundled in this release; use a separate Linux
6.12.x tree (the canonical config targets Linux 6.12.122). Generated build,
boot-log, and temporary outputs go to `build/` and are ignored by Git. The
self-tests, cproc golden suite, and QBE amd64 suite were re-run against this
baseline; the kernel-build and QEMU figures below are as reported for 0.2.0
(see [docs/status.md](docs/status.md)).

`tools/cc-cproc --version`, `-dumpmachine`, and `-dumpversion` expose the
compiler identity expected by Linux Kbuild. See [docs/building.md](docs/building.md)
for prerequisites, environment variables, optional PGO, replacement-binutils
usage, and scratch-build verification.

## Verification at a glance

- **Self-tests:** `./tests/self-test.sh` — **96 passed, 0 failed** (compiler,
  inline asm, kernel codegen, dependency files, driver fallback, GCC-free
  `cpp`/assembly/host-tool paths).
- **Upstream suites:** cproc golden `runtests` **196/196**; QBE `tools/test.sh all`
  **all fine** on amd64 (arm64/rv64 are reported to pass when cross toolchains
  are available; QBE has no i386 runner and i386 is covered by targeted tests).
- **GCC-free kernel build:** clean Linux 6.12.122 tree with canonical
  `configs/boot-cproc.config` and failing fake `gcc`/`cc`/`g++`/`clang`
  wrappers — **681 cproc ok (630 target C + 51 host-tool C), 0 gcc-fallback,
  0 cproc errors**; QEMU boot rc 33 with `CPROC_BOOT: RESULT OK`.
- **Known caveats:** bootstrap still needs a host C compiler; replacement `ld`
  is scoped to kernel static/relocatable links (host-tool final dynamic links
  use host GNU `ld`); replacement `as`/`ld` produce non-fatal `objtool`
  warnings and a larger `vmlinux`; SMP/modules and other architectures are not
  validated. See [docs/status.md](docs/status.md) for the full scope and
  limitations.

## Repository layout

```text
README.md                 Project overview, quick start, identity
VERSION                   Canonical project version (0.2.0)
LICENSE                   Licensing overview for the combined project
THIRD_PARTY_NOTICES.md    Upstream cproc/QBE licenses and Zehnix lineage
CHANGELOG.md              0.2.0 release notes
assets/                   SVG brand mark and wordmark
docs/                     Architecture, building, testing, status, branding, attribution
toolchain/
  cproc/                  Vendored cproc frontend + fork patches (ISC)
  qbe/                    Vendored QBE backend + fork patches (MIT)
  cpp/                    Standalone preprocessor (Zehnix-lineage cpp)
  binutils/               x86_64/ELF as, ld, ar, nm, objcopy, readelf replacements
    inc/                  Minimal ELF/packed/Zehnix headers for binutils sources
  inc/                    Zehnix guest freestanding headers (limits, stdarg, stdint, ...)
tools/                    Build/driver/boot scripts and cc-cproc.c
tests/                    Compiler/driver self-tests (96 assertions)
configs/                  Canonical kernel configs (boot-cproc.config, cproc-tiny.config, boot-tiny.config)
```

The generated `build/` directory (host tools, binutils, initramfs, boot logs,
optional kernel outputs) and the generated `tools/cc-cproc` binary are not part
of the source tree and are listed in `.gitignore`.

## Documentation

- [docs/architecture.md](docs/architecture.md) — pipeline, components, and the
  GCC-free target/host kernel path.
- [docs/building.md](docs/building.md) — building the toolchain, replacement
  binutils, kernel probe, and QEMU smoke test.
- [docs/testing.md](docs/testing.md) — self-tests, upstream suites, and the
  GCC-free build + QEMU validation procedure.
- [docs/status.md](docs/status.md) — supported scope, current verification
  status, and known caveats.
- [docs/branding.md](docs/branding.md) — name, tagline, palette, typography,
  mark usage, and upstream/Zehnix lineage.
- [docs/attribution.md](docs/attribution.md) — licenses and provenance.

## Attribution

Cproc-Linux is built on upstream cproc (ISC, © 2019-2026 Michael Forney; see
`toolchain/cproc/LICENSE`) and QBE (MIT, © 2015-2026 Quentin Carbonneaux; see
`toolchain/qbe/LICENSE`), with Zehnix lineage for the fork's port, standalone
`cpp`, replacement binutils, and related tools. The upstream license files are
preserved unchanged. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md),
[LICENSE](LICENSE), and [docs/attribution.md](docs/attribution.md).
