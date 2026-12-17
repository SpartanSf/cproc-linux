#!/bin/sh
# Build static musl 1.2.5 (headers + libc.a + crt1.o/crti.o/crtn.o) with the
# shared Cproc-Linux toolchain, without gcc/clang compiling musl code.
#
# Output prefix: build/musl/{include,lib}
# Working tree:  build/musl-work/ (patched musl source, objects, logs)
# Shared toolchain binaries used (read-only):
#   build/bin/cpp, build/bin/cproc, build/bin/cproc-qbe, build/bin/qbe,
#   build/binutils/bin/as, build/binutils/bin/ar
#
# Reproducible local changes:
#  - toolchain/cpp, toolchain/cproc, toolchain/qbe, toolchain/binutils carry
#    the folded cpp token-boundary, cproc musl-support (long double as
#    double, () prototype compatibility, VLA alloc ordering, extern
#    weak/hidden asm) and replacement ar duplicate-member fixes; the
#    historical patch files are archived under tools/patches/folded/.
#  - tools/patches/musl-cproc.patch (musl LDBL macros, signal.h macro
#    self-reference rename, semctl aggregate va_arg, crti/crtn .init/.fini flags)
#  - build/musl-work/src/src/complex and src/math/x86_64 are excluded:
#    cproc has no _Complex support, and the x86_64 math asm/inline-asm uses
#    x87/SSE constraints/instructions the replacement assembler lacks.
# musl's Makefile uses the shared tools/cproc-musl-helper wrapper around
# build/bin/cproc (CPROC_MUSL_PREFIX selects the shared driver's musl mode).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/build
SRC=$BUILD/src/musl-1.2.5
WORK=$BUILD/musl-work
PREFIX=$BUILD/musl
PATCHES=$ROOT/tools/patches

SHARED_CPP=$BUILD/bin/cpp
SHARED_CPROC=$BUILD/bin/cproc
SHARED_CPROC_QBE=$BUILD/bin/cproc-qbe
SHARED_QBE=$BUILD/bin/qbe
SHARED_AS=$BUILD/binutils/bin/as
SHARED_AR=$BUILD/binutils/bin/ar
MUSL_VERSION=1.2.5
MUSL_TARBALL=$BUILD/src/musl-$MUSL_VERSION.tar.gz
# Official release tarball.  The Buildroot source mirror below serves the
# identical bytes (same SHA-256); it is used only if the official host is
# unreachable.  Provenance: docs/attribution.md.
MUSL_URL=https://musl.libc.org/releases/musl-$MUSL_VERSION.tar.gz
MUSL_MIRROR_URL=https://sources.buildroot.net/musl/musl-$MUSL_VERSION.tar.gz
MUSL_SHA256=a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4

log() { echo "build-musl: $*"; }
die() { echo "build-musl: error: $*" >&2; exit 1; }

# --- check shared toolchain (read-only) ---
for f in "$SHARED_CPP" "$SHARED_CPROC" "$SHARED_CPROC_QBE" "$SHARED_QBE" \
         "$SHARED_AS" "$SHARED_AR" "$ROOT/tools/cproc-musl-helper" \
         "$ROOT/tools/musl-cc"; do
    [ -x "$f" ] || die "missing shared toolchain artifact: $f (run tools/build-toolchain.sh and tools/build-binutils.sh first)"
done
AR=$SHARED_AR
AS=$SHARED_AS

# --- musl source (pinned official tarball, verified before extraction) ---
mkdir -p "$BUILD/src"
if [ ! -d "$SRC" ]; then
    log "fetching musl $MUSL_VERSION (verifying sha256)"
    "$ROOT/tools/fetch-verified.sh" "$MUSL_URL" "$MUSL_SHA256" \
        "$MUSL_TARBALL" "$MUSL_MIRROR_URL"
    tar -xzf "$MUSL_TARBALL" -C "$BUILD/src"
else
    log "using existing musl source tree $SRC"
fi
[ -f "$SRC/include/features.h" ] && [ "$(cat "$SRC/VERSION" 2>/dev/null || true)" = "$MUSL_VERSION" ] \
    || die "unexpected musl source tree: $SRC"

# --- clean work dir ---
rm -rf "$WORK"
mkdir -p "$WORK"

# --- prepare patched musl build tree ---
log "preparing musl source tree and build config"
cp -a "$SRC" "$WORK/src"
patch -s -d "$WORK/src" -p1 < "$PATCHES/musl-cproc.patch"
# Disabled features: cproc lacks _Complex; x86_64 math asm uses x87/SSE
# instructions/inline-asm constraints not supported by replacement as.
rm -rf "$WORK/src/src/complex" "$WORK/src/src/math/x86_64"

cat > "$WORK/config.mak" <<EOF
ARCH = x86_64
prefix = $PREFIX
exec_prefix = \$(prefix)
bindir = \$(exec_prefix)/bin
includedir = \$(prefix)/include
libdir = \$(prefix)/lib
syslibdir = /lib
CC = $ROOT/tools/cproc-musl-helper
AR = $AR
RANLIB = $AR s
CFLAGS_C99FSE = -std=c99 -nostdinc
CFLAGS_AUTO =
CFLAGS_NOSSP =
CFLAGS_MEMOPS =
CFLAGS =
CPPFLAGS =
LDFLAGS =
LDFLAGS_AUTO =
SHARED_LIBS =
EOF

# --- build libc.a + static crt ---
log "building libc.a and crt files with cproc/QBE/replacement as"
BUILDLOG=$WORK/build.log
if ! (cd "$WORK" && PATH="$ROOT/build/binutils/path:$PATH" \
        CPROC_MUSL_PREFIX="$PREFIX" CPROC_MUSL_AS="$AS" \
        make -s -f "$WORK/src/Makefile" \
        srcdir="$WORK/src" ARCH=x86_64 -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)" \
        lib/libc.a lib/crt1.o lib/crti.o lib/crtn.o) >"$BUILDLOG" 2>&1; then
    tail -n 60 "$BUILDLOG" >&2
    die "musl library build failed (log: $BUILDLOG)"
fi

# --- install headers + libraries into build/musl ---
log "installing headers and libraries into $PREFIX"
rm -rf "$PREFIX/include" "$PREFIX/lib"
mkdir -p "$PREFIX/include" "$PREFIX/lib"
if ! (cd "$WORK" && PATH="$ROOT/build/binutils/path:$PATH" \
        CPROC_MUSL_PREFIX="$PREFIX" CPROC_MUSL_AS="$AS" \
        make -s -f "$WORK/src/Makefile" \
        srcdir="$WORK/src" ARCH=x86_64 install-headers) >>"$BUILDLOG" 2>&1; then
    tail -n 60 "$BUILDLOG" >&2
    die "musl header install failed (log: $BUILDLOG)"
fi
cp "$WORK/lib/libc.a" "$WORK/lib/crt1.o" "$WORK/lib/crti.o" "$WORK/lib/crtn.o" \
    "$PREFIX/lib/"
for l in m rt pthread crypt util xnet resolv dl; do
    rm -f "$PREFIX/lib/lib$l.a"
    "$AR" rc "$PREFIX/lib/lib$l.a"
done

# --- smoke test (no gcc/clang) ---
SMOKE=$WORK/smoke.c
SMOKE_BIN=$WORK/smoke
printf '#include <stdio.h>\n#include <stdlib.h>\nint main(void){char *p=malloc(16);snprintf(p,16,"musl-cproc");printf("%s smoke\\n",p);free(p);return 0;}\n' >"$SMOKE"
"$ROOT/tools/musl-cc" -o "$SMOKE_BIN" "$SMOKE"
"$SMOKE_BIN" >/dev/null

# --- userland test suite (tests/musl) ---
log "running tests/musl against $PREFIX"
"$ROOT/tools/verify-musl.sh" || die "musl userland test suite failed"

log "done"
ls -l "$PREFIX/lib/libc.a" "$PREFIX/lib/crt1.o" "$PREFIX/lib/crti.o" "$PREFIX/lib/crtn.o"
echo "build-musl: headers: $(find "$PREFIX/include" -type f | wc -l) files in $PREFIX/include"
echo "build-musl: object count: $(find "$WORK/obj" -name '*.o' | wc -l)"
