#!/bin/sh
# In-container driver for the Cproc-Linux no-compiler demo.
#
# Runs inside the runtime stage of tools/container/Dockerfile, where gcc,
# clang, cc1, collect2, and friends do not exist.  It uses the repository's
# pinned verifiers in build-only mode (CPROC_NO_BOOT=1), copies the results
# to /out, and writes one smoke initramfs from prebuilt helpers.
#
#   cproc-container-build [output-directory]
#
# Optional environment:
#   JOBS        parallel kernel build jobs (default: nproc)
#   CPROC_SOURCE_CACHE  directory mounted at /cache with pinned tarballs
#   HOST_UID / HOST_GID  chown the output back to the calling host user
set -eu

ROOT=${CPROC_ROOT:-/opt/cproc-linux}
OUT=${1:-/out}
CACHE=${CPROC_SOURCE_CACHE:-/cache}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 1)}

mkdir -p "$OUT" "$ROOT/build/src"

# Reuse verified tarballs cached by an earlier run.  A stale or corrupted
# tarball is still rejected by tools/fetch-verified.sh inside the verifier.
if [ -d "$CACHE" ]; then
	for f in "$CACHE"/*.tar.*; do
		[ -f "$f" ] || continue
		cp -a "$f" "$ROOT/build/src/"
	done
fi

# The image build already checks this; repeat it at run time so a modified
# image cannot silently claim to be compiler-free.
for c in gcc cc g++ c++ clang clang++ cc1 cc1plus collect2 lto1; do
	if command -v "$c" >/dev/null 2>&1; then
		echo "container-build: unexpected compiler executable: $c" >&2
		exit 1
	fi
done
echo "container-build: no gcc/clang/cc1/collect2 executables in image"
echo "container-build: $(make --version | head -n 1)"
echo "container-build: cproc identity: $("$ROOT/tools/cc-cproc" --version)"

copy_612() {
	dst=$OUT/linux-6.12.122
	mkdir -p "$dst"
	cp -f "$ROOT/build/src/linux-6.12.122/arch/x86/boot/bzImage" "$dst/bzImage"
	cp -f "$ROOT/build/src/linux-6.12.122/vmlinux" "$dst/vmlinux"
	cp -f "$ROOT/build/kernel-verify-summary.txt" "$dst/verify-summary.txt"
	cp -f "$ROOT/build/kernel-build.log" "$dst/kernel-build.log"
	cp -f "$ROOT/build/kernel-compile-results.tsv" "$dst/compile-results.tsv"
}

echo
echo "== Linux 6.12.122 LTS: GCC-free build (host QEMU boot is done outside) =="
if ! CPROC_NO_BOOT=1 JOBS="$JOBS" "$ROOT/tools/verify-kernel.sh" \
	>"$OUT/linux-6.12.122-verify.log" 2>&1; then
	mkdir -p "$OUT/linux-6.12.122"
	cp -f "$ROOT/build/kernel-build.log" "$OUT/linux-6.12.122/" 2>/dev/null || true
	cp -f "$ROOT/build/kernel-compile-results.tsv" "$OUT/linux-6.12.122/" 2>/dev/null || true
	cp -f "$OUT/linux-6.12.122-verify.log" "$OUT/linux-6.12.122/verify.log" 2>/dev/null || true
	tail -n 80 "$OUT/linux-6.12.122-verify.log" >&2 || true
	exit 1
fi
copy_612
cat "$OUT/linux-6.12.122/verify-summary.txt"

copy_74() {
	dst=$OUT/linux-7.4-rc7
	mkdir -p "$dst"
	cp -f "$ROOT/build/src/linux-7.4-rc7/arch/x86/boot/bzImage" "$dst/bzImage"
	cp -f "$ROOT/build/src/linux-7.4-rc7/vmlinux" "$dst/vmlinux"
	cp -f "$ROOT/build/linux74-work/verify-kernel-7.4-summary.txt" \
		"$dst/verify-summary.txt"
	cp -f "$ROOT/build/linux74-work/build-final.log" "$dst/kernel-build.log"
	cp -f "$ROOT/build/linux74-work/compile-results.tsv" "$dst/compile-results.tsv"
}

echo
echo "== Linux 7.4-rc7: GCC-free build (host QEMU boot is done outside) =="
if ! CPROC_NO_BOOT=1 JOBS="$JOBS" "$ROOT/tools/verify-kernel-7.4.sh" \
	>"$OUT/linux-7.4-rc7-verify.log" 2>&1; then
	mkdir -p "$OUT/linux-7.4-rc7"
	cp -f "$ROOT/build/linux74-work/build-final.log" "$OUT/linux-7.4-rc7/" 2>/dev/null || true
	cp -f "$ROOT/build/linux74-work/compile-results.tsv" "$OUT/linux-7.4-rc7/" 2>/dev/null || true
	cp -f "$OUT/linux-7.4-rc7-verify.log" "$OUT/linux-7.4-rc7/verify.log" 2>/dev/null || true
	tail -n 80 "$OUT/linux-7.4-rc7-verify.log" >&2 || true
	exit 1
fi
copy_74
cat "$OUT/linux-7.4-rc7/verify-summary.txt"

echo
echo "== assembling the prebuilt smoke initramfs =="
/opt/cproc-bootstrap/gen-init-cpio \
	"$OUT/initramfs.cpio" \
	/opt/cproc-bootstrap/init \
	/opt/cproc-bootstrap/hello
echo "initramfs: $OUT/initramfs.cpio ($(wc -c < "$OUT/initramfs.cpio") bytes)"

# Persist only the verified tarballs, not the extracted kernel trees.
if [ -d "$CACHE" ] && [ -w "$CACHE" ]; then
	for f in "$ROOT/build/src"/*.tar.*; do
		[ -f "$f" ] || continue
		cp -a "$f" "$CACHE/"
	done
fi

{
	echo "Cproc-Linux no-compiler container build"
	echo "completed UTC: $(date -u +%FT%TZ)"
	echo "image has no gcc/clang/cc1/collect2 executables (checked again at run time)"
	echo "fake wrapper policy: verifiers put failing gcc/cc/g++/clang first in PATH"
	echo
	for v in 6.12.122 7.4-rc7; do
		d=$OUT/linux-$v
		echo "Linux $v"
		echo "  bzImage: $(wc -c < "$d/bzImage") bytes sha256 $(sha256sum "$d/bzImage" | awk '{print $1}')"
		echo "  vmlinux: $(wc -c < "$d/vmlinux") bytes sha256 $(sha256sum "$d/vmlinux" | awk '{print $1}')"
		echo "  summary: linux-$v/verify-summary.txt"
		echo
	done
	echo "initramfs: $(wc -c < "$OUT/initramfs.cpio") bytes sha256 $(sha256sum "$OUT/initramfs.cpio" | awk '{print $1}')"
	echo "host boot: tools/container/run.sh boots both images with tools/boot-qemu.sh"
} > "$OUT/container-summary.txt"

cat "$OUT/container-summary.txt"

# The container often runs as root while the checkout belongs to the caller.
if [ -n "${HOST_UID:-}" ] && [ -n "${HOST_GID:-}" ]; then
	chown -R "$HOST_UID:$HOST_GID" "$OUT" 2>/dev/null || true
	if [ -d "$CACHE" ]; then
		chown -R "$HOST_UID:$HOST_GID" "$CACHE" 2>/dev/null || true
	fi
fi

echo
echo "container-build: OK (artifacts in $OUT)"
