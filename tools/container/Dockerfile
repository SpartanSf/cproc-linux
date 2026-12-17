# syntax=docker/dockerfile:1
#
# Cproc-Linux no-compiler container demo.
#
# The builder stage needs a host C compiler to bootstrap cproc, QBE, cpp,
# the replacement binutils, and the tiny smoke-test helpers.  The runtime
# stage receives only those prebuilt binaries plus the GCC-provided
# freestanding headers and crtbegin/crtend objects; it contains no gcc,
# clang, cc1, collect2, or other compiler executable.  Kernel builds in the
# runtime stage therefore exercise the same failing-wrapper guarantees as
# tools/verify-kernel*.sh.
#
# Build from the repository root (the host script does this):
#   docker build -f tools/container/Dockerfile -t cproc-linux-demo .
#
# Both stages use the same base tag so the paths embedded in cc-cproc and
# build/obj/cproc/config.h remain valid.  Pass --build-arg
# DEBIAN_IMAGE=debian:trixie-slim to pin a suite explicitly.
ARG DEBIAN_IMAGE=debian:stable-slim

FROM ${DEBIAN_IMAGE} AS builder
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential libc6-dev binutils libelf-dev libzstd-dev \
        bc bison flex xz-utils gzip tar patch file ca-certificates curl \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /opt/cproc-linux
COPY . .

# Bootstrap the toolchain once.  The resulting build/ is copied to the
# runtime stage; no downloaded kernel tarballs exist at this point.
RUN ./tools/build-toolchain.sh && ./tools/build-binutils.sh

# Smoke-test userspace and a tiny initramfs writer, built here so the
# runtime image can assemble a boot image without any compiler.
RUN mkdir -p /opt/cproc-bootstrap \
    && cc -static -O2 -no-pie -o /opt/cproc-bootstrap/init tools/boot/init.c \
    && cc -static -O2 -no-pie -o /opt/cproc-bootstrap/hello tools/boot/hello.c \
    && cc -static -O2 -o /opt/cproc-bootstrap/gen-init-cpio \
         tools/container/gen_init_cpio.c

# Stage the compiler-provided freestanding headers and crt objects at the
# same absolute paths recorded by tools/build-toolchain.sh (CPROC_GCCINC /
# CPROC_GCCLIB and build/obj/cproc/config.h).  Only these files are copied
# into the runtime stage, never GCC's executables.
RUN set -eux; \
    inc="$(cc -print-file-name=include)"; \
    lib="$(dirname "$(cc -print-file-name=crtbegin.o)")"; \
    mkdir -p "/gcc-support$inc" "/gcc-support$lib"; \
    cp -a "$inc/." "/gcc-support$inc/"; \
    cp "$lib/crtbegin.o" "$lib/crtend.o" "/gcc-support$lib/"; \
    test -f "/gcc-support$inc/stddef.h"; \
    test -f "/gcc-support$lib/crtbegin.o"

FROM ${DEBIAN_IMAGE} AS runtime
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        make libc6-dev binutils binutils-dev libelf-dev libzstd-dev \
        bc bison flex xz-utils gzip tar cpio patch file ca-certificates curl \
    && rm -rf /var/lib/apt/lists/*

# Prebuilt toolchain + source tree, then the compiler-support files at the
# exact paths embedded at bootstrap time.  No compiler executables follow.
COPY --from=builder /opt/cproc-linux /opt/cproc-linux
COPY --from=builder /opt/cproc-bootstrap /opt/cproc-bootstrap
COPY --from=builder /gcc-support/usr/lib/gcc /usr/lib/gcc
COPY tools/container/in-container-build.sh /usr/local/bin/cproc-container-build
RUN chmod 755 /usr/local/bin/cproc-container-build

# Fail the image build if a compiler slipped in.  ld/as are allowed: the
# kernel's host-tool links need the host linker, and the target kernel link
# uses the replacement binutils explicitly.
RUN set -eu; \
    for c in gcc cc g++ c++ clang clang++ cc1 cc1plus collect2 lto1; do \
        if command -v "$c" >/dev/null 2>&1; then \
            echo "unexpected compiler executable in runtime image: $c" >&2; \
            exit 1; \
        fi; \
    done; \
    command -v ld >/dev/null; \
    command -v as >/dev/null; \
    /opt/cproc-linux/tools/cc-cproc --version

WORKDIR /work
ENTRYPOINT ["/usr/local/bin/cproc-container-build"]
CMD ["/out"]
