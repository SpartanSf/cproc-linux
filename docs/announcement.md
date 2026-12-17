# I built a Linux system without GCC or Clang

*Draft announcement for the 0.3.1 release. Numbers are from the committed
verification scripts on a 16-core x86_64 host, December 2026.*

Cproc-Linux 0.3.1 boots a complete Linux system whose kernel, C library,
shell, and core utilities were all compiled by a small C compiler built on
[cproc](https://git.sr.ht/~mcf/cproc) and [QBE](https://c9x.me/compile/) —
with a standalone preprocessor and custom `as`/`ld`/`ar`/`nm`/`objcopy`/
`readelf` replacements. GCC and Clang are not invoked to compile any of it.

The system is deliberately small:

- **Kernel:** Linux 7.4-rc7 (the current mainline rc) or 6.12.122 LTS.
- **Libc:** static musl 1.2.5, 1,280 objects, built by cproc/QBE.
- **Userland:** static BusyBox 1.37.0, 61 applets, 433,088 bytes.
- **Boot image:** a 458,240-byte initramfs.
- **Result:** QEMU boots to a BusyBox `ash` shell; the automated check
  prints `CPROC_SYSTEM: RESULT OK`.

You can reproduce the whole thing from a clean checkout:

```sh
./tools/build-toolchain.sh
./tools/build-binutils.sh
./tools/verify-kernel-7.4.sh      # download, patch, build, boot
./tools/build-musl.sh
./tools/build-busybox.sh
./tools/build-system.sh
./tools/verify-system.sh
```

## Why this is interesting

Compiling the Linux kernel is a stress test for a C compiler. It exercises
inline assembly, unusual attributes, constant-expression evaluation, large
translation units, linker scripts, and a lot of GNU/C extensions. Doing it
without GCC or Clang means the compiler, assembler, linker, and libc all
have to line up on the same ABI and the same kernel expectations.

Doing it *and then booting a userland built the same way* is the part that
makes it a system rather than a demo. The BusyBox shell in the QEMU serial
console is running on a kernel compiled by cproc, linked by a replacement
`ld`, against a libc compiled by cproc, with a shell compiled by cproc.

## The numbers

Linux 7.4-rc7:

- 683 `CC` and 18 `HOSTCC` invocations;
- 715 cproc C compilations and 44 assembly preprocessing steps;
- 0 GCC fallbacks, 0 forbidden compiler invocations;
- `bzImage` 1,520,640 bytes; `vmlinux` 10,937,608 bytes;
- build time about 34 seconds on 16 cores;
- 1,645 non-fatal `objtool` warnings and 11 modpost warnings.

Linux 6.12.122 LTS:

- 681 cproc-compiled files (630 target C + 51 host-tool C);
- 0 GCC fallbacks;
- `bzImage` 1,246,208 bytes; build time about 29 seconds.

The kernel and userland builds run with failing fake `gcc`/`cc`/`g++`/
`clang` wrappers in `PATH`, `CPROC_GCC=/bin/false`, and per-file compile
records, so a silent fallback would fail the build and show up in the
logs.

## What is still patched

This is not a claim that cproc is a drop-in GCC replacement. The verifiers
apply a small kernel-side compatibility patch: 6 files for 6.12.122 and 9
files for 7.4-rc7. The reasons are concrete compiler gaps:

- no `__int128`, so the kernel gets a 16-byte `u128` fallback;
- some inline-asm immediates are function parameters and need inlining or
  cross-function constant propagation;
- newer `get_user`/`put_user` asm-goto forms need an inline lowering path;
- the replacement assembler does not yet accept the x86 SIMD crypto
  instructions used by `sha256`/`blake2s`.

0.3.1 retired several of the former workarounds: constant asm locals and
`const` objects now fold, `_Pragma` is supported, `__builtin_strlen`
folds, and dead same-TU arguments are elided. BusyBox now builds from
unmodified sources.

The toolchain fixes found along the way — cpp macro rescans and token
boundaries, QBE `foldscale`, over-aligned codegen, non-mergeable string
literals, assembler branch layout and suffixes, archive duplicate
basenames — are folded into the compiler tree. The remaining kernel
patches are the roadmap: every one of them is a feature to implement in
cproc/QBE rather than a permanent workaround.

There are also honest userland limits: `long double` is 8-byte `double`,
`_Complex` is unsupported, aggregate `va_arg` is limited, static userland
links use host GNU `ld`, and TLS-using user objects currently need host
`as`. SMP, kernel modules, and non-x86_64 targets are not validated.

## Why bother?

Three reasons.

1. **A smaller trusted computing base.** A compiler and binutils you can
   read is a different proposition from a multi-million-line GCC/LLVM
   toolchain, especially if the goal is eventually bootstrapping from a
   tiny seed.
2. **A kernel/compiler testbed.** Building the newest kernel every release
   finds real compiler bugs quickly. The 7.4 work alone surfaced QBE
   instruction-selection and cproc initializer/alignment bugs that the
   smaller test suites did not.
3. **It is a good demo.** A booting system is more convincing than a
   benchmark. You can watch the kernel print its version with
   `[cproc + QBE]` in the banner and then get a shell.

## What's next

- Retire the kernel compatibility patches by implementing the missing
  compiler capabilities (starting with `__int128`, asm constant folding,
  and unused static-inline emission).
- Reduce the `objtool` warning count toward a warning-clean build.
- Replace host GNU `ld` in the static userland link with the project's
  linker, and add TLS relocation support to the replacement `as`.
- Make the toolchain bootstrap smaller and more auditable.

If you want to try it, the repository has one-command verifiers for every
claim above. If you find a kernel or userland file that cproc cannot
compile, that is exactly the kind of bug report that moves the project
forward.
