#!/bin/sh
# Build a static BusyBox 1.37.0 with the shared Cproc-Linux toolchain
# against the cproc-built static musl libc.  No gcc/clang compiles BusyBox
# C code: every BusyBox C/asm compile goes through build/busybox-work/musl-cc
# (shared build/bin/cpp -> cproc-qbe -> qbe -> build/binutils/bin/as, host
# GNU ld for links).  Host cc is used only for BusyBox's kconfig/build-script
# host tools.
#
# Outputs:
#   build/busybox/busybox          stripped static ELF
#   build/busybox/root/            make-install layout (bin/busybox, symlinks,
#                                  bin/sh -> busybox, sbin/init, ...)
# Work tree (safe to delete/recreate):
#   build/busybox-work/musl-cc     generated compiler/linker wrapper
#   build/busybox-work/bb-obj/     out-of-tree BusyBox build
# Source tree:
#   build/src/busybox-1.37.0/      extracted pristine (no source patch needed)
#
# Shared toolchain prerequisites (read-only):
#   build/musl/{include,lib} from tools/build-musl.sh
#   build/bin/{cpp,cproc,cproc-qbe,qbe} from tools/build-toolchain.sh
#   build/binutils/{bin,path}/ from tools/build-binutils.sh
# The BusyBox-required compiler fixes are folded into the shared toolchain
# (provenance archived in tools/patches/folded/):
#   busybox-cpp-rescan.patch     cpp argument rescan/hide-set fix
#   busybox-cproc-rodata.patch   string literals in non-mergeable .rodata
# The former BusyBox source patch (suppressing the _Pragma visibility
# macros under __cproc__) is retired: the preprocessor now evaluates
# _Pragma and ignores GCC visibility pragmas, so include/platform.h builds
# unmodified.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/build
SRC=$BUILD/src/busybox-1.37.0
WORK=$BUILD/busybox-work
OBJ=$WORK/bb-obj
OUT=$BUILD/busybox
CONFIG=$ROOT/tools/busybox-cproc.config
HOSTCC=${HOSTCC:-${HOST_CC:-gcc}}
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
BUSYBOX_VERSION=1.37.0
BUSYBOX_TARBALL=$BUILD/src/busybox-$BUSYBOX_VERSION.tar.bz2
# Official release tarball; the Buildroot mirror below is byte-identical
# (same SHA-256) and is used only if busybox.net is unreachable.
BUSYBOX_URL=https://busybox.net/downloads/busybox-$BUSYBOX_VERSION.tar.bz2
BUSYBOX_MIRROR_URL=https://sources.buildroot.net/busybox/busybox-$BUSYBOX_VERSION.tar.bz2
# Published at https://busybox.net/downloads/busybox-1.37.0.tar.bz2.sha256
BUSYBOX_SHA256=3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4

log() { echo "build-busybox: $*"; }
die() { echo "build-busybox: error: $*" >&2; exit 1; }

# --- prerequisites from the shared (read-only) build tree ---
[ -f "$BUILD/musl/lib/libc.a" ] || die "missing build/musl/lib/libc.a (run tools/build-musl.sh first)"
[ -d "$BUILD/musl/include" ] || die "missing build/musl/include"
for f in "$BUILD/bin/cpp" "$BUILD/bin/cproc" "$BUILD/bin/cproc-qbe" "$BUILD/bin/qbe" \
         "$BUILD/binutils/bin/as" "$BUILD/binutils/bin/ar"; do
    [ -x "$f" ] || die "missing shared toolchain artifact: $f (run tools/build-toolchain.sh and tools/build-binutils.sh first)"
done
[ -f "$CONFIG" ] || die "missing $CONFIG"
command -v ld >/dev/null 2>&1 || die "host GNU ld not found"

mkdir -p "$BUILD/src" "$WORK"

# --- BusyBox source (pinned release tarball, verified before extraction) ---
if [ ! -d "$SRC" ]; then
    log "fetching BusyBox $BUSYBOX_VERSION (verifying sha256)"
    "$ROOT/tools/fetch-verified.sh" "$BUSYBOX_URL" "$BUSYBOX_SHA256" \
        "$BUSYBOX_TARBALL" "$BUSYBOX_MIRROR_URL"
    tar -xjf "$BUSYBOX_TARBALL" -C "$BUILD/src"
else
    log "using existing BusyBox source tree $SRC"
fi
[ -f "$SRC/Makefile" ] && [ -f "$SRC/Config.in" ] || die "unexpected BusyBox source tree: $SRC"

# --- compiler/linker wrapper (no gcc/clang compiling BusyBox) ---
cat > "$WORK/musl-cc" <<'EOF'
#!/bin/sh
# cproc/musl compiler wrapper for the BusyBox build (POSIX shell).
# No gcc/clang is invoked for C compilation: shared build/bin/cpp ->
# cproc-qbe -> qbe -> build/binutils/bin/as -> host GNU ld (via shared
# build/bin/cproc in CPROC_MUSL_PREFIX musl mode).
set -eu
HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
PREFIX=$ROOT/build/musl
CPROC=$ROOT/build/bin/cproc
if [ ! -x "$CPROC" ] || [ ! -f "$PREFIX/lib/libc.a" ]; then
    echo "musl-cc: shared toolchain/musl missing (run tools/build-musl.sh first)" >&2
    exit 1
fi
export CPROC_MUSL_PREFIX="$PREFIX"
PATH="$ROOT/build/binutils/path:$PATH"
export PATH

# Build an eval-safe word list (single-quoted) without bash arrays.
LIST=
quote() {
    printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}
add() {
    LIST="$LIST $(quote "$1")"
}

for a in "$@"; do
    case "$a" in
        # BusyBox/kbuild passes -Wp,-MD,<depfile>; the local cpp takes -MD -MF.
        -Wp,-MD,*)
            add -MD
            add -MF
            add "${a#-Wp,-MD,}" ;;
        -Wp,-MMD,*)
            add -MMD
            add -MF
            add "${a#-Wp,-MMD,}" ;;
        *) add "$a" ;;
    esac
done
printf '%s\n' "$*" >> "$HERE/cc.log"
eval "set -- $LIST"

# BusyBox partial links use "$(CC) -nostdlib -r ...": plain GNU ld -r.
for a in "$@"; do
    if [ "$a" = "-r" ]; then
        LIST=
        for b in "$@"; do
            [ "$b" = "-nostdlib" ] && continue
            add "$b"
        done
        eval "set -- $LIST"
        exec ld "$@"
    fi
done

# BusyBox trylink wraps archives with -Wl,--start-group ... --end-group.
# The cproc driver collects all -Wl flags ahead of inputs, losing group
# placement; perform grouped final links directly with host GNU ld in the
# original argument order.
has_group=0
for a in "$@"; do
    [ "$a" = "-Wl,--start-group" ] && has_group=1
done
if [ "$has_group" = 1 ]; then
    add_wl() {
        _oldifs=$IFS
        IFS=,
        set -f
        # shellcheck disable=SC2086
        set -- $1
        IFS=$_oldifs
        for part in "$@"; do
            add "$part"
        done
    }
    LIST=
    while [ "$#" -gt 0 ]; do
        a=$1
        case "$a" in
            -o|-L)
                shift
                add "$a"
                add "$1" ;;
            -static|-s) add "$a" ;;
            -Wl,*)
                add_wl "${a#-Wl,}" ;;
            -l*) add "$a" ;;
            -L*) add "$a" ;;
            -pthread) add -lpthread ;;
            *.o|*.a|*/*.o|*/*.a) add "$a" ;;
            -I*|-D*|-U*|-f*|-W*|-O*|-g|-g*|-std=*|-c|-include|-nostdinc|-pedantic|-pipe|-m*) ;;
            -nostdlib) ;;
            *) [ -e "$a" ] && add "$a" ;;
        esac
        shift
    done
    eval "set -- $LIST"
    exec ld -z noexecstack -L"$PREFIX/lib" \
        "$PREFIX/lib/crt1.o" "$PREFIX/lib/crti.o" \
        "$@" -lc "$PREFIX/lib/crtn.o"
fi

exec "$CPROC" -I"$PREFIX/include" -idirafter /usr/include -idirafter /usr/include/x86_64-linux-gnu "$@"
EOF
chmod +x "$WORK/musl-cc"
rm -f "$WORK/cc.log"

# --- BusyBox configure + build (out of tree) ---
log "configuring BusyBox"
rm -rf "$OBJ"
mkdir -p "$OBJ"
cp "$CONFIG" "$OBJ/.config"
yes '' | make -C "$SRC" O="$OBJ" HOSTCC="$HOSTCC" oldconfig >"$WORK/config.log" 2>&1 \
    || { tail -n 40 "$WORK/config.log" >&2; die "oldconfig failed"; }

log "building BusyBox with cproc/QBE + musl"
if ! make -C "$SRC" O="$OBJ" \
        CC="$WORK/musl-cc" HOSTCC="$HOSTCC" \
        -j"$JOBS" -k >"$WORK/build.log" 2>&1; then
    tail -n 80 "$WORK/build.log" >&2
    die "BusyBox build failed (log: $WORK/build.log)"
fi
[ -f "$OBJ/busybox" ] || die "BusyBox build did not produce $OBJ/busybox"

# --- stage outputs ---
log "staging $OUT/busybox and $OUT/root/"
rm -rf "$OUT"
mkdir -p "$OUT"
cp "$OBJ/busybox" "$OUT/busybox"
make -C "$SRC" O="$OBJ" CC="$WORK/musl-cc" HOSTCC="$HOSTCC" \
    CONFIG_PREFIX="$OUT/root" install >"$WORK/install.log" 2>&1 \
    || { tail -n 40 "$WORK/install.log" >&2; die "BusyBox install staging failed"; }

# --- smoke test ---
log "running smoke tests"
BB=$OUT/busybox
[ -x "$BB" ] || die "missing $BB"
if command -v file >/dev/null 2>&1; then
    file "$BB" | grep -q 'statically linked' || die "busybox is not a static ELF"
fi
applets=$("$BB" --list | wc -l)
[ "$applets" -ge 50 ] || die "too few applets: $applets"
for a in ash sh init mount umount cat ls echo printf uname hostname dmesg free \
         sleep kill ps true false test grep sed head tail wc tr cut env id \
         chmod ln rm cp mv mkdir rmdir mknod touch more sync poweroff reboot \
         halt switch_root setsid cttyhack find xargs date mktemp \
         basename dirname seq od hexdump stat dd du df readlink realpath \
         expr; do
    "$BB" --list | grep -qx "$a" || die "missing applet: $a"
done
"$BB" uname >/dev/null
"$BB" id >/dev/null
for a in mount init poweroff halt reboot dmesg free hostname grep sed ls cat \
         echo printf uname sleep kill ps switch_root setsid cttyhack ash; do
    "$BB" "$a" --help >/dev/null 2>&1 || die "applet --help failed: $a"
done

TMP=$(mktemp -d "${TMPDIR:-/tmp}/busybox-smoke.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
D=$TMP/d
"$BB" mkdir -p "$D"
"$BB" echo hi > "$D/f"
[ "$("$BB" cat "$D/f")" = hi ] || die "cat/echo test failed"
"$BB" cp "$D/f" "$D/g"
"$BB" mv "$D/g" "$D/h"
[ "$("$BB" wc -l < "$D/h" | tr -d ' ')" = 1 ] || die "wc test failed"
[ "$("$BB" sed 's/hi/bye/' "$D/h")" = bye ] || die "sed test failed"
[ "$("$BB" head -n 1 "$D/h")" = hi ] || die "head test failed"
[ "$("$BB" tr a-z A-Z < "$D/h")" = HI ] || die "tr test failed"
"$BB" chmod 600 "$D/h"
"$BB" test -f "$D/h" || die "test applet failed"
"$BB" ln -s f "$D/l"
[ "$("$BB" readlink "$D/l")" = f ] || die "ln/readlink test failed"
"$BB" find "$D" -name f >/dev/null
"$BB" du -s "$D" >/dev/null
"$BB" grep -q hi "$D/h" || die "grep test failed"

cat > "$TMP/ash.sh" <<'ASH'
set -e
f() { echo "fn:$1"; }
[ "$(f ok)" = "fn:ok" ]
i=0
while [ "$i" -lt 3 ]; do i=$((i + 1)); done
[ "$i" -eq 3 ]
for x in a b c; do echo "$x"; done | wc -l | tr -d ' ' | grep -qx 3
case "$(printf abc | tr a-z A-Z)" in ABC) : ;; *) exit 1 ;; esac
if [ 2 -gt 1 ] && ! false; then :; else exit 1; fi
d=$1
echo redirect-out > "$d/r"
[ "$(cat < "$d/r")" = redirect-out ]
echo append >> "$d/r"
[ "$(wc -l < "$d/r" | tr -d ' ')" = 2 ]
{ echo redirected-err >&2; } 2> "$d/e"
[ "$(cat "$d/e")" = redirected-err ]
ASH
"$BB" sh "$TMP/ash.sh" "$TMP" || die "ash script test failed"

# staged symlink layout
[ -x "$OUT/root/bin/busybox" ] || die "missing staged bin/busybox"
[ -L "$OUT/root/bin/sh" ] || die "missing bin/sh symlink"
[ "$(readlink "$OUT/root/bin/sh")" = busybox ] || die "unexpected bin/sh symlink target"
[ -L "$OUT/root/sbin/init" ] || die "missing sbin/init symlink"
"$OUT/root/bin/sh" -c 'echo symlink-sh-ok' | grep -qx symlink-sh-ok \
    || die "staged sh symlink failed"
"$OUT/root/bin/ls" "$OUT/root/bin/sh" >/dev/null || die "staged ls symlink failed"

# sanity: wrapper log recorded BusyBox compiles and no gcc/clang commands
[ -s "$WORK/cc.log" ] || die "compiler wrapper log empty"
if grep -qE '(^|[[:space:]])(gcc|clang)([[:space:]]|$)' "$WORK/cc.log"; then
    die "gcc/clang appeared in BusyBox compiler log"
fi

log "done"
ls -l "$OUT/busybox"
echo "build-busybox: applets=$applets"
echo "build-busybox: size=$(wc -c < "$OUT/busybox") bytes"
