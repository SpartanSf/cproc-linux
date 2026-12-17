# A small C toolchain that builds and boots Linux

*Cproc-Linux 0.3.6 announcement. Numbers are from the committed
verification scripts on a 16-core x86_64 host, December 2026. The same
verifiers are wired into the CI workflows for a fresh checkout, and the
no-compiler container demo builds both kernels without a compiler in the
image; see [`DEMO.md`](../DEMO.md).*

Cproc-Linux 0.3.6 boots a complete Linux system from **unmodified kernel
sources** whose kernel, C library, shell, and core utilities were all
compiled by a small C compiler built on
[cproc](https://git.sr.ht/~mcf/cproc) and [QBE](https://c9x.me/compile/) —
with a standalone preprocessor and custom `as`/`ld`/`ar`/`nm`/`objcopy`/
`readelf` replacements. GCC and Clang are not invoked to compile any of it.

The system is deliberately small:

- **Kernel:** Linux 7.4-rc7 (the current mainline rc) or 6.12.122 LTS.
- **Libc:** static musl 1.2.5, 1,280 objects, built by cproc/QBE.
- **Userland:** static BusyBox 1.37.0, 61 applets, 433,112 bytes.
- **Boot image:** a 454,144-byte initramfs.
- **Result:** QEMU boots to a BusyBox `ash` shell; the automated check
  prints `CPROC_SYSTEM: RESULT OK`.

You can reproduce the whole thing from a clean checkout:

```sh
./tools/build-toolchain.sh
./tools/build-binutils.sh
./tools/verify-kernel-7.4.sh      # download, verify hash, build, boot
./tools/build-musl.sh
./tools/verify-musl.sh
./tools/build-busybox.sh
./tools/build-system.sh
./tools/verify-system.sh
```

## Why this is interesting

Compiling the Linux kernel is a stress test for a C compiler. It exercises
inline assembly, unusual attributes, constant-expression evaluation, large
translation units, linker scripts, and a lot of GNU/C extensions. Doing it
with an independent compiler stack means cproc, QBE, the assembler, the
linker, and libc all have to line up on the same ABI and the same kernel
expectations — without borrowing GCC's or Clang's implementation.

Doing it *and then booting a userland built the same way* is the part that
makes it a system rather than a demo. The BusyBox shell in the QEMU serial
console is running on a kernel compiled by cproc, linked by a replacement
`ld`, against a libc compiled by cproc, with a shell compiled by cproc.

## The numbers

Linux 7.4-rc7:

- 683 `CC` and 18 `HOSTCC` invocations;
- 715 cproc C compilations and 49 `.S` wrapper inputs (45 Kbuild `AS`);
- 0 GCC fallbacks, 0 forbidden compiler invocations;
- 0 kernel source patches;
- `bzImage` 1,549,312 bytes; `vmlinux` 10,991,656 bytes;
- build time roughly 40–80 seconds on 16 cores (host-load dependent);
- 1,753 non-fatal `objtool` warnings, 13 modpost warnings, and
  0 compiler warnings.

Linux 6.12.122 LTS:

- 681 cproc-compiled files (630 target C + 51 host-tool C);
- 0 GCC fallbacks, 0 kernel source patches;
- `bzImage` 1,311,744 bytes; build time roughly 30–45 seconds.

The kernel and userland builds run with failing fake `gcc`/`cc`/`g++`/
`clang` wrappers in `PATH`, `CPROC_GCC=/bin/false`, and per-file compile
records, so a silent fallback would fail the build and show up in the
logs.

## No kernel patches

Linux 6.12.122 and 7.4-rc7 build **unpatched** with the 0.3.6 toolchain.
Everything that once needed a kernel workaround is now handled by the
compiler:

- constant-parameter `__always_inline` expansion folds asm `"i"` operands
  (`_static_cpu_has`, `alternative_msr_write`, `rip_rel_ptr`);
- constant asm locals and `const` objects fold;
- `_Pragma` and `__builtin_strlen` work;
- native `__int128` supports the kernel's 128-bit paths;
- QBE elides unused arguments, folds integer identities, branches through
  phis, and inlines single-call-site helpers;
- the replacement assembler encodes the kernel's SSE/SSSE3/AVX/AVX2/SHA
  crypto primitives, and SHA-256/BLAKE2s assembly produces correct digests;
- BusyBox and the verified kernels build from unmodified sources.

The toolchain fixes found along the way — cpp macro rescans and token
boundaries, QBE `foldscale`, over-aligned codegen, non-mergeable string
literals, assembler branch layout/suffixes, archive duplicate basenames,
GAS displacement precedence — are folded into the compiler tree. None of
the verified kernel sources are modified; `tools/patches/kernel-*.patch`
are empty slots for any future unavoidable hunk.

That is not a claim that cproc is a drop-in GCC replacement. Honest limits
remain: the frontend inlining mechanism has boundary conditions (see
`toolchain/cproc/doc/inline.md`), `__int128` division and float
conversions are unsupported, `long double` is 16-byte in the default
host/kernel mode (initialized values are rejected) and 8-byte `double` only
in musl mode, `_Complex` is unsupported, and aggregate `va_arg` is limited.

Static userland links use host GNU `ld`, TLS-using user objects currently
need host `as`, and SMP, kernel modules, and non-x86_64 targets are not
validated. The test suites are at 205 self-tests, 213 cproc golden cases,
93 QBE `.ssa` cases (amd64), and 7 musl userland tests. Both verified
kernels — 6.12.122 LTS and 7.4-rc7 — build from unmodified tarballs and
boot to `CPROC_BOOT: RESULT OK`.

## Why compiler and kernel people might care

1. **It is an independent implementation of the kernel's compiler
   contract.** GCC and Clang share a long history and many assumptions;
   cproc/QBE does not. Building unmodified 7.4 and 6.12 is differential
   testing at system scale: the 7.4 work alone found QBE
   instruction-selection bugs, cproc initializer/alignment bugs, and
   inline-asm constant-folding gaps that the smaller suites missed. Bugs
   found here are usually real portability bugs, not cproc-only quirks.

2. **The whole stack is small enough to modify.** Compiler, assembler,
   linker, preprocessor, libc, and a minimal userland live in one
   repository and build in seconds to minutes. You can change codegen,
   add instrumentation, experiment with a kernel-facing ABI, or replace a
   layer without rebuilding LLVM or carrying a GCC patch queue. That makes
   it a practical testbed for compiler/kernel co-design, not just a
   boot demo.

3. **It is a credible small-TCB path.** The trusted computing base is
   orders of magnitude smaller than GCC/LLVM and is readable end to end.
   It is not a production compiler yet, but it is a concrete route toward
   auditable, reproducible, and eventually self-hosted Linux builds.

## What's next

- Reduce the `objtool` warning count toward a warning-clean build.
- Replace host GNU `ld` in the static userland link with the project's
  linker, and add TLS relocation support to the replacement `as`.
- Broaden the `tests/musl` suite (more libc surfaces and hosted programs)
  so the userland claim grows with the compiler.
- Make the toolchain bootstrap smaller and more auditable.
- Keep the CI green, including the scheduled 7.4-rc7 build/boot job.

If you want to try it, the repository has one-command verifiers for every
claim above. If you find a kernel or userland file that cproc cannot
compile, that is exactly the kind of bug report that moves the project
forward.
