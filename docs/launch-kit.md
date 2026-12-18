# Launch kit

Internal preparation for announcing Cproc-Linux 0.3.6. Nothing here is
posted automatically.

## Current public state

- Repository: <https://github.com/SpartanSf/cproc-linux>
- Release: <https://github.com/SpartanSf/cproc-linux/releases/tag/v0.3.6>
- CI: <https://github.com/SpartanSf/cproc-linux/actions>
- Source tarball SHA-256:
  `d90e3a1183323a66f0f958290c59d08ff9c039c04361e9563f6a1e71900ca7a6`
- Release notes: [announcement.md](announcement.md)
- Reproduction/demo: [../DEMO.md](../DEMO.md),
  [../tools/container/README.md](../tools/container/README.md)
- Honest scope: [status.md](status.md)

## The one-line pitch

> Cproc-Linux is a small, self-contained C toolchain built on cproc + QBE
> that builds unmodified Linux 6.12/7.4, musl, and BusyBox, and boots the
> result to a shell.

Short form:

> A small C compiler stack that builds and boots Linux.

## What to lead with

1. **Unmodified kernels.** Linux 6.12.122 LTS and 7.4-rc7 build without
   kernel source patches and boot in QEMU.
2. **The whole vertical stack.** cproc/QBE, standalone `cpp`, replacement
   `as`/`ld`/`ar`/`nm`/`objcopy`/`readelf`, static musl, BusyBox, initramfs.
3. **Independent compiler contract.** No GCC or Clang compiles the kernel,
   musl, or BusyBox C code. This is differential testing at system scale.
4. **Small enough to modify.** Compiler, assembler, linker, libc, and
   userland live in one repository and build in seconds to minutes.

## What not to say

- Don't call it a "GCC replacement" or claim it replaces Clang.
- Don't say the toolchain is compiler-free: bootstrap still needs a host C
  compiler.
- Don't claim SMP, modules, or non-x86_64 support.
- Don't hide the 7.4 `objtool` warnings; describe them as non-fatal.
- Don't call it production-ready. It is a working system and a research
  toolchain.

## Hacker News

Title:

> Show HN: A small C toolchain that builds and boots Linux

Body:

> Cproc-Linux is a compact C toolchain built on cproc and QBE. It includes a
> standalone preprocessor, replacement x86-64 ELF binutils, a static musl
> build, and BusyBox, and it builds and boots unmodified Linux 6.12.122 and
> 7.4-rc7 in QEMU.
>
> The point is not "another GCC"; it is an independent, small,
> end-to-end compiler stack for Linux. The kernels build without source
> patches. A no-compiler container demo builds both kernels in an image with
> no gcc/clang executables, and CI boots the cproc-built userland.
>
> Honest limits: bootstrap still starts from a host C compiler; SMP, modules,
> and non-x86-64 are not validated; 7.4-rc7 currently has non-fatal objtool
> warnings.
>
> Repo: https://github.com/SpartanSf/cproc-linux
> Release: https://github.com/SpartanSf/cproc-linux/releases/tag/v0.3.6

## Lobsters

Title:

> Cproc-Linux: a small C toolchain that builds and boots Linux

Tags:

> compilers, linux, c, osdev

Body: use the HN body, trimmed to 2–3 paragraphs. Link the release and
`DEMO.md`; mention the container demo.

## Reddit

Use a different framing per subreddit; do not paste the same text everywhere.

**r/linux**

> A small C toolchain that builds Linux 6.12/7.4, musl, and BusyBox, and boots
> to a shell. It is not trying to replace GCC; it is a compact independent
> stack for kernel/compiler work. No kernel patches for the verified trees;
> no GCC/Clang compiles the system C. Repo and boot logs in the comments.

**r/compilers**

> cproc + QBE now builds unmodified Linux 7.4-rc7 and 6.12.122 and boots a
> cproc-built musl/BusyBox userland. The interesting part for compiler people
> is the independent implementation of the kernel's C/asm contract: the 7.4
> work found QBE isel and cproc initializer/alignment bugs that the smaller
> suites missed. Limits and reproduction steps are in the repo.

**r/C_Programming**

> A C11/GNU-extension compiler stack (cproc + QBE) that builds the Linux
> kernel, a static libc, and BusyBox end to end. Not a GCC replacement;
> source, caveats, and one-command verifiers are linked.

## Phoronix / LWN / news tips

Send a short note, not a press release:

> A small independent C toolchain (cproc + QBE) now builds unmodified Linux
> 7.4-rc7 and 6.12.122, statically linked musl, and BusyBox, and boots the
> result. No GCC or Clang is invoked for the system C code. Kernel sources are
> unpatched; the caveats are documented. Repo/release: <links>.

Use the publication's normal tip/contact form; do not mass-mail editors.

## Bootstrappable / Guix / Nix / reproducible-builds

Lead with the small-TCB and auditability angle, and state the limitation first:

> This is not yet a bootstrap-from-nothing toolchain: the compiler and
> binutils still start from a host C compiler. But it is a small, readable
> end-to-end stack that builds Linux, musl, and BusyBox, with reproducible
> release artifacts and a documented path toward a smaller seed. I would like
> feedback on what would be needed to make it bootstrap-friendly.

## Demo recording (60–90 seconds)

Record a terminal at 100×30 or similar. Keep it to one kernel and one shell.

```sh
# 1. show the repository and release
git log --oneline -3
ls tools/verify-kernel*.sh

# 2. build the toolchain and run the quick tests
./tools/build-toolchain.sh
./tools/build-binutils.sh
./tests/self-test.sh

# 3. build and boot 7.4-rc7
./tools/verify-kernel-7.4.sh | tail -20

# 4. show the booted system (optional; uses the cproc userland)
./tools/build-musl.sh
./tools/build-busybox.sh
./tools/build-system.sh
./tools/verify-system.sh
```

Expected final lines:

```text
CPROC_BOOT: RESULT OK
verify-kernel-7.4: OK
...
CPROC_SYSTEM: applets ok
CPROC_SYSTEM: RESULT OK
```

If `asciinema` is available:

```sh
asciinema rec cproc-linux-demo.cast -c './tools/verify-kernel-7.4.sh'
```

Do not edit the output to hide warnings; the honest warnings are part of the
story. If the recording is too long, cut the build and show the boot, then
link the full log.

## FAQ / objection handling

**"Clang already exists."**
Yes. This is not an argument that Linux needs a GCC replacement. It is an
independent implementation of the kernel's compiler contract, useful for
finding portability bugs and for keeping the stack small and auditable.

**"Why not TinyCC?"**
TCC is a different design point (very fast, smaller language coverage). cproc
+ QBE targets a modern C/GNU-extension dialect with a real optimizing backend
and a kernel-capable assembler/linker path.

**"Is it self-hosting / bootstrap-free?"**
Not yet. The compiler, binutils, Kbuild host tools, and container builder
stage need a host C compiler. The kernel, musl, and BusyBox C code do not.

**"Does it build arbitrary kernels/configs?"**
Verified: 6.12.122 and 7.4-rc7 with the shipped minimal config. SMP, modules,
and other architectures are not validated.

**"Why the warnings?"**
7.4-rc7 produces non-fatal objtool/modpost warnings; the kernel links and
boots. Warning-clean codegen is a roadmap item.

**"Is it production-ready?"**
No. Treat it as a working system and a compiler/kernel research platform.

**"Can I use it for my project?"**
Small hosted C programs work; the musl/BusyBox paths are the tested ones.
`long double`, `_Complex`, aggregate `va_arg`, and some 128-bit operations
have documented limits.

## Launch sequence

1. Soft launch: bootstrappable/OSDev/compiler chats, fix packaging issues.
2. Lobsters.
3. Hacker News (weekday morning US time).
4. r/linux, r/compilers, r/C_Programming with tailored posts.
5. Phoronix/LWN tips.
6. Follow-up post with the first external bug reports and fixes.

Keep a pinned issue for "known limitations" and link it in every post.
