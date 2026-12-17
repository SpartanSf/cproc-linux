# CI

`ci/check.sh` is the provider-neutral entry point. It assumes a fresh
checkout, installs nothing, and reads no secrets. Forge workflows install
the packages below and then call it.

## Jobs

| Command | What runs | QEMU? |
|---|---|---|
| `ci/check.sh --fast` | build-toolchain, build-binutils, `tests/self-test.sh`, cproc golden suite, QBE amd64 suite | no |
| `ci/check.sh --kernel 6.12.122` | fast steps **and** `tools/verify-kernel.sh`, build-only | no by default if absent |
| `ci/check.sh --kernel 6.12.122 --boot` | the same verifier with its QEMU boot gate | yes |
| `ci/check.sh --all --no-boot` | both 6.12.122 and 7.4-rc7, build-only | no |
| `ci/check.sh --all --boot` | both kernels with QEMU boots | yes |

The kernel steps call the repository verifiers directly, so they use the
same pinned URLs and SHA-256 values as a local run. A missing QEMU makes
`--kernel` fall back to `CPROC_NO_BOOT=1` unless `--boot` was explicit.
`build/src/*.tar.*` is the only path worth caching; the workflows key that
cache from `ci/source-cache-key.sh`, which reads the pins out of the
verifiers so a changed tarball automatically invalidates the cache.

The fast job intentionally needs no QEMU. A runner without QEMU can still
run `--kernel ... --no-boot` to verify the GCC-free build and compile
records; only the boot assertion is skipped.

## Packages

The GitHub workflow installs these on Ubuntu; the same names work on
Debian stable.

Fast job:

```text
build-essential binutils libc6-dev xz-utils bzip2 cpio curl
ca-certificates patch file
```

Add for kernel jobs:

```text
qemu-system-x86 bc bison flex libelf-dev libzstd-dev
```

`build-essential` supplies the bootstrap compiler (`gcc`) and `make`.
This is the honest limitation: bootstrap still needs a host C compiler.
The kernel, musl, and BusyBox C code are built by cproc/QBE; the verifiers
put failing `gcc`/`cc`/`g++`/`clang` wrappers in `PATH` plus
`CPROC_GCC=/bin/false`.

## Workflows

- `.github/workflows/ci.yml` — GitHub Actions: `fast`, `kernel-6.12` on
  push/PR/manual, and `kernel-7.4` on schedule/manual.
- `.forgejo/workflows/ci.yml` — a Codeberg/Forgejo Actions example. It uses
  the `docker` runner label; adjust `runs-on`/`container` to the label your
  instance provides. It runs the fast job only, with the kernel example
  documented in comments, so it works on small runners.

No workflow uploads artifacts, publishes releases, or uses repository
secrets. Results are visible in the job logs and the verifier summaries
printed by `ci/check.sh`.

## Local use

```sh
# Exactly what the fast CI job does
ci/check.sh --fast

# Full build + boot, like the scheduled Linux 7.4 job
ci/check.sh --all --boot
```

Logs are written to `build/ci/`, alongside the normal `build/` outputs.
The script exits non-zero on the first failed step and prints the failing
log path.
