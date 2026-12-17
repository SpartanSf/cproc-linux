#!/bin/sh
# Build and run the tests/musl userland suite against the cproc-built musl.
#
#   tools/verify-musl.sh
#
# Requires build/musl (tools/build-musl.sh) and tools/musl-cc.  Each test is
# compiled with the shared cproc/QBE pipeline and a static musl link; no
# gcc/clang compiles the test C code.  The TLS test needs host as because the
# replacement assembler does not implement TLS relocations; it is reported as
# SKIP when host as is unavailable.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
MUSL_CC=$ROOT/tools/musl-cc
PREFIX=$ROOT/build/musl

[ -x "$MUSL_CC" ] || { echo "verify-musl: missing tools/musl-cc" >&2; exit 2; }
[ -f "$PREFIX/lib/libc.a" ] || {
	echo "verify-musl: missing $PREFIX/lib/libc.a (run tools/build-musl.sh)" >&2
	exit 2
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/cproc-musl-tests.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
pass=0
fail=0
skip=0

build() {
	name=$1
	if ! "$MUSL_CC" -O2 -o "$TMP/$name" "$ROOT/tests/musl/$name.c" \
		>"$TMP/$name.build.log" 2>&1; then
		echo "FAIL $name: compile" >&2
		tail -n 20 "$TMP/$name.build.log" >&2 || true
		fail=$((fail + 1))
		return 1
	fi
	return 0
}

run() {
	name=$1
	shift
	if ! (cd "$TMP" && "./$name" "$@") >"$TMP/$name.out" 2>"$TMP/$name.err"; then
		echo "FAIL $name: run" >&2
		cat "$TMP/$name.err" >&2 || true
		cat "$TMP/$name.out" >&2 || true
		fail=$((fail + 1))
		return 1
	fi
	echo "PASS $name"
	pass=$((pass + 1))
	return 0
}

check() {
	name=$1
	build "$name" || return 0
	run "$name"
}

check stdio
check file
check setjmp
check fork_exec
check pthread

if build args_env; then
	if ! (cd "$TMP" && CPROC_MUSL_ENV=ok ./args_env alpha beta) \
		>"$TMP/args_env.out" 2>"$TMP/args_env.err"; then
		echo "FAIL args_env: run" >&2
		cat "$TMP/args_env.err" >&2 || true
		fail=$((fail + 1))
	else
		echo "PASS args_env"
		pass=$((pass + 1))
	fi
fi

host_as=$(command -v as 2>/dev/null || true)
if [ -z "$host_as" ]; then
	echo "SKIP tls (host as not found; required for TLS relocations)"
	skip=$((skip + 1))
elif MUSL_CC_AS="$host_as" "$MUSL_CC" -O2 -o "$TMP/tls" \
	"$ROOT/tests/musl/tls.c" >"$TMP/tls.build.log" 2>&1; then
	run tls
else
	echo "FAIL tls: compile (MUSL_CC_AS=$host_as)" >&2
	tail -n 20 "$TMP/tls.build.log" >&2 || true
	fail=$((fail + 1))
fi

echo "verify-musl: $pass passed, $fail failed, $skip skipped"
[ "$fail" -eq 0 ]
