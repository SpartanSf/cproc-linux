# No-compiler container demo

This directory builds a Debian-based image that can compile Linux 6.12.122
and 7.4-rc7 with Cproc-Linux while containing **no `gcc`, `clang`, `cc1`,
`collect2`, or other compiler executable**. The kernel builds run the
repository's normal verifiers with failing `gcc`/`cc`/`g++`/`clang`
wrappers in `PATH`, so a host-compiler fallback would fail loudly. The
resulting `bzImage` files are then booted by QEMU on the host.

The point is narrower than "bootstrapping without a compiler". Building
cproc, QBE, `cpp`, the replacement binutils, and the tiny smoke-test
helpers still needs a host C compiler, and that compiler lives in a
separate **builder stage**. Only its prebuilt binaries, the GCC-provided
freestanding headers, and `crtbegin.o`/`crtend.o` are copied into the
runtime image. musl and BusyBox are not built by this demo; it uses the
kernel smoke initramfs.

## Quick start

From the repository root:

```sh
tools/container/run.sh
```

This will:

1. build `cproc-linux-demo:<VERSION>` from
   `tools/container/Dockerfile`;
2. run `tools/verify-kernel.sh` and `tools/verify-kernel-7.4.sh` with
   `CPROC_NO_BOOT=1` inside the runtime image;
3. write both kernels, their summaries, logs, and a smoke initramfs to
   `build/container-out/`;
4. boot both kernels on the host with `tools/boot-qemu.sh`, requiring
   `CPROC_BOOT: RESULT OK` for each.

Use `--no-boot` to skip QEMU (useful on a machine without it), `--no-build`
to reuse an existing image, or `--rebuild` to bypass the Docker build cache.
Set `CONTAINER_ENGINE=podman` to force Podman; otherwise Docker is preferred.

## What is in the image

The runtime stage installs only kernel-build support packages:

```text
make libc6-dev binutils binutils-dev libelf-dev libzstd-dev
bc bison flex xz-utils gzip tar cpio patch file ca-certificates curl
```

It also contains:

- `/opt/cproc-linux` — the source tree and the prebuilt `build/bin`,
  `build/binutils`, and `tools/cc-cproc` from the builder stage;
- `/usr/lib/gcc/x86_64-linux-gnu/<version>/include` — the compiler's
  freestanding headers (`stddef.h`, `stdarg.h`, `float.h`, …) and
  `crtbegin.o`/`crtend.o`, copied because cproc's host-tool link path
  records those paths at bootstrap time;
- `/opt/cproc-bootstrap/init`, `hello`, and `gen-init-cpio` — prebuilt
  static smoke-test binaries and a small newc cpio writer.

Kernel tarballs are **not** baked into the image. The in-container verifier
downloads them with the same pinned URLs and SHA-256 checks as a normal
run, and `run.sh` mounts `build/container-cache` at `/cache` so verified
tarballs are reused across runs. Extracted kernel trees stay inside the
container and are discarded when it exits.

## Outputs

`build/container-out/` contains:

```text
container-summary.txt
initramfs.cpio
linux-6.12.122/{bzImage,vmlinux,verify-summary.txt,kernel-build.log,compile-results.tsv}
linux-7.4-rc7/{bzImage,vmlinux,verify-summary.txt,kernel-build.log,compile-results.tsv}
```

Host boot logs are written to `build/boot-container-6.12.log` and
`build/boot-container-7.4.log`.

## Relationship to CI and release checks

`CPROC_NO_BOOT=1` is also what lets CI run the same verifier on a runner
without QEMU. See [`ci/README.md`](../../ci/README.md) and the top-level
[`DEMO.md`](../../DEMO.md).

## Limitations

- This uses the smoke initramfs, not the cproc-built musl + BusyBox
  userland. Building those needs the full userland path and is outside the
  container demo.
- The builder and runtime stages must use the same Debian base tag, because
  `cc-cproc` and `build/obj/cproc/config.h` embed the builder's GCC include
  and library paths. `DEBIAN_IMAGE` can pin a suite or digest for both
  stages.
- The image still carries host GNU `ld`/`as` for host-tool links; the
  target kernel link and assembly use the replacement binutils through the
  verifier, as in a normal build.
- `sha256sum`, `tar`, `xz`, `gzip`, `cpio`, `make`, and the other listed
  packages remain; they are tools, not compilers.
