#!/bin/sh
# Standalone preprocessor conformance checks for the wave-3 fixes.
#
# Every check compares the standalone cpp's output with GCC's, except
# where GCC has no equivalent mode (-nostdinc with a staged sysroot,
# __CHAR_UNSIGNED__ presence).  Blank lines are ignored: cpp keeps one
# output line per physical input line, GCC -P drops line-control lines.
#
# Usage: CPP=/path/to/cpp GCC=gcc [CPROC=/path/to/cproc] sh run.sh
set -u
HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
CPP=${CPP:?CPP must name the standalone cpp}
GCC=${GCC:-gcc}
CPROC=${CPROC:-}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/cpp-conf.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
pass=0
fail=0

note_pass() { echo "PASS cpp: $*"; pass=$((pass + 1)); }
note_fail() { echo "FAIL cpp: $*"; fail=$((fail + 1)); }

norm() {
	sed -e 's/[[:space:]]*$//' -e '/^[[:space:]]*$/d' "$1"
}

# run_pair <name> <file> [cpp/gcc flags...]
run_pair() {
	name=$1
	file=$2
	shift 2
	if ! "$CPP" -E -P "$@" "$file" >"$TMP/c.out" 2>"$TMP/c.err"; then
		note_fail "$name (cpp: $(head -n 1 "$TMP/c.err"))"
		return
	fi
	if ! "$GCC" -E -P "$@" "$file" >"$TMP/g.out" 2>"$TMP/g.err"; then
		note_fail "$name (gcc: $(head -n 1 "$TMP/g.err"))"
		return
	fi
	norm "$TMP/c.out" >"$TMP/c.norm"
	norm "$TMP/g.out" >"$TMP/g.norm"
	if cmp -s "$TMP/c.norm" "$TMP/g.norm"; then
		note_pass "$name"
	else
		note_fail "$name"
		diff -u "$TMP/g.norm" "$TMP/c.norm" 2>/dev/null | sed -n '1,20p' >&2
	fi
}

# Same, but whitespace is insignificant in the expected tokens
# (", ## __VA_ARGS__" spacing differs between implementations).
run_pair_tight() {
	name=$1
	file=$2
	shift 2
	if ! "$CPP" -E -P "$@" "$file" >"$TMP/c.out" 2>"$TMP/c.err"; then
		note_fail "$name (cpp failed)"
		return
	fi
	if ! "$GCC" -E -P "$@" "$file" >"$TMP/g.out" 2>/dev/null; then
		note_fail "$name (gcc failed)"
		return
	fi
	tr -d ' \t' <"$TMP/c.out" |
		sed -e 's/[[:space:]]*$//' -e '/^[[:space:]]*$/d' >"$TMP/c.norm"
	tr -d ' \t' <"$TMP/g.out" |
		sed -e 's/[[:space:]]*$//' -e '/^[[:space:]]*$/d' >"$TMP/g.norm"
	if cmp -s "$TMP/c.norm" "$TMP/g.norm"; then
		note_pass "$name"
	else
		note_fail "$name"
		diff -u "$TMP/g.norm" "$TMP/c.norm" 2>/dev/null | sed -n '1,20p' >&2
	fi
}

# --- C-1: #if escapes and signed/unsigned arithmetic ---------------------
run_pair "if escapes and conversions" "$HERE/arith.c"

# --- C-2: char signedness and __CHAR_UNSIGNED__ --------------------------
run_pair "signed char default (\\xff is -1)" "$HERE/arith.c"
run_pair "unsigned char via -funsigned-char" "$HERE/arith.c" -funsigned-char
if "$CPP" -dM -E - </dev/null >"$TMP/dm" 2>/dev/null &&
   ! grep -q '^#define __CHAR_UNSIGNED__' "$TMP/dm"; then
	note_pass "no __CHAR_UNSIGNED__ by default"
else
	note_fail "__CHAR_UNSIGNED__ defined without -funsigned-char"
fi
if "$CPP" -funsigned-char -dM -E - </dev/null >"$TMP/dmu" 2>/dev/null &&
   grep -q '^#define __CHAR_UNSIGNED__' "$TMP/dmu"; then
	note_pass "-funsigned-char defines __CHAR_UNSIGNED__"
else
	note_fail "-funsigned-char missing __CHAR_UNSIGNED__"
fi

# --- C-3: #line, linemarkers, splices, macro argument lines --------------
# Token spacing around a joined line differs, the numbers must not.
run_pair_tight "line numbers and #line" "$HERE/lines.c"

# --- C-5: identifier left boundary for defined/__has_include -------------
run_pair "defined/__has_include boundary" "$HERE/prefix.c"

# --- C-7: ', ## __VA_ARGS__' elision -------------------------------------
run_pair_tight "variadic comma elision" "$HERE/macroargs.c"

# --- C-8: object-like expansion joins next line '(' ----------------------
run_pair "object macro joins next line" "$HERE/join.c"

# --- C-12: // comment honours backslash-newline --------------------------
run_pair "spliced line comment" "$HERE/comments.c"

# --- C-4: nested #include_next ------------------------------------------
mkdir -p "$TMP/inc1/sys" "$TMP/inc2/sys" "$TMP/inc3/sys"
printf '#include_next <sys/foo.h>\nOUTER1\n' >"$TMP/inc1/sys/foo.h"
printf '#include_next <sys/foo.h>\nOUTER2\n' >"$TMP/inc2/sys/foo.h"
printf 'INNER\n' >"$TMP/inc3/sys/foo.h"
printf '#include <sys/foo.h>\nint incnext;\n' >"$TMP/incnext.c"
run_pair "nested include_next" "$TMP/incnext.c" \
	-I "$TMP/inc1" -I "$TMP/inc2" -I "$TMP/inc3"

printf '#include_next "pick.h"\nQONE\n' >"$TMP/inc1/pick.h"
printf 'QTWO\n' >"$TMP/inc2/pick.h"
printf '#include "pick.h"\nint q;\n' >"$TMP/incq.c"
run_pair "quoted include_next" "$TMP/incq.c" -I "$TMP/inc1" -I "$TMP/inc2"

# A quoted include found next to the including file restarts the search.
mkdir -p "$TMP/cdir/d" "$TMP/cdir/e"
printf '#include_next "z.h"\nZONE\n' >"$TMP/cdir/d/z.h"
printf 'ZTWO\n' >"$TMP/cdir/e/z.h"
printf '#include "d/z.h"\nint z;\n' >"$TMP/cdir/z.c"
run_pair "include_next after current dir" "$TMP/cdir/z.c" -I "$TMP/cdir/e"

# --- C-6: __has_include directory rules ----------------------------------
mkdir -p "$TMP/hi/inc" "$TMP/hi/sub"
printf 'int local_yes;\n' >"$TMP/hi/inc/local.h"
printf '#if __has_include("local.h")\nQUOTED_LOCAL_OK\n#endif\n' >"$TMP/hi/inc/q.h"
printf '#if __has_include(<local.h>)\nANGLE_LOCAL_OK\n#endif\n' \
	>"$TMP/hi/inc/q2.h"
printf 'int cwdonly;\n' >"$TMP/hi/cwdonly.h"
printf '#if __has_include(<cwdonly.h>)\nANGLE_CWD_BAD\n#endif\n#if __has_include("q.h")\nQUOTE_CHAIN_OK\n#endif\n#include "q.h"\n#include "q2.h"\n' \
	>"$TMP/hi/sub/probe.c"
saved_cwd=$PWD
cd "$TMP/hi" || exit 1
run_pair "__has_include quote/angle dirs" sub/probe.c -I inc
cd "$saved_cwd" || exit 1

# --- C-9: -nostdinc excludes system directories --------------------------
mkdir -p "$TMP/fakesys"
printf '#define FAKESYS 1\n' >"$TMP/fakesys/sysh.h"
printf '#include <sysh.h>\nint s = FAKESYS;\n' >"$TMP/needsys.c"
if ZEHNIX_CPP_SYSINC="$TMP/fakesys" "$CPP" -E -P "$TMP/needsys.c" \
	>"$TMP/ns.out" 2>"$TMP/ns.err" &&
   grep -q 'int s = 1;' "$TMP/ns.out"; then
	note_pass "system include dir searched by default"
else
	note_fail "system include dir not searched"
fi
if ZEHNIX_CPP_SYSINC="$TMP/fakesys" "$CPP" -nostdinc -E -P \
	"$TMP/needsys.c" >"$TMP/ns2.out" 2>"$TMP/ns2.err"; then
	note_fail "-nostdinc still searched the system dir"
else
	note_pass "-nostdinc excludes system dirs"
fi
# An explicitly named -isystem/-idirafter directory survives -nostdinc.
if "$CPP" -nostdinc -isystem "$TMP/fakesys" -E -P "$TMP/needsys.c" \
	>"$TMP/ns3.out" 2>/dev/null &&
   grep -q 'int s = 1;' "$TMP/ns3.out"; then
	note_pass "-nostdinc keeps explicit -isystem"
else
	note_fail "-nostdinc dropped explicit -isystem"
fi
if "$CPP" -nostdinc -idirafter "$TMP/fakesys" -E -P "$TMP/needsys.c" \
	>"$TMP/ns4.out" 2>/dev/null &&
   grep -q 'int s = 1;' "$TMP/ns4.out"; then
	note_pass "-nostdinc keeps explicit -idirafter"
else
	note_fail "-nostdinc dropped explicit -idirafter"
fi

# --- C-10: -D/-U order ---------------------------------------------------
printf '#ifdef FOO\nfoo=FOO\n#else\nnofoo\n#endif\n' >"$TMP/du.c"
run_pair "-D then -U" "$TMP/du.c" -DFOO=1 -UFOO
run_pair "-U then -D" "$TMP/du.c" -UFOO -DFOO=2

# --- C-11: -iquote / -I / -isystem / -idirafter --------------------------
mkdir -p "$TMP/q" "$TMP/i" "$TMP/s" "$TMP/a"
printf 'FROM_QUOTE\n' >"$TMP/q/h.h"
printf 'FROM_I\n' >"$TMP/i/h.h"
printf 'FROM_SYS\n' >"$TMP/s/h.h"
printf 'FROM_AFTER\n' >"$TMP/a/h.h"
printf '#include <h.h>\n' >"$TMP/ang.c"
printf '#include "h.h"\n' >"$TMP/quo.c"
run_pair "-iquote ignored for angle" "$TMP/ang.c" -iquote "$TMP/q" -I "$TMP/i"
run_pair "-iquote used for quoted" "$TMP/quo.c" -iquote "$TMP/q" -I "$TMP/i"
run_pair "-I before -isystem" "$TMP/ang.c" -isystem "$TMP/s" -I "$TMP/i"
# "standard" dir for cpp via ZEHNIX_CPP_SYSINC; -isystem is the GCC
# equivalent, and both put -idirafter last.
if ZEHNIX_CPP_SYSINC="$TMP/s" "$CPP" -E -P -idirafter "$TMP/a" \
	"$TMP/ang.c" 2>/dev/null | grep -q FROM_SYS; then
	note_pass "-idirafter after system dirs"
else
	note_fail "-idirafter searched before system dirs"
fi

# --- C-13: driver -MD -c -o names out.d after out.o ----------------------
if [ -n "$CPROC" ]; then
	mkdir -p "$TMP/dep"
	printf '#define DEPV 1\n' >"$TMP/dep/dh.h"
	printf '#include "dh.h"\nint d(void){return DEPV;}\n' >"$TMP/dep/dsrc.c"
	rm -f "$TMP/dep/out.d" "$TMP/dep/dsrc.d"
	if "$CPROC" -MD -I "$TMP/dep" -c -o "$TMP/dep/out.o" \
		"$TMP/dep/dsrc.c" &&
	   [ -f "$TMP/dep/out.d" ] && [ ! -e "$TMP/dep/dsrc.d" ] &&
	   grep -qF "$TMP/dep/out.o:" "$TMP/dep/out.d" &&
	   grep -qF 'dsrc.c' "$TMP/dep/out.d" &&
	   grep -qF 'dh.h' "$TMP/dep/out.d"; then
		note_pass "cproc -MD -c -o writes out.d for out.o"
	else
		note_fail "cproc -MD -c -o dependency naming"
	fi
fi

echo "cpp conformance: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
