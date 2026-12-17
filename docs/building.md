# Building

This guide covers building the host toolchain, the replacement binutils,
the self-test suite, a separate Linux kernel tree with the GCC-free path,
and the QEMU boot smoke test.

The host machine in 0.2.0 is expected to be an x86_64 Linux system. Host
tooling writes only into `build/` and the generated `tools/cc-cproc`
binary; these are ignored by Git.

## Prerequisites

Required for bootstrapping the host tools:

- a POSIX shell and standard Unix utilities (`sh`, `make`, `sed`, `mktemp`,
  `nproc`, etc.);
- a host C compiler (`gcc` or an equivalent C compiler) and the host's C
  library headers/crt files. This compiler is used **only** to build the
  toolchain sources (`toolchain/cproc`, `toolchain/qbe`,
  `toolchain/cpp`), the replacement binutils, and `tools/cc-cproc.c`
  itself. The kernel build produced by `tools/build-kernel.sh` does not
  invoke host GCC.

Required for the self-test suite:

- a host C compiler named `gcc` or selectable through `CC` (the harness
  links generated objects and exercises the explicit `CPROC_FALLBACK=1`
  path; see `tests/self-test.sh`). This is independent of the GCC-free
  kernel build claim.

Optional for the QEMU smoke test:

- `qemu-system-x86_64` and `timeout`;
- the host C compiler and a static C library (`-static` glibc, used by
  `tools/mk-initramfs.sh` to build the initramfs `/init` and `/bin/hello`).

Optional for QBE's non-native test targets:

- cross compilers and `qemu-aarch64` / `qemu-riscv64` for arm64/rv64 test
  runs. Those targets are not validated for the Cproc-Linux kernel path
  in 0.2.0.

## Build the host toolchain

```sh
./tools/build-toolchain.sh
```

This script builds:

- `build/bin/cpp` — standalone preprocessor (`toolchain/cpp/cpp.c` +
  `cpp_main.c`);
- `build/bin/cproc` — cproc driver (`toolchain/cproc/driver.c`, `util.c`);
- `build/bin/cproc-qbe` — C frontend;
- `build/bin/qbe` — QBE backend;
- `tools/cc-cproc` — the C Kbuild wrapper compiled from
  `tools/cc-cproc.c`.

It also generates `build/obj/cproc/config.h` from `tools/config.h.in`
using the host compiler's discovered include/library paths. The vendored
`toolchain/cproc/config.h` (Zehnix guest configuration) is not
overwritten.

Environment variables:

| Variable | Default | Meaning |
|---|---|---|
| `HOSTCC` / `CC` | `gcc` | Host bootstrap compiler (`HOSTCC` takes precedence). |
| `AS` | `as` | Assembler path embedded in the generated host cproc configuration. |
| `LD` | `ld` | Linker path embedded in the generated host cproc configuration (host GNU ld for host dynamic links). |
| `CPROC_PGO_DIR` | unset | Optional PGO training corpus directory, containing `cproc/*.i` and `qbe/*.qbe`. |
| `CPROC_NO_PGO` | unset | If set (non-empty), disables the optional PGO builds even when `CPROC_PGO_DIR` is set. |

### Optional PGO

Without PGO, `cproc-qbe` is built with `-O2 -g -Wall` and `qbe` with
`-std=c99 -O2 -g -Wall -Wextra -Wpedantic`. If `CPROC_PGO_DIR` points to a
directory containing `cproc/*.i` and `qbe/*.qbe`, the script runs a
generate/train/use cycle for `cproc-qbe` (with
`-O3 -march=native -fno-plt -flto` and profile data) and for `qbe` (with
`-std=c99 -O3 -march=native -fno-plt -flto`). It falls back to the portable
build if the PGO training corpus is missing or a stage fails. PGO produces
host-specific binaries (`-march=native`), so it is optional and not
required for reproducing the tests.

## Build the replacement binutils

```sh
./tools/build-binutils.sh
```

This builds `build/binutils/bin/{as,ld,ar,nm,objcopy,readelf}` from
`toolchain/binutils/*.c` using the minimal headers in
`toolchain/binutils/inc/`. It uses `HOSTCC` (default `gcc`; note this
script does not fall back to `CC`).

It also creates `build/binutils/path/` containing symlinks for `as`, `ar`,
`nm`, `objcopy`, and `readelf`, but **not** `ld`. Path usage:

```sh
# Expose as/ar/nm/objcopy/readelf in PATH and use the custom assembler:
PATH="$PWD/build/binutils/path:$PATH" CPROC_AS="$PWD/build/binutils/bin/as" \
    ./tools/cc-cproc -c -mcmodel=kernel -mno-sse -fno-pie -o out.o in.c

# Use the replacement linker explicitly for static/relocatable kernel links:
build/binutils/bin/ld -r -o combined.o a.o b.o
```

Host-tool final dynamic links through `cc-cproc` intentionally continue to
use the host GNU `ld` (embedded as `@LD@` in the generated cproc host
configuration). `ld` is omitted from `build/binutils/path/` for that
reason. The replacement `ld` is scoped to the kernel build's
static/relocatable target links.

The scripts keep GNU Binutils 2.44-compatible `--version` output so Linux
Kbuild/Kconfig version checks work.

## Run the self-tests

```sh
./tests/self-test.sh
```

Expected result on the 0.2.0 baseline: `self-test: 96 passed, 0 failed`.
The suite needs the host `gcc` (or `CC=<compiler>`) for linking test
binaries and for the explicit fallback-path checks; `CPROC`, `CPP`, and
`DRIVER` can override the tested binaries. See [testing.md](testing.md)
for details.

## Build a Linux kernel tree

No Linux kernel source tree is bundled with Cproc-Linux. Obtain a separate
Linux 6.12.x tree; the shipped configurations were captured against Linux
6.12.122 and other versions are not validated.

Build the host toolchain and replacement binutils first, then:

```sh
make -C /path/to/linux-tree ARCH=x86_64 mrproper
cp configs/boot-cproc.config /path/to/linux-tree/.config
./tools/build-kernel.sh /path/to/linux-tree olddefconfig bzImage
```

`tools/build-kernel.sh` runs `make` in the kernel tree with
`ARCH=x86_64`, `CC=$ROOT/tools/cc-cproc`, `HOSTCC=$ROOT/tools/cc-cproc`,
`HOSTCFLAGS` default
`"-D__GNUC__=4 -D__GNUC_MINOR__=2 -D__GNUC_PATCHLEVEL__=0"`, and (when
`build/binutils/bin/as` and `ld` exist) `LD/AR/NM/OBJCOPY/READELF` pointing
at the replacement tools plus `PATH="$ROOT/build/binutils/path:$PATH"` and
`CPROC_AS=$ROOT/build/binutils/bin/as`.

Environment variables:

| Variable | Default | Meaning |
|---|---|---|
| `JOBS` | `$(nproc)` | Parallel make job count. |
| `HOSTCFLAGS` | `-D__GNUC__=4 -D__GNUC_MINOR__=2 -D__GNUC_PATCHLEVEL__=0` | Passed to Kbuild; selects the GCC-4.2 compatibility view of host glibc headers for host-tool C compilation. |
| `CPROC_GCC` | `/bin/false` | Host compiler name passed to `cc-cproc`; `/bin/false` ensures any accidental explicit fallback fails instead of invoking GCC. |
| `CPROC_AS` | `build/binutils/bin/as` when binutils were built | Assembler used by `cc-cproc` for `.S`/`.s` inputs. |

Additional arguments after `<kernel-tree>` are passed to `make`, for
example `olddefconfig bzImage`, or just `bzImage` after editing `.config`.

Other captured configurations:

- `configs/cproc-tiny.config` — smaller cproc-target configuration
  (no initrd, printk, or multiuser);
- `configs/boot-tiny.config` — captured host-GCC 14.2.0 reference
  configuration.

The kernel build itself sets `CC=HOSTCC=tools/cc-cproc`, so target C and
native host-tool C are both compiled by cproc/QBE without invoking host
GCC. The toolchain binaries used at this stage were built earlier by
`tools/build-toolchain.sh`. Replace or delete any stale `tools/cc-cproc`
only by rebuilding with `tools/build-toolchain.sh` (it is generated and
ignored by Git).

## QEMU boot smoke test

After building the kernel tree:

```sh
LINUX_SRC=/path/to/linux-tree ./tools/mk-initramfs.sh
./tools/boot-qemu.sh /path/to/linux-tree/arch/x86/boot/bzImage probe 90
```

`tools/mk-initramfs.sh`:

- writes `build/initramfs.cpio` by default (optional argument overrides the
  output path);
- looks for the kernel source at `LINUX_SRC`, defaulting to
  `<repo>/linux` if unset;
- compiles `tools/boot/init.c` and `tools/boot/hello.c` with
  `CC=${HOSTCC:-${CC:-gcc}}` as static non-PIE binaries, and compiles the
  kernel's `usr/gen_init_cpio.c`;
- requires the host compiler to support `-static` (a static host C library
  must be installed).

`tools/boot-qemu.sh <bzImage> <tag> [timeout-seconds]` boots with
`qemu-system-x86_64 -machine pc -m 512M -smp 1 -no-reboot`, serial console
on stdio, and the `isa-debug-exit` device at `0xf4`. It writes
`build/boot-<tag>.log` and `build/boot-<tag>.rc`. The harness exits 0 when
the log contains `CPROC_BOOT: RESULT OK`, 1 when the kernel ran but a
userspace check failed or boot did not complete, and 2 when QEMU did not
start or the kernel path is missing. The underlying QEMU process is
expected to return 33 because init writes `0x10` to `isa-debug-exit`; the
harness converts that to exit status 0 when the log matches. If
`build/initramfs.cpio` is missing, `boot-qemu.sh` invokes
`mk-initramfs.sh` automatically (with `LINUX_SRC` from the environment or
the default `<repo>/linux`).

## Clean rebuild notes

All generated host artifacts live under `build/` or at `tools/cc-cproc`:

```sh
rm -rf build tools/cc-cproc
./tools/build-toolchain.sh
./tools/build-binutils.sh
./tests/self-test.sh
```

Do not overwrite `toolchain/cproc/config.h`; it is the checked-in Zehnix
guest configuration. The host build configuration is generated into
`build/obj/cproc/config.h`.
