# Testing

This page describes the 0.2.0 test suites, how to reproduce them, and which
results were independently re-verified during the 2026-12-17 documentation
pass versus reported for the 0.2.0 release.

Summary of the 0.2.0 baseline:

| Check | Result | Status in this repo pass |
|---|---|---|
| `tests/self-test.sh` | 96 passed, 0 failed | Re-verified on 2026-12-17 |
| Upstream cproc golden `runtests` | 196/196 passed | Re-verified on 2026-12-17 |
| QBE `tools/test.sh all` (amd64) | All is fine (85 non-underscore `.ssa` tests) | Re-verified on 2026-12-17 |
| GCC-free Linux 6.12.122 build with `configs/boot-cproc.config` | 681 cproc ok (630 target C + 51 host-tool C), 0 gcc-fallback, 0 cproc errors | As reported for 0.2.0; not re-run in this pass |
| QEMU smoke boot | QEMU rc 33, harness `CPROC_BOOT: RESULT OK` | As reported for 0.2.0; not re-run in this pass |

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

## Self-tests (`tests/self-test.sh`)

Run from the repository root:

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

The script creates and removes a temporary directory under
`${TMPDIR:-/tmp}`, prints `PASS ...`/`FAIL ...` per assertion, and exits
non-zero if any assertion fails. On the 0.2.0 baseline it prints:

```text
self-test: 96 passed, 0 failed
```

The 96 assertions cover:

- **Compiler/frontend regressions through `cproc`** — ranges/designators,
  overflow, statement expressions and evaluation order, `__auto_type`,
  packed structs, flexible array members, transparent unions, label
  scope, sections/weak aliases, hidden visibility, raw top-level asm,
  inline asm basics/goto/regvar/usercopy/kernel ops/lowering, cleanup
  attributes, inline side-effect and CFG cases, compare fusion, zero
  copy, IEEE float handling, frame addresses, prefetch, string variables,
  `strtod`, switch ranges, volatile side effects, barrier/fold-load/shift
  edge cases, and trivial cases;
- **Object-level checks** using `nm`/`objdump`/`readelf` for section and
  weak-symbol handling, hidden symbols, inline-only retention, `BUG`
  metadata (`ud2`, `__bug_table`, `__bug_table` relocations,
  `.discard.reachable`), raw asm data, and shared-rbx put-user lowering;
- **Freestanding test** with no libc and inline-asm syscalls;
- **Kernel codegen checks** through `cc-cproc` with
  `-mcmodel=kernel -mno-sse -fno-pie`: tail calls, frame/stack alignment,
  and huge folded offset relocations;
- **Driver path** for `driver_basic`/`driver_config`, host linking through
  `cproc` (generated host config start/end files and link command),
  `<stddef.h>` lookup, and `-print-file-name=include`;
- **Dependency files**: `-Wp,-MMD,<file> -MP`, rebuilds when a header is
  touched, `-MF`/`-MT`/`-MQ` escaping, and standalone `cpp` dependency
  generation (`-MM`/`-M`/`-MMD`/`-MG`, `-MF -`, system-header filtering);
- **Fail-closed flag handling**: semantic-looking unsupported flags
  (`-fshort-enums`, `-fwrapv`, `-funsigned-bitfields`, `-march=skylake`,
  `-mcmodel=large`, `-mabi=sysv`, `-fdata-sections`) must fail; safe
  negative flags (`-fno-stack-clash-protection -fno-common -fno-PIE`) are
  accepted;
- **No-GCC probes/compilation**: `--version`, `-dumpmachine`,
  `-dumpversion`, `-dM -E`, and `-print-file-name=` do not invoke a fake
  `CPROC_GCC`; C compile + deps, `.S` preprocess/assemble + deps, `.s`
  assembly, `-x assembler`, `-x assembler-with-cpp`, `-m16` (ELF32),
  `-m64` (ELF64), `CPROC_AS` selection/`--32`, bad assembly cleanup, and
  rejection of assembly `-o` with multiple inputs work without invoking
  GCC; host-tool compile+link+deps in one invocation (`hosttool`) also
  avoids GCC;
- **Fallback behavior**: unset/`CPROC_FALLBACK=strict` fails closed on a
  cproc error; `CPROC_FALLBACK=1` with `CPROC_RECORD` records
  `cproc`/`gcc-fallback` lines and warns; an unwritable record path fails
  the compile; concurrent fallback records remain well-formed;
- **Preprocessor regressions**: function-like macro invocation with `(`
  on the next source line, and `#include_next` continuing after the
  current directory.

## Upstream cproc golden suite

The upstream cproc tests are preserved in `toolchain/cproc/test/` and
`toolchain/cproc/test/constraint/` (187 + 9 = 196 cases, with `.qbe`,
`.pp`, or `.err` golden outputs). Run them against the built
`cproc-qbe` without needing to build cproc inside the source tree:

```sh
(cd toolchain/cproc && CCQBE="$PWD/../../build/bin/cproc-qbe" ./runtests)
```

On the 0.2.0 baseline this prints `[PASS] ...` for every test and ends
with:

```text
196/196 tests passed
```

Tests without a `+arch` suffix run as `x86_64-sysv`; a `+arch` suffix in
the test name selects another cproc target name.

## QBE test suite

QBE's own harness is `toolchain/qbe/tools/test.sh`. It compiles generated
assembly with the host compiler and executes the result. On a native amd64
host with the built `build/bin/qbe`, run from the repository root:

```sh
(cd toolchain/qbe && bin="$PWD/../../build/bin/qbe" sh tools/test.sh all)
```

The harness iterates the non-underscore `test/*.ssa` files (85 on the
0.2.0 baseline), and on success ends with:

```text
All is fine!
```

Notes:

- The native `TARGET=""` default selects the built QBE's default target
  (`amd64_sysv` via `toolchain/qbe/config.h`). The suite uses the host
  `cc` to link test asm and runs binaries natively.
- `TARGET=arm64` and `TARGET=rv64` require the corresponding cross
  compiler and `qemu-aarch64`/`qemu-riscv64`; they are not validated as
  part of the Cproc-Linux kernel path in 0.2.0.
- QBE has no i386 runner in `tools/test.sh`; i386 codegen in this fork is
  covered by targeted QBE tests and self-tests rather than a native i386
  suite run.
- `make -C toolchain/qbe check` also runs this suite, but it builds `qbe`
  in the source tree; the command above uses the already-built
  `build/bin/qbe` and avoids writing into `toolchain/qbe`.

## GCC-free kernel build validation

The full procedure is in [building.md](building.md). For the 0.2.0
release, the GCC-free build was validated on a clean Linux 6.12.122 tree
with `configs/boot-cproc.config` as follows:

1. Build the host toolchain and replacement binutils with
   `./tools/build-toolchain.sh` and `./tools/build-binutils.sh`.
2. Prepare a separate Linux 6.12.122 tree:

   ```sh
   make -C /path/to/linux-tree ARCH=x86_64 mrproper
   cp configs/boot-cproc.config /path/to/linux-tree/.config
   ```

3. Arrange failing fake wrappers named `gcc`, `cc`, `g++`, and `clang` at
   the front of `PATH` (for example scripts that log their arguments and
   exit non-zero), so any host-compiler invocation fails and is visible.
4. Run the kernel build with per-file recording enabled so fallback
   attempts cannot hide:

   ```sh
   CPROC_FALLBACK=1 CPROC_RECORD=/tmp/cproc-kernel-results.tsv \
       ./tools/build-kernel.sh /path/to/linux-tree olddefconfig bzImage
   ```

   `tools/build-kernel.sh` sets `CC=HOSTCC=$PWD/tools/cc-cproc`,
   `LD=$PWD/build/binutils/bin/ld`, `AR/NM/OBJCOPY/READELF` to the
   replacement tools, prepends `build/binutils/path` to `PATH`, sets
   `CPROC_AS` to the replacement `as`, and defaults `CPROC_GCC` to
   `/bin/false`. With `CPROC_FALLBACK=1`, `cc-cproc` appends one TSV line
   per C compile: `cproc	ok	...`, `cproc	error	...`, or
   `gcc-fallback	...`.
5. Verify the result. The reported 0.2.0 figures are:

   - **681 cproc ok** (630 target C + 51 host-tool C);
   - **0 gcc-fallback**;
   - **0 cproc errors**.

   No fake wrapper should have been invoked. A fallback row (or a failed
   build caused by a fake wrapper) means the GCC-free claim is broken for
   that file; inspect the TSV record and the compile error.

Re-running the full kernel build is not required to check the toolchain
itself, but it is required to re-establish the 681/0/0 figures on a given
machine and kernel tree. Those figures were reported for the 0.2.0
release and were not re-run during the documentation pass; see
[status.md](status.md).

## QEMU boot validation

After the kernel build succeeds, build the smoke-test initramfs and boot
it:

```sh
LINUX_SRC=/path/to/linux-tree ./tools/mk-initramfs.sh
./tools/boot-qemu.sh /path/to/linux-tree/arch/x86/boot/bzImage probe 90
```

`tools/mk-initramfs.sh` compiles `tools/boot/init.c` and
`tools/boot/hello.c` statically with the host compiler, compiles the
kernel tree's `usr/gen_init_cpio.c`, and writes `build/initramfs.cpio`.
`tools/boot-qemu.sh` writes `build/boot-<tag>.log` and
`build/boot-<tag>.rc`.

The reported 0.2.0 result is:

- QEMU process exit status **33** (init writes `0x10` to `isa-debug-exit`
  at I/O port `0xf4`);
- serial log contains `CPROC_BOOT: RESULT OK`;
- the harness prints `qemu rc=33 harness rc=0` and exits 0.

The init checks printed in the serial log include `getpid`, mounting
`/proc` and `/sys`, reading `/proc/version`, `uname`, `malloc 1MiB` with a
write/read pattern, anonymous `mmap`, `clock_gettime`, `/dev/null`, tmpfs
`/tmp` file create/write/read, a pipe roundtrip, `fork`/`waitpid`, and
`fork`+`execve /bin/hello`. `boot-qemu.sh` returns harness exit 0 only
when `CPROC_BOOT: RESULT OK` appears in the log, 1 for a boot/userspace
failure, and 2 if QEMU did not start or the kernel image is missing.

This boot run was reported for the 0.2.0 release and was not re-run
during the 2026-12-17 documentation pass.

## Manual probe commands

Useful direct checks of the built artifacts:

```sh
./tools/cc-cproc --version
# cproc-linux 0.2.0 (x86_64-linux-gnu) [cproc + QBE]
./tools/cc-cproc -dumpmachine     # x86_64-linux-gnu
./tools/cc-cproc -dumpversion     # 5.1.0
./build/bin/cpp --version         # cpp (Cproc-Linux) 0.2.0
./build/bin/cproc --version       # cproc (Cproc-Linux) 0.2.0
./build/bin/cproc-qbe --version   # cproc-qbe (Cproc-Linux) 0.2.0
./build/bin/qbe --version         # qbe (Cproc-Linux) 0.2.0
for t in as ld ar nm objcopy readelf; do
    ./build/binutils/bin/$t --version | head -n 1
done
# Each reports "GNU ... (GNU Binutils) 2.44".
```
