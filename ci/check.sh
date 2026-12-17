#!/bin/sh
# Provider-neutral CI entry point for a fresh Cproc-Linux checkout.
#
#   ci/check.sh --fast
#   ci/check.sh --kernel 6.12.122 --boot
#   ci/check.sh --all --no-boot
#
# It builds the host toolchain and replacement binutils, then runs the
# self-tests, the upstream cproc golden suite, and QBE's amd64 suite.  With
# --kernel it additionally runs the repository verifiers (which download and
# SHA-256-check the pinned kernel tarballs) and optionally boots QEMU.
#
# The script installs nothing and reads no secrets.  Forge workflows install
# the packages listed in ci/README.md before calling it.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
LOGDIR=$ROOT/build/ci
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 1)}
KERNELS=
BOOT=auto

usage() {
	cat >&2 <<EOF
usage: $0 [--fast] [--kernel VERSION]... [--all] [--boot|--no-boot]

  --fast             build + self-test + golden + QBE only (default)
  --kernel VERSION   6.12.122 and/or 7.4-rc7 (repeatable)
  --all              both kernels
  --boot             require a QEMU boot test
  --no-boot          build-only kernel verification (CPROC_NO_BOOT=1)
EOF
	exit 2
}

while [ "$#" -gt 0 ]; do
	case $1 in
	--fast) KERNELS= ;;
	--kernel)
		[ "$#" -ge 2 ] || usage
		KERNELS="$KERNELS $2"
		shift ;;
	--all) KERNELS="6.12.122 7.4-rc7" ;;
	--boot) BOOT=1 ;;
	--no-boot) BOOT=0 ;;
	-h|--help) usage ;;
	*) echo "check.sh: unknown argument: $1" >&2; usage ;;
	esac
	shift
done

fail() {
	echo "check.sh: $*" >&2
	exit 1
}

for v in $KERNELS; do
	case $v in
	6.12.122|7.4-rc7) ;;
	*) fail "unsupported kernel '$v' (choose 6.12.122 or 7.4-rc7)" ;;
	esac
done

# --- prerequisites --------------------------------------------------------
need() {
	command -v "$1" >/dev/null 2>&1 || fail "missing required tool: $1"
}
for tool in make tar sha256sum patch awk sed grep od paste sort cmp \
		objdump nm readelf nproc; do
	need "$tool"
done
command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1 ||
	fail "missing download tool (curl or wget)"

if [ -z "${CC:-}" ]; then
	if command -v gcc >/dev/null 2>&1; then
		CC=gcc
	elif command -v cc >/dev/null 2>&1; then
		CC=cc
	else
		fail "a host C compiler (gcc or cc) is required to bootstrap the toolchain"
	fi
	export CC
fi
command -v "$CC" >/dev/null 2>&1 || fail "CC=$CC is not runnable"
HOSTCC=${HOSTCC:-$CC}
export HOSTCC

if [ -n "$KERNELS" ]; then
	for tool in xz gzip bison flex bc; do
		need "$tool"
	done
	if [ "$BOOT" = auto ]; then
		if command -v qemu-system-x86_64 >/dev/null 2>&1; then
			BOOT=1
		else
			BOOT=0
			echo "check.sh: qemu-system-x86_64 not found; kernel builds will use CPROC_NO_BOOT=1"
		fi
	fi
	if [ "$BOOT" = 1 ]; then
		need qemu-system-x86_64
		need timeout
	fi
elif [ "$BOOT" = 1 ]; then
	fail "--boot requires --kernel or --all"
fi

mkdir -p "$LOGDIR"

# --- helpers --------------------------------------------------------------
# Run a command, stream its output, and keep the log.  The status file
# captures the command's exit code across the tee pipeline without relying
# on the non-POSIX pipefail option.
run_step() {
	dir=$ROOT
	if [ "$1" = "-C" ]; then
		dir=$2
		shift 2
	fi
	name=$1
	shift
	log=$LOGDIR/$name.log
	status=$log.status
	echo
	echo "== $name =="
	set +e
	{
		( cd "$dir" && "$@" ) 2>&1
		echo $? > "$status"
	} | tee "$log"
	set -e
	rc=$(cat "$status")
	rm -f "$status"
	if [ "$rc" -ne 0 ]; then
		echo "FAILED: $name (exit $rc, log $log)" >&2
		exit "$rc"
	fi
}

assert_log() {
	log=$1
	pattern=$2
	what=$3
	grep -Eq "$pattern" "$log" ||
		{ echo "check.sh: $what missing from $log" >&2; exit 1; }
}

# --- build ----------------------------------------------------------------
run_step build-toolchain "$ROOT/tools/build-toolchain.sh"
run_step build-binutils "$ROOT/tools/build-binutils.sh"

# --- compiler and driver suites ------------------------------------------
run_step self-test "$ROOT/tests/self-test.sh"
assert_log "$LOGDIR/self-test.log" 'self-test: [0-9]+ passed, 0 failed' \
	"self-test success line"
if grep -q '^FAIL ' "$LOGDIR/self-test.log"; then
	echo "check.sh: self-test reported FAIL lines" >&2
	exit 1
fi

run_step -C "$ROOT/toolchain/cproc" cproc-golden \
	env CCQBE="$ROOT/build/bin/cproc-qbe" ./runtests
assert_log "$LOGDIR/cproc-golden.log" '[0-9]+/[0-9]+ tests passed' \
	"cproc golden pass count"
if grep -q 'test(s) failed' "$LOGDIR/cproc-golden.log"; then
	echo "check.sh: cproc golden suite reported failures" >&2
	exit 1
fi

qbe_link=$ROOT/toolchain/qbe/qbe
ln -sf "$ROOT/build/bin/qbe" "$qbe_link"
trap 'rm -f "$qbe_link"' EXIT INT TERM
run_step -C "$ROOT/toolchain/qbe" qbe-suite ./tools/test.sh all
assert_log "$LOGDIR/qbe-suite.log" 'All is fine!' "QBE success line"

# --- optional kernel verification ----------------------------------------
for v in $KERNELS; do
	case $v in
	6.12.122)
		verifier=$ROOT/tools/verify-kernel.sh
		summary=$ROOT/build/kernel-verify-summary.txt
		tag=kernel-6.12.122
		;;
	7.4-rc7)
		verifier=$ROOT/tools/verify-kernel-7.4.sh
		summary=$ROOT/build/linux74-work/verify-kernel-7.4-summary.txt
		tag=kernel-7.4-rc7
		;;
	esac
	if [ "$BOOT" = 1 ]; then
		run_step "$tag" env JOBS="$JOBS" "$verifier"
	else
		run_step "$tag" env CPROC_NO_BOOT=1 JOBS="$JOBS" "$verifier"
	fi
	[ -s "$summary" ] || { echo "check.sh: missing summary $summary" >&2; exit 1; }
	grep -Eq 'kernel build: OK|kernel build wall time:' "$summary" ||
		{ echo "check.sh: kernel build did not report OK in $summary" >&2; exit 1; }
	if [ "$BOOT" = 1 ]; then
		grep -q 'CPROC_BOOT: RESULT OK' "$summary" ||
			{ echo "check.sh: boot result missing from $summary" >&2; exit 1; }
	fi
	cat "$summary"
done

# --- summary --------------------------------------------------------------
{
	echo
	echo "CI summary"
	echo "  build-toolchain: OK"
	echo "  build-binutils:  OK"
	echo "  self-test:       OK"
	echo "  cproc golden:    OK"
	echo "  QBE amd64:       OK"
	if [ -z "$KERNELS" ]; then
		echo "  kernels:         skipped (fast mode; use --kernel/--all)"
	else
		for v in $KERNELS; do
			case $v in
			6.12.122) s=$ROOT/build/kernel-verify-summary.txt ;;
			7.4-rc7) s=$ROOT/build/linux74-work/verify-kernel-7.4-summary.txt ;;
			esac
			echo "  Linux $v: build OK, boot $([ "$BOOT" = 1 ] && echo verified || echo skipped)"
			echo "    summary: $s"
		done
	fi
	echo "  logs:            $LOGDIR"
} | tee "$LOGDIR/summary.txt"

echo "check.sh: OK"
