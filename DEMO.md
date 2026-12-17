# Demo, CI, and release checklist

Short pointers to the reproducible paths around Cproc-Linux 0.3.6.

## No-compiler container demo

[`tools/container/`](tools/container/README.md) builds a Debian image whose
runtime contains **no `gcc`, `clang`, `cc1`, or `collect2` executable**, then
runs the repository's kernel verifiers inside it for Linux 6.12.122 and
7.4-rc7. The kernels are built with failing `gcc`/`cc`/`g++`/`clang`
wrappers first in `PATH`; QEMU boots the results on the host.

```sh
tools/container/run.sh            # build both kernels in the image, boot on host
tools/container/run.sh --no-boot  # no QEMU on this machine
```

The image builder stage still needs a host C compiler to bootstrap cproc,
QBE, `cpp`, the replacement binutils, and the smoke-test helpers. Only
prebuilt binaries plus the GCC freestanding headers and
`crtbegin.o`/`crtend.o` reach the runtime image. Kernel tarballs are never
baked in; the verifiers download them with pinned SHA-256 values and reuse
a host cache.

## CI

[`ci/check.sh`](ci/check.sh) is the provider-neutral entry point; see
[`ci/README.md`](ci/README.md) for packages and job details.

```sh
ci/check.sh --fast                  # toolchain, binutils, self-test, golden, QBE
ci/check.sh --kernel 6.12.122 --boot
ci/check.sh --all --no-boot         # both kernels, no QEMU
```

The fast job needs no QEMU. Kernel jobs call the same
`tools/verify-kernel*.sh` scripts used locally, so downloads stay pinned.
Workflow examples live in [`.github/workflows/ci.yml`](.github/workflows/ci.yml)
and [`.forgejo/workflows/ci.yml`](.forgejo/workflows/ci.yml) (Codeberg/
Forgejo). Neither publishes artifacts, uploads releases, or uses secrets.

## Release source archive

[`tools/make-release.sh`](tools/make-release.sh) produces a versioned source
tarball, its SHA-256 file, and a short manifest:

```sh
tools/make-release.sh
# dist/cproc-linux-0.3.6.tar.gz
# dist/cproc-linux-0.3.6.tar.gz.sha256
# dist/cproc-linux-0.3.6.RELEASE-MANIFEST.txt
```

It refuses a dirty tree unless `--allow-dirty` is passed, includes `VERSION`,
docs, and licenses, and excludes `build/`. It does not publish anything; the
manifest explicitly leaves upload to a manual review step.

## Honest limits

- Bootstrap is not compiler-free: a host C compiler builds the toolchain,
  replacement binutils, Kbuild host tools, and the container image's
  builder stage. The GCC-free claim is about the kernel, musl, and BusyBox C
  code.
- The container demo builds the kernel smoke path, not the full
  musl + BusyBox userland.
- Static userland links still use host GNU `ld`; TLS-using user objects need
  host `as`. See [docs/status.md](docs/status.md).
- Both verified kernels build unpatched, but 7.4-rc7 still reports
  non-fatal `objtool`/modpost warnings; see [docs/testing.md](docs/testing.md).
