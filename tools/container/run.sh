#!/bin/sh
# Build the no-compiler Cproc-Linux image, build both verified kernels
# inside it, then boot the resulting bzImages on the host.
#
#   tools/container/run.sh [--no-boot] [--no-build] [--rebuild] [--no-cache]
#
# The image is built from tools/container/Dockerfile with this repository as
# the build context.  Kernel tarballs are never part of the image: the
# verifiers download and SHA-256-check them into build/src, and those
# tarballs are cached in build/container-cache and mounted at /cache.
#
# Host requirements: docker or podman, network access for the first Debian
# package install and source downloads, and qemu-system-x86_64 unless
# --no-boot is given.  No compiler is required on the host for this demo
# (the image's builder stage bootstraps the toolchain).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
VERSION=$(cat "$ROOT/VERSION" 2>/dev/null || echo unknown)
IMAGE=${CPROC_CONTAINER_IMAGE:-cproc-linux-demo:$VERSION}
OUT=$ROOT/build/container-out
CACHE=$ROOT/build/container-cache
BOOT=1
BUILD=1
REBUILD=0

usage() {
	cat >&2 <<EOF
usage: $0 [--no-boot] [--no-build] [--rebuild]

  --no-boot    build the kernels in the container, skip host QEMU boots
  --no-build   use an existing \$CPROC_CONTAINER_IMAGE ($IMAGE)
  --rebuild    pass --no-cache to the image build

Environment: CONTAINER_ENGINE (docker or podman),
             CPROC_CONTAINER_IMAGE (image tag).
EOF
	exit 2
}

while [ "$#" -gt 0 ]; do
	case $1 in
	--no-boot) BOOT=0 ;;
	--no-build) BUILD=0 ;;
	--rebuild) REBUILD=1 ;;
	-h|--help) usage ;;
	*) echo "run.sh: unknown argument: $1" >&2; usage ;;
	esac
	shift
done

if [ -n "${CONTAINER_ENGINE:-}" ]; then
	ENGINE=$CONTAINER_ENGINE
elif command -v docker >/dev/null 2>&1; then
	ENGINE=docker
elif command -v podman >/dev/null 2>&1; then
	ENGINE=podman
else
	echo "run.sh: neither docker nor podman found (set CONTAINER_ENGINE)" >&2
	exit 2
fi

if [ "$BOOT" = 1 ]; then
	for tool in qemu-system-x86_64 timeout; do
		command -v "$tool" >/dev/null 2>&1 ||
			{ echo "run.sh: $tool not found; use --no-boot" >&2; exit 2; }
	done
fi

mkdir -p "$CACHE"
rm -rf "$OUT"
mkdir -p "$OUT"

if [ "$BUILD" = 1 ]; then
	echo "== building $IMAGE with $ENGINE =="
	set -- build -f "$ROOT/tools/container/Dockerfile" -t "$IMAGE"
	if [ "$REBUILD" = 1 ]; then
		set -- "$@" --no-cache
	fi
	"$ENGINE" "$@" "$ROOT"
else
	echo "== using existing image $IMAGE =="
fi

echo "== building Linux 6.12.122 and 7.4-rc7 with no compiler in the image =="
"$ENGINE" run --rm \
	-e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
	-v "$CACHE:/cache" \
	-v "$OUT:/out" \
	"$IMAGE" /out

if [ "$BOOT" = 0 ]; then
	echo "== host boot skipped (--no-boot); results: $OUT =="
	cat "$OUT/container-summary.txt"
	exit 0
fi

rc=0
for pair in "6.12.122:container-6.12" "7.4-rc7:container-7.4"; do
	version=${pair%%:*}
	tag=${pair#*:}
	echo
	echo "== booting Linux $version on the host =="
	if ! INITRAMFS="$OUT/initramfs.cpio" \
		"$ROOT/tools/boot-qemu.sh" "$OUT/linux-$version/bzImage" "$tag" 90; then
		rc=1
	fi
done

echo
cat "$OUT/container-summary.txt"
if [ "$rc" -ne 0 ]; then
	echo "run.sh: at least one host boot failed (see build/boot-container-*.log)" >&2
	exit 1
fi
echo "run.sh: both container-built kernels booted to CPROC_BOOT: RESULT OK"
