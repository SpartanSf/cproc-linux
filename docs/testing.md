# Testing

This page describes the 0.3.6 test suites, how to reproduce them, and the
current verification results.

## Summary

| Check | Command | Result |
|---|---|---|
| Self-tests | `./tests/self-test.sh` | 205 passed, 0 failed |
| Upstream cproc golden suite | `(cd toolchain/cproc && CCQBE="$PWD/../../build/bin/cproc-qbe" ./runtests)` | 213/213 passed |
| QBE suite (amd64) | `(cd toolchain/qbe && ln -sf ../../build/bin/qbe qbe && ./tools/test.sh all)` | All is fine (93 `.ssa` cases) |
| Linux 7.4-rc7 GCC-free build + boot | `./tools/verify-kernel-7.4.sh` | 683 CC + 18 HOSTCC, 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| Linux 6.12.122 GCC-free build + boot | `./tools/verify-kernel.sh` | 681 cproc ok (630 + 51), 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| cproc-built musl | `./tools/build-musl.sh` and `./tools/verify-musl.sh` | libc.a/crt, 218 headers, 7/7 userland tests pass |
| cproc-built BusyBox | `./tools/build-busybox.sh` | 61 applets, static ELF, applet tests pass |
| Full cproc system | `./tools/verify-system.sh` | Linux 7.4-rc7 + musl + BusyBox, `CPROC_SYSTEM: RESULT OK` |
| Full system on 6.12.122 | `./tools/verify-system.sh build/src/linux-6.12.122/arch/x86/boot/bzImage` | `CPROC_SYSTEM: RESULT OK` |

All kernel, musl, and BusyBox C builds were checked with failing fake
`gcc`/`cc`/`g++`/`clang` wrappers, `CPROC_GCC=/bin/false`, and per-file
compile logs; no forbidden compiler was invoked.

## Prerequisites

Build the host toolchain and replacement binutils first (see
[building.md](building.md)):

```sh
./tools/build-toolchain.sh
./tools/build-binutils.sh
```

The self-test harness uses the host C compiler (`CC`, default `gcc`) to
link test executables and to exercise the explicit GCC fallback path. It
also invokes host `make`, `touch`, `od`, `paste`, `sort`, `cmp`,
`objdump`, `nm`, and `readelf`; see the self-test section below for the
full list. The upstream cproc suite needs only the built `build/bin/cproc-qbe`.
The QBE suite compiles generated assembly with the host C compiler and runs
native binaries on amd64.

Both kernel verifiers build static host-C smoke binaries, so the host C
compiler must be able to link `-static` (a static host libc must be
installed). `HOSTCC` is the canonical variable; `HOST_CC` is accepted as an
alias. The verifiers preflight a static link and stop with a clear message
when it is unavailable.

The userland/system tests need `qemu-system-x86_64`, `timeout`, `cpio`
(with `--reproducible`), and `bzip2`, plus network access for the first
source downloads. musl and BusyBox downloads are pinned by SHA-256 and
checked before extraction.

## Self-tests (`tests/self-test.sh`)

```sh
./tests/self-test.sh
```

Environment overrides:

| Variable | Default | Meaning |
|---|---|---|
| `CPROC` | `build/bin/cproc` | cproc driver under test. |
| `CPP` | `build/bin/cpp` | Standalone preprocessor under test. |
| `DRIVER` | `tools/cc-cproc` | `cc-cproc` wrapper under test. |
| `CC` | `gcc` | Host compiler used for linking / host fallback checks. |

Prerequisites: the host C compiler above plus `make`, `touch`, `od`,
`paste`, `sort`, `cmp`, `objdump`, `nm`, `readelf`, and the usual POSIX
shell utilities. Host `as` is optional: the SIMD-encoding cross-check is
skipped with no failure when no host assembler is installed.

On the 0.3.6 baseline the script prints:

```text
self-test: 205 passed, 0 failed
```

The 205 assertions cover:

- **Compiler/frontend regressions through `cproc`** — ranges/designators,
  overflow, statement expressions and evaluation order, `__auto_type`,
  packed structs, flexible array members, transparent unions, label
  scope, sections/weak aliases, hidden visibility, raw top-level asm,
  inline asm basics/goto/regvar/usercopy/kernel ops/lowering, cleanup
  attributes, inline side-effect and CFG cases, compare fusion, zero
  copy, IEEE float handling, frame addresses, prefetch, string variables,
  `strtod`, switch ranges, volatile side effects, barrier/fold-load/shift
  edge cases, and trivial cases.
- **Object-level checks** using `nm`/`objdump`/`readelf` for section and
  weak-symbol handling, hidden symbols, inline-only retention, `BUG`
  metadata, raw asm data, and shared-rbx put-user lowering.
- **Freestanding test** with no libc and inline-asm syscalls.
- **Kernel codegen checks** through `cc-cproc` with
  `-mcmodel=kernel -mno-sse -fno-pie`: tail calls, frame/stack alignment,
  and huge folded offset relocations.
- **Driver path** for `driver_basic`/`driver_config`, host linking through
  `cproc`, `<stddef.h>` lookup, and `-print-file-name=include`.
- **Dependency files**: `-Wp,-MMD,<file> -MP`, rebuilds when a header is
  touched, `-MF`/`-MT`/`-MQ` escaping, and standalone `cpp` dependency
  generation.
- **Fail-closed flag handling**: semantic-looking unsupported flags must
  fail; safe negative flags are accepted.
- **No-GCC probes/compilation**: version/dump/probe queries, C compile,
  `.S` preprocess/assemble, `.s` assembly, `-x assembler`,
  `-x assembler-with-cpp`, `-m16`/`-m64`, `CPROC_AS` selection, and
  host-tool compile+link+deps all work without invoking GCC.
- **Fallback behavior**: unset/`CPROC_FALLBACK=strict` fails closed;
  `CPROC_FALLBACK=1` with `CPROC_RECORD` records fallbacks; a
  `CPROC_RECORD` path records successful/error cproc compiles even without
  enabling fallback; unwritable record paths fail; concurrent records
  remain well-formed.
- **Preprocessor regressions**: function-like macro invocation with `(`
  on the next line, `#include_next`, macro rescan/hide-set cases used by
  musl and BusyBox.
- **Replacement binutils regressions** (`tests/asm_fix_enc.s` and the
  crafted-ELF fixtures): `as` byte-for-byte against GNU as for
  tzcnt/lzcnt, VEX immediate shifts with memory sources, segment
  overrides on the SSE/VEX/EVEX/BMI paths, the AVX2 variable-shift group,
  rdpid, movd/movq widths, rorx, jecxz/loop displacement forms and
  sha256rnds2 (3-operand); every form GNU as rejects must fail here too
  (width mixes, out-of-range immediates, `.if`/`.rept` binary literals);
  `nm --size-sort`; and `objcopy --dump-section`, `--prefix-symbols`
  (only `.symtab`, dynamic names/SONAME/dlsym untouched), `--wildcard`
  removal with `!` negation, plus corrupt-ELF bounds under
  AddressSanitizer.

## Upstream cproc golden suite

The upstream cproc tests are preserved in `toolchain/cproc/test/` and
`toolchain/cproc/test/constraint/` (204 + 9 = 213 cases, with `.qbe`,
`.pp`, or `.err` golden outputs). Run them against the built `cproc-qbe`
without building cproc inside the source tree:

```sh
(cd toolchain/cproc && CCQBE="$PWD/../../build/bin/cproc-qbe" ./runtests)
```

On the 0.3.6 baseline this ends with `213/213 tests passed`. Tests without
a `+arch` suffix run as `x86_64-sysv`; a `+arch` suffix selects another
cproc target name.

## QBE test suite

QBE's harness is `toolchain/qbe/tools/test.sh`. It compiles generated
assembly with the host compiler and executes the result. On a native amd64
host with the built `build/bin/qbe`:

```sh
(cd toolchain/qbe && ln -sf ../../build/bin/qbe qbe && ./tools/test.sh all; rm -f qbe)
```

The harness iterates the non-underscore `test/*.ssa` files (93 on the
0.3.6 baseline) and ends with `All is fine!`. `TARGET=arm64` and
`TARGET=rv64` require cross compilers and qemu-user; they are not
validated as part of the Cproc-Linux system path in 0.3.6. QBE has no
i386 runner in `tools/test.sh`.

## GCC-free kernel validation

The automated path:

```sh
./tools/verify-kernel-7.4.sh     # Linux 7.4-rc7
./tools/verify-kernel.sh         # Linux 6.12.122 LTS
```

Each script downloads the pinned tarball into `build/src/`, checks its
SHA-256, re-extracts, applies no kernel source patch (the compatibility
patch files are empty), runs `olddefconfig`, builds `bzImage` with the
GCC-free path, builds a smoke initramfs, boots it in QEMU, and (by default)
exits 0 only on `CPROC_BOOT: RESULT OK`.

CI can run the same verifiers with `CPROC_NO_BOOT=1` (useful on runners
without QEMU), and the no-compiler container demo does. That mode stops
after the GCC-free build and compile-record gates: it needs no QEMU and no
static host compiler, but it does not claim a boot. Use
`ci/check.sh --kernel 6.12.122 --boot` (or `--all --boot`) for the full
assertion; see [`ci/README.md`](../ci/README.md) and
[`tools/container/README.md`](../tools/container/README.md).

Both verifiers pass `CPROC_RECORD` to `cc-cproc` and require a non-empty
per-file TSV record. The 7.4-rc7 verifier additionally sets
`CPROC_FALLBACK=1` with `CPROC_GCC=/bin/false`, so a cproc failure is
recorded and then fails the build instead of silently invoking GCC, and it
gates on all of:

- the record exists and is non-empty;
- every row is a well-formed `cproc ok` row (no `cproc error`,
  `gcc-fallback`, or malformed rows);
- the fake `gcc`/`cc`/`g++`/`clang` wrapper log is empty;
- the kernel build log contains no `falling back to gcc` line.

`QEMU_CPU=<model>` pins the QEMU CPU model for the boot smoke test
(for example `Skylake-Client`), and `CPROC_SIMD_CHECK=1` additionally runs
`tests/asm_kernel_simd.sh` and records its result in the summary; a failing
digest check fails the verifier. Both `QEMU_CPU=Skylake-Client` and
`QEMU_CPU=Cascadelake-Server` were booted to `RESULT OK`; QEMU's TCG may
print warnings for CPUID features it does not emulate, which are not boot
failures.

The manual procedure with a separate tree and the 6.12.122 config:

1. Build the host toolchain and replacement binutils.
2. Prepare a separate Linux 6.12.122 tree:

   ```sh
   make -C /path/to/linux-tree ARCH=x86_64 mrproper
   cp configs/boot-cproc.config /path/to/linux-tree/.config
   ```

3. Arrange failing fake wrappers named `gcc`, `cc`, `g++`, and `clang` at
   the front of `PATH`, so any host-compiler invocation fails visibly.
4. Build with per-file recording:

   ```sh
   CPROC_RECORD=/tmp/cproc-kernel-results.tsv \
       ./tools/build-kernel.sh /path/to/linux-tree olddefconfig bzImage
   ```

   `tools/build-kernel.sh` sets `CC=HOSTCC=$PWD/tools/cc-cproc`,
   `LD=$PWD/build/binutils/bin/ld`, `AR/NM/OBJCOPY/READELF` to the
   replacement tools, prepends `build/binutils/path` to `PATH`, sets
   `CPROC_AS` to the replacement `as`, and defaults `CPROC_GCC` to
   `/bin/false`. `CPROC_RECORD` alone appends one TSV line per C compile
   (`cproc ok` or `cproc error`); adding `CPROC_FALLBACK=1` also permits
   and records `gcc-fallback` rows, which is only useful for diagnosing a
   failure because `/bin/false` then fails the compile.
5. Verify the result. The 6.12.122 verifier reports 681 cproc ok
   (630 target + 51 host-tool), 0 gcc fallback, 0 cproc errors. The
   7.4-rc7 verifier reports 683 `CC` + 18 `HOSTCC`, 715 cproc C
   invocations, 49 `.S` wrapper invocations (45 `AS` lines in the Kbuild
   log), 0 fallbacks, 1,753 `objtool` warnings, 13 modpost warnings, and
   0 compiler warnings. Both kernel compatibility patch files are empty
   (0 files); `tests/asm_kernel_simd.sh` checks SHA-256/BLAKE2s assembly
   digests, and `tools/patches/kernel-hunks-audit.md` classifies every
   remaining hunk.

A fallback row (or a failed build caused by a fake wrapper) means the
GCC-free claim is broken for that file; inspect the TSV record and the
compile error.

## Userland and full-system validation

The userland/system path is checked separately from the kernel smoke test:

```sh
./tools/build-musl.sh
./tools/verify-musl.sh
./tools/musl-cc -O2 -o /tmp/hello hello.c
/tmp/hello
./tools/build-busybox.sh
./tools/build-system.sh
./tools/verify-system.sh
```

What the current results cover:

- **musl:** static `libc.a` (~2.6 MB, 1,280 objects), `crt1.o`, `crti.o`,
  `crtn.o`, 218 headers. `./tools/verify-musl.sh` compiles and runs the
  `tests/musl` suite (also invoked by `build-musl.sh`): `args_env`
  (argc/argv, `environ`, malloc/realloc/free, qsort), `stdio`
  (snprintf/fopen/fgets/fseek/ftell), `file` (open/read/write/lseek,
  `stat`, mkdir, `errno`, unlink), `setjmp`/longjmp, `fork_exec`
  (fork/waitpid/execl), `pthread` (create/join/mutex), and `tls` (static
  `__thread` isolation). The TLS test is compiled with host `as` because
  the replacement assembler lacks TLS relocations, and is reported as
  `SKIP` when host `as` is unavailable.
- **BusyBox:** 61 applets in a 433,112-byte static ELF. Ash tests cover
  functions, loops, arithmetic, pipes, command substitution, `case`,
  `>`, `>>`, `<` and `2>` redirection, and `test`; BusyBox builds from
  unmodified sources. Applets exercised include mkdir, cat, cp, mv,
  wc, sed, head, tr, chmod, ln, readlink, find, du, grep, uname, id,
  mount/init/poweroff help, and the staged symlinks.
- **System:** `tools/verify-system.sh` boots Linux 7.4-rc7 (or 6.12.122)
  with the generated initramfs, mounts proc/sys/devtmpfs, and checks
  BusyBox uname, `/proc/version`, hostname, tmpfs write/read, pipes
  through tr/grep/sed, cut, symlinks, chmod, shell arithmetic, `ps`, and
  `free`. It exits 0 on `CPROC_SYSTEM: RESULT OK`; the cproc-built
  `cproc-exit` helper terminates QEMU through isa-debug-exit. The
  initramfs is assembled from a sorted file list with `cpio
  --reproducible` (uid/gid 0, zero mtimes), so repeated builds of the same
  staged root are byte-identical.

For an interactive shell, append `cproc.mode=interactive` to the kernel
command line; `/init` then execs `/bin/sh`.

## Manual probe commands

```sh
./tools/cc-cproc --version
# cproc-linux 0.3.6 (x86_64-linux-gnu) [cproc + QBE]
./tools/cc-cproc -dumpmachine     # x86_64-linux-gnu
./tools/cc-cproc -dumpversion     # 5.1.0
./build/bin/cpp --version         # cpp (Cproc-Linux) 0.3.6
./build/bin/cproc --version       # cproc (Cproc-Linux) 0.3.6
./build/bin/cproc-qbe --version   # cproc-qbe (Cproc-Linux) 0.3.6
./build/bin/qbe --version         # qbe (Cproc-Linux) 0.3.6
for t in as ld ar nm objcopy readelf; do
    ./build/binutils/bin/$t --version | head -n 1
done
# Each reports "GNU ... (GNU Binutils) 2.44".
```
