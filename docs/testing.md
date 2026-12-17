# Testing

This page describes the 0.3.5 test suites, how to reproduce them, and the
current verification results.

## Summary

| Check | Command | Result |
|---|---|---|
| Self-tests | `./tests/self-test.sh` | 160 passed, 0 failed |
| Upstream cproc golden suite | `(cd toolchain/cproc && CCQBE="$PWD/../../build/bin/cproc-qbe" ./runtests)` | 206/206 passed |
| QBE suite (amd64) | `(cd toolchain/qbe && ln -s ../../build/bin/qbe qbe && ./tools/test.sh all)` | All is fine (85 `.ssa` cases) |
| Linux 7.4-rc7 GCC-free build + boot | `./tools/verify-kernel-7.4.sh` | 683 CC + 18 HOSTCC, 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| Linux 6.12.122 GCC-free build + boot | `./tools/verify-kernel.sh` | 681 cproc ok (630 + 51), 0 gcc fallback, `CPROC_BOOT: RESULT OK` |
| cproc-built musl | `./tools/build-musl.sh` | libc.a/crt, 218 headers, userland tests pass |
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
also invokes host `objdump`, `nm`, and `readelf` for object checks. The
upstream cproc suite needs only the built `build/bin/cproc-qbe`. The QBE
suite compiles generated assembly with the host C compiler and runs native
binaries on amd64.

The userland/system tests need `qemu-system-x86_64`, `timeout`, `cpio`,
and `bzip2`, plus network access for the first source downloads.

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

On the 0.3.5 baseline the script prints:

```text
self-test: 160 passed, 0 failed
```

The 160 assertions cover:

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
  `CPROC_FALLBACK=1` with `CPROC_RECORD` records fallbacks; unwritable
  record paths fail; concurrent records remain well-formed.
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
`toolchain/cproc/test/constraint/` (197 + 9 = 206 cases, with `.qbe`,
`.pp`, or `.err` golden outputs). Run them against the built `cproc-qbe`
without building cproc inside the source tree:

```sh
(cd toolchain/cproc && CCQBE="$PWD/../../build/bin/cproc-qbe" ./runtests)
```

On the 0.3.5 baseline this ends with `206/206 tests passed`. Tests without
a `+arch` suffix run as `x86_64-sysv`; a `+arch` suffix selects another
cproc target name.

## QBE test suite

QBE's harness is `toolchain/qbe/tools/test.sh`. It compiles generated
assembly with the host compiler and executes the result. On a native amd64
host with the built `build/bin/qbe`:

```sh
(cd toolchain/qbe && ln -s ../../build/bin/qbe qbe && ./tools/test.sh all; rm -f qbe)
```

The harness iterates the non-underscore `test/*.ssa` files (85 on the
0.3.5 baseline) and ends with `All is fine!`. `TARGET=arm64` and
`TARGET=rv64` require cross compilers and qemu-user; they are not
validated as part of the Cproc-Linux system path in 0.3.5. QBE has no
i386 runner in `tools/test.sh`.

## GCC-free kernel validation

The automated path:

```sh
./tools/verify-kernel-7.4.sh     # Linux 7.4-rc7
./tools/verify-kernel.sh         # Linux 6.12.122 LTS
```

Each script downloads the pinned tarball into `build/src/`, checks its
SHA-256, re-extracts, applies no kernel source patch (the compatibility patch files are
empty), runs `olddefconfig`, builds `bzImage`
with the GCC-free path, builds a smoke initramfs, boots it in QEMU, and
exits 0 only on `CPROC_BOOT: RESULT OK`.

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
   CPROC_FALLBACK=1 CPROC_RECORD=/tmp/cproc-kernel-results.tsv \
       ./tools/build-kernel.sh /path/to/linux-tree olddefconfig bzImage
   ```

   `tools/build-kernel.sh` sets `CC=HOSTCC=$PWD/tools/cc-cproc`,
   `LD=$PWD/build/binutils/bin/ld`, `AR/NM/OBJCOPY/READELF` to the
   replacement tools, prepends `build/binutils/path` to `PATH`, sets
   `CPROC_AS` to the replacement `as`, and defaults `CPROC_GCC` to
   `/bin/false`. With `CPROC_FALLBACK=1`, `cc-cproc` appends one TSV line
   per C compile (`cproc ok`, `cproc error`, or `gcc-fallback`).
5. Verify the result. The 6.12.122 verifier reports 681 cproc ok
   (630 target + 51 host-tool), 0 gcc fallback, 0 cproc errors. The
   7.4-rc7 verifier reports 683 `CC` + 18 `HOSTCC`, 715 cproc C
   invocations, 45 asm-preprocess invocations, 0 fallbacks, 1,572
   `objtool` warnings, 13 modpost warnings, and 0 compiler warnings. Both
   kernel compatibility patch files are now empty (0 files); the additional
   `tests/asm_kernel_simd.sh` checks SHA-256/BLAKE2s assembly digests, and
   `tools/patches/kernel-hunks-audit.md` classifies every remaining hunk.

A fallback row (or a failed build caused by a fake wrapper) means the
GCC-free claim is broken for that file; inspect the TSV record and the
compile error.

## Userland and full-system validation

The userland/system path is checked separately from the kernel smoke test:

```sh
./tools/build-musl.sh
./tools/musl-cc -O2 -o /tmp/hello hello.c
/tmp/hello
./tools/build-busybox.sh
./tools/build-system.sh
./tools/verify-system.sh
```

What the current results cover:

- **musl:** static `libc.a` (~2.6 MB, 1,280 objects), `crt1.o`, `crti.o`,
  `crtn.o`, 218 headers. `musl-cc` tests cover argc/argv, environment,
  malloc/realloc/free, stdio, qsort, file I/O, `stat`, `errno`,
  setjmp/longjmp, fork/waitpid, fork+execl, `fflush`, direct syscalls,
  sqrt, pthreads, object compile+link, and static TLS (host-`as`
  assembled).
- **BusyBox:** 61 applets in a 433,088-byte static ELF. Ash tests cover
  functions, loops, arithmetic, pipes, command substitution, `case`,
  redirection, and `test`; BusyBox builds from unmodified sources. Applets
  exercised include mkdir, cat, cp, mv,
  wc, sed, head, tr, chmod, ln, readlink, find, du, grep, uname, id,
  mount/init/poweroff help, and the staged symlinks.
- **System:** `tools/verify-system.sh` boots Linux 7.4-rc7 (or 6.12.122)
  with a 458,240-byte initramfs, mounts proc/sys/devtmpfs, and checks
  BusyBox uname, `/proc/version`, hostname, tmpfs write/read, pipes
  through tr/grep/sed, cut, symlinks, chmod, shell arithmetic, `ps`, and
  `free`. It exits 0 on `CPROC_SYSTEM: RESULT OK`; the cproc-built
  `cproc-exit` helper terminates QEMU through isa-debug-exit.

For an interactive shell, append `cproc.mode=interactive` to the kernel
command line; `/init` then execs `/bin/sh`.

## Manual probe commands

```sh
./tools/cc-cproc --version
# cproc-linux 0.3.5 (x86_64-linux-gnu) [cproc + QBE]
./tools/cc-cproc -dumpmachine     # x86_64-linux-gnu
./tools/cc-cproc -dumpversion     # 5.1.0
./build/bin/cpp --version         # cpp (Cproc-Linux) 0.3.5
./build/bin/cproc --version       # cproc (Cproc-Linux) 0.3.5
./build/bin/cproc-qbe --version   # cproc-qbe (Cproc-Linux) 0.3.5
./build/bin/qbe --version         # qbe (Cproc-Linux) 0.3.5
for t in as ld ar nm objcopy readelf; do
    ./build/binutils/bin/$t --version | head -n 1
done
# Each reports "GNU ... (GNU Binutils) 2.44".
```
