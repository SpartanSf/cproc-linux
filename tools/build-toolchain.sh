#!/bin/sh
# Rebuild the host copy of the Cproc-Linux cproc/QBE toolchain + standalone cpp.
# The toolchain itself is bootstrapped with the host C compiler (HOSTCC/CC);
# the resulting compiler/wrapper performs GCC-free kernel target/host builds.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/build
SRC=$ROOT/toolchain
VERSION=$(cat "$ROOT/VERSION" 2>/dev/null || echo unknown)
PGO=${CPROC_PGO_DIR:-}
CC=${HOSTCC:-${HOST_CC:-${CC:-gcc}}}
AS=${AS:-as}
LD=${LD:-ld}
mkdir -p "$BUILD/bin" "$BUILD/obj/cproc" "$BUILD/obj/cpp"
TMP=$(mktemp -d "$BUILD/pgo-tmp.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
if [ -n "$PGO" ]; then
    echo "build-toolchain: PGO corpus requested at $PGO (optional, not shipped/validated)"
fi

# Discover host toolchain include/lib paths for the generated host config.
GCCINC=$("$CC" -print-file-name=include 2>/dev/null || true)
if [ -z "$GCCINC" ] || [ "$GCCINC" = "include" ]; then
    GCCINC=/usr/include
fi
CRTBEGIN=$("$CC" -print-file-name=crtbegin.o 2>/dev/null || true)
if [ -n "$CRTBEGIN" ] && [ "$CRTBEGIN" != "crtbegin.o" ]; then
    GCCLIB=${CRTBEGIN%/*}
else
    GCCLIB=/usr/lib
fi
GCCPLUGIN=$("$CC" -print-file-name=plugin 2>/dev/null || true)
if [ -z "$GCCPLUGIN" ] || [ "$GCCPLUGIN" = "plugin" ]; then
    if [ -d "$GCCLIB/plugin" ]; then
        GCCPLUGIN=$GCCLIB/plugin
    else
        GCCPLUGIN=
    fi
fi
# Host multiarch system include directory (e.g. /usr/include/x86_64-linux-gnu)
# where glibc's bits/ and asm/ headers live on Debian-style hosts.
MULTIARCH=$("$CC" -print-multiarch 2>/dev/null || true)
MULTIARCH_INC=
if [ -n "$MULTIARCH" ] && [ -d "/usr/include/$MULTIARCH" ]; then
    MULTIARCH_INC=/usr/include/$MULTIARCH
fi

# Escape a string for use in a sed replacement with # delimiter.
sed_escape() {
    printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/&/\\&/g' -e 's/#/\\#/g'
}

# Escape a C string literal.
c_escape() {
    printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g'
}

# --- C driver wrapper (replaces the old Python cc-cproc) ---
# Configured host paths are embedded at build time so the driver never has
# to run the host GCC at runtime for include-path or probe queries.
C_GCCINC=$(c_escape "$GCCINC")
C_GCCLIB=$(c_escape "$GCCLIB")
C_GCCPLUGIN=$(c_escape "$GCCPLUGIN")
C_MULTIARCH_INC=$(c_escape "$MULTIARCH_INC")
"$CC" -O2 -g -Wall -Wextra \
    -DCPROC_GCCINC="\"$C_GCCINC\"" \
    -DCPROC_GCCLIB="\"$C_GCCLIB\"" \
    -DCPROC_GCCPLUGIN="\"$C_GCCPLUGIN\"" \
    -DCPROC_VERSION="\"$VERSION\"" \
    -o "$ROOT/tools/cc-cproc" "$ROOT/tools/cc-cproc.c"

# --- preprocessor (Cproc-Linux cpp.c) ---
"$CC" -O2 -g -Wall -Wextra -I"$SRC/cpp" \
    -DCPROC_MULTIARCH_INC="\"$C_MULTIARCH_INC\"" \
    -o "$BUILD/bin/cpp" \
    "$SRC/cpp/cpp.c" "$SRC/cpp/cpp_main.c"

# --- cproc driver + frontend ---
# Generate the host config out of tree; keep toolchain/cproc/config.h as
# the vendored Cproc-Linux guest configuration.
HOSTCONFIG="$BUILD/obj/cproc/config.h"
sed -e "s#@BUILD@#$(sed_escape "$BUILD")#g" \
    -e "s#@AS@#$(sed_escape "$AS")#g" \
    -e "s#@LD@#$(sed_escape "$LD")#g" \
    -e "s#@GCCINC@#$(sed_escape "$GCCINC")#g" \
    -e "s#@GCCLIB@#$(sed_escape "$GCCLIB")#g" \
    "$ROOT/tools/config.h.in" > "$HOSTCONFIG"
export CPROC_HOST_CONFIG="$HOSTCONFIG"

# cproc driver (not performance-critical; no PGO)
make -C "$SRC/cproc" -j"$(nproc)" objdir="$BUILD/obj/cproc" \
    CC="$CC" CFLAGS="-O2 -g -Wall" "$BUILD/obj/cproc/cproc" >/dev/null
cp "$BUILD/obj/cproc/cproc" "$BUILD/bin/"

# cproc-qbe: optional PGO+LTO when CPROC_PGO_DIR points to an external
# training corpus (cproc/*.i and qbe/*.qbe); otherwise a portable -O2 build.
PGO_CFLAGS="-O3 -march=native -fno-plt -flto -Wall"
PGO_CPROC=disabled
PGO_CPROC_OK=0
if [ -n "$PGO" ] && [ -z "${CPROC_NO_PGO:-}" ] && [ -d "$PGO/cproc" ] && \
   ls "$PGO/cproc"/*.i >/dev/null 2>&1; then
    PGO_CPROC=attempted
    GEN="$PGO_CFLAGS -fprofile-generate=$TMP/gcda-cproc"
    OBJ="$TMP/obj-cproc"
    mkdir -p "$OBJ" "$TMP/gcda-cproc"
    if make -C "$SRC/cproc" -j"$(nproc)" objdir="$OBJ" CC="$CC" \
            CFLAGS="$GEN" LDFLAGS="$GEN" "$OBJ/cproc-qbe" >/dev/null 2>&1; then
        train_ok=1
        for f in "$PGO/cproc"/*.i; do
            if ! "$OBJ/cproc-qbe" -s c11 -w -u -t x86_64-sysv - < "$f" >/dev/null 2>&1; then
                train_ok=0
                break
            fi
        done
        if [ "$train_ok" = 1 ]; then
            rm -f "$OBJ"/*.o "$OBJ/cproc-qbe"
            USE="$PGO_CFLAGS -fprofile-use=$TMP/gcda-cproc -fprofile-correction"
            if make -C "$SRC/cproc" -j"$(nproc)" objdir="$OBJ" CC="$CC" \
                    CFLAGS="$USE" LDFLAGS="$USE" "$OBJ/cproc-qbe" >/dev/null 2>&1; then
                cp "$OBJ/cproc-qbe" "$BUILD/bin/"
                PGO_CPROC_OK=1
                PGO_CPROC=used
            fi
        fi
    fi
    if [ "$PGO_CPROC_OK" != 1 ]; then
        echo "build-toolchain: cproc-qbe PGO not used (training/use stage failed); building portable -O2" >&2
        PGO_CPROC="fallback (training failed)"
    fi
fi
if [ "$PGO_CPROC_OK" != 1 ]; then
    make -C "$SRC/cproc" -j"$(nproc)" objdir="$BUILD/obj/cproc" \
        CC="$CC" CFLAGS="-O2 -g -Wall" "$BUILD/obj/cproc/cproc-qbe" >/dev/null
    cp "$BUILD/obj/cproc/cproc-qbe" "$BUILD/bin/"
fi

# --- qbe backend: optional PGO+LTO when CPROC_PGO_DIR is set ---
QBE_SRC="$TMP/qbe"
cp -a "$SRC/qbe" "$QBE_SRC"
make -C "$QBE_SRC" clean >/dev/null 2>&1 || true
PGO_QBE=disabled
PGO_QBE_OK=0
if [ -n "$PGO" ] && [ -z "${CPROC_NO_PGO:-}" ] && [ -d "$PGO/qbe" ] && \
   ls "$PGO/qbe"/*.qbe >/dev/null 2>&1; then
    PGO_QBE=attempted
    QCFLAGS="-std=c99 -O3 -march=native -fno-plt -flto -Wall"
    GEN="$QCFLAGS -fprofile-generate=$TMP/gcda-qbe"
    if make -C "$QBE_SRC" -j"$(nproc)" CC="$CC" CFLAGS="$GEN" LDFLAGS="$GEN" \
            qbe >/dev/null 2>&1; then
        train_ok=1
        for f in "$PGO/qbe"/*.qbe; do
            if ! QBE_CMODEL_KERNEL=1 QBE_NO_ENDBR=1 \
                "$QBE_SRC/qbe" -t amd64_sysv -no-sse - < "$f" >/dev/null 2>&1; then
                train_ok=0
                break
            fi
        done
        if [ "$train_ok" = 1 ]; then
            make -C "$QBE_SRC" clean >/dev/null 2>&1 || true
            USE="$QCFLAGS -fprofile-use=$TMP/gcda-qbe -fprofile-correction"
            if make -C "$QBE_SRC" -j"$(nproc)" CC="$CC" CFLAGS="$USE" \
                    LDFLAGS="$USE" qbe >/dev/null 2>&1; then
                cp "$QBE_SRC/qbe" "$BUILD/bin/qbe"
                PGO_QBE_OK=1
                PGO_QBE=used
            fi
        fi
    fi
    if [ "$PGO_QBE_OK" != 1 ]; then
        echo "build-toolchain: qbe PGO not used (training/use stage failed); building portable -O2" >&2
        PGO_QBE="fallback (training failed)"
    fi
fi
if [ "$PGO_QBE_OK" != 1 ]; then
    rm -rf "$TMP/qbe-base"
    cp -a "$SRC/qbe" "$TMP/qbe-base"
    make -C "$TMP/qbe-base" clean >/dev/null 2>&1 || true
    make -C "$TMP/qbe-base" -j"$(nproc)" CC="$CC" CFLAGS="-std=c99 -O2 -g -Wall -Wextra -Wpedantic" \
        qbe >/dev/null
    cp "$TMP/qbe-base/qbe" "$BUILD/bin/qbe"
fi

echo "built: $BUILD/bin/{cpp,cproc,cproc-qbe,qbe} (version $VERSION; PGO: cproc-qbe=$PGO_CPROC qbe=$PGO_QBE)"
case "$PGO_CPROC$PGO_QBE" in
*attempted*|*fallback*)
    echo "build-toolchain: warning: PGO requested but not fully applied; the training corpus under $PGO is not shipped or validated" >&2
    ;;
esac
if [ -n "$PGO" ]; then
    case "$PGO_CPROC:$PGO_QBE" in
    *disabled*) echo "build-toolchain: warning: PGO corpus missing/disabled for one or both tools (cproc-qbe=$PGO_CPROC qbe=$PGO_QBE)" >&2 ;;
    esac
fi

# --- version consistency gate --------------------------------------------
# tools/cpp, cproc, cproc-qbe, qbe and the cc-cproc wrapper must all report
# the version in VERSION; a stale hard-coded string is a release bug.
mismatch=0
for tool in cpp cproc cproc-qbe qbe; do
    v=$("$BUILD/bin/$tool" --version 2>/dev/null | sed -n '1p' || true)
    case "$v" in
        *"$VERSION"*) ;;
        *) echo "build-toolchain: error: $tool reports '$v', expected version $VERSION" >&2; mismatch=1 ;;
    esac
done
v=$("$ROOT/tools/cc-cproc" --version 2>/dev/null | sed -n '1p' || true)
case "$v" in
    *"$VERSION"*) ;;
    *) echo "build-toolchain: error: cc-cproc reports '$v', expected version $VERSION" >&2; mismatch=1 ;;
esac
[ "$mismatch" -eq 0 ] || exit 1
