#!/bin/sh
# Compiler self-tests for the Cproc-Linux cproc fork (host x86_64).
#
# Environment overrides:
#   CPROC   compiler driver       (default $ROOT/build/bin/cproc)
#   CPP     preprocessor binary   (default $ROOT/build/bin/cpp)
#   DRIVER  cc-cproc wrapper      (default $ROOT/tools/cc-cproc)
#   CC      host link compiler    (default gcc)
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
CPROC=${CPROC:-$ROOT/build/bin/cproc}
CPP=${CPP:-$ROOT/build/bin/cpp}
DRIVER=${DRIVER:-$ROOT/tools/cc-cproc}
GCC=${CC:-gcc}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/cproc-self-test.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
pass=0
fail=0

note_pass() { echo "PASS $*"; pass=$((pass + 1)); }
note_fail() { echo "FAIL $*"; fail=$((fail + 1)); }

compile_with() {
	cc=$1
	name=$2
	shift 2
	"$cc" -c -o "$TMP/$name.o" "$@" "$ROOT/tests/$name.c"
}

compile() { compile_with "$CPROC" "$1"; }

linkrun() {
	src=$1
	obj=$2
	if ! "$GCC" -no-pie "$obj" -o "$TMP/$src"; then
		note_fail "$src: link"
		return 1
	fi
	if "$TMP/$src"; then
		note_pass "$src"
		return 0
	fi
	note_fail "$src: run"
	return 1
}

# Hosted regression tests exercised through the cproc driver directly.
for t in ranges overflow stmtexpr stmtexpr_order autotype packed fam \
         transparent_union label_scope section_weak_alias \
         hidden_visibility rawasm asm_basic asm_goto asm_unused asm_regvar \
         inline_sideeffect inline_cfg cleanup_attr asm_lower \
         asm_kernel_ops asm_usercopy cmp_fuse zero_copy trivial; do
	if compile "$t"; then
		linkrun "$t" "$TMP/$t.o" || true
	else
		note_fail "$t: compile"
	fi
done

# Additional compiler and driver regression tests.
for name in driver_config driver_basic attr_align asm_thunk attr_parse \
         float_ieee frame_addr prefetch ranges_designators \
         stmt_expr_sideeffect string_var strtod switch_ranges \
         volatile_sideeffect barrier foldload shiftzero \
         pragma_operator builtin_strlen asm_imm_const empty_inner_init \
         local_align64 dead_argument dead_branch_fold inline_once int128 \
         inline_asm_const int128_arith asm_imm_addr asm_imm_inline \
         asm_imm_cast inline_parc_value long_to_int_cond \
         asm_goto_inline_const; do
	if compile_with "$CPROC" "$name"; then
		linkrun "$name" "$TMP/$name.o" || true
	else
		note_fail "$name: compile"
	fi
done

# asm "i" operands folded from a local must be rejected when the object is
# assigned in the same function (the value is then not a constant).
if "$CPROC" -c -o "$TMP/asm_imm_modified.o" \
   "$ROOT/tests/asm_imm_modified.c" >"$TMP/asm_imm_modified.log" 2>&1; then
	note_fail "asm_imm_modified: compile should have failed"
else
	if grep -q "asm immediate operand 'flags'" "$TMP/asm_imm_modified.log"; then
		note_pass "asm_imm_modified rejected"
	else
		note_fail "asm_imm_modified: wrong diagnostic"
	fi
fi

# asm "i" operands from an inlined parameter must still require a
# compile-time constant at the call site.
if "$CPROC" -c -o "$TMP/inline_asm_nonconst.o" \
   "$ROOT/tests/inline_asm_nonconst.c" >"$TMP/inline_asm_nonconst.log" 2>&1; then
	note_fail "inline_asm_nonconst: compile should have failed"
else
	if grep -q "asm immediate operand is not a constant expression" \
	   "$TMP/inline_asm_nonconst.log"; then
		note_pass "inline_asm_nonconst rejected"
	else
		note_fail "inline_asm_nonconst: wrong diagnostic"
	fi
fi

# Negative case: a local written by an asm output is not a constant immediate.
if "$DRIVER" -c -o "$TMP/asm_imm_output.o" \
   "$ROOT/tests/asm_imm_output.c" >"$TMP/asm_imm_output.log" 2>&1; then
	note_fail "asm_imm_output: compile should have failed"
elif grep -q "asm immediate operand is not a constant expression" \
     "$TMP/asm_imm_output.log"; then
	note_pass "asm_imm_output rejected"
else
	note_fail "asm_imm_output: wrong diagnostic"
fi

# Negative case: a local copied from a mutable automatic object is not stable.
if "$DRIVER" -c -o "$TMP/asm_imm_init.o" \
   "$ROOT/tests/asm_imm_init.c" >"$TMP/asm_imm_init.log" 2>&1; then
	note_fail "asm_imm_init: compile should have failed"
elif grep -q "asm immediate operand is not a constant expression" \
     "$TMP/asm_imm_init.log"; then
	note_pass "asm_imm_init rejected"
else
	note_fail "asm_imm_init: wrong diagnostic"
fi

# Negative: 128-bit values are rejected with a specific diagnostic where the
# backend cannot represent them.
if "$CPROC" -c -o "$TMP/int128_switch.o" \
   "$ROOT/tests/int128_switch.c" >"$TMP/int128_switch.log" 2>&1; then
	note_fail "int128_switch: compile should have failed"
elif grep -q "switch statement controlling expression cannot have __int128 type" \
     "$TMP/int128_switch.log"; then
	note_pass "int128_switch rejected"
else
	note_fail "int128_switch: wrong diagnostic"
fi
if "$CPROC" -c -o "$TMP/int128_array.o" \
   "$ROOT/tests/int128_array.c" >"$TMP/int128_array.log" 2>&1; then
	note_fail "int128_array: compile should have failed"
elif grep -q "array length cannot have __int128 type" \
     "$TMP/int128_array.log"; then
	note_pass "int128_array rejected"
else
	note_fail "int128_array: wrong diagnostic"
fi
if "$DRIVER" -c -o "$TMP/int128_asmreg.o" \
   "$ROOT/tests/int128_asmreg.c" >"$TMP/int128_asmreg.log" 2>&1; then
	note_fail "int128_asmreg: compile should have failed"
elif grep -q "asm register operand cannot have __int128 type" \
     "$TMP/int128_asmreg.log"; then
	note_pass "int128_asmreg rejected"
else
	note_fail "int128_asmreg: wrong diagnostic"
fi

# A recursive constant-propagating inline function must not crash the
# compiler; it needs a diagnostic.
if "$DRIVER" -c -o "$TMP/inline_asm_recursive.o" \
   "$ROOT/tests/inline_asm_recursive.c" >"$TMP/inline_asm_recursive.log" 2>&1; then
	note_fail "inline_asm_recursive: compile should have failed"
elif grep -q "recursive or too deeply nested" \
     "$TMP/inline_asm_recursive.log"; then
	note_pass "inline_asm_recursive rejected"
else
	note_fail "inline_asm_recursive: wrong diagnostic"
fi

# An inline function that needs a constant argument cannot be referenced out
# of line; the emitted body carries a deferred diagnostic instead of leaving
# an undefined symbol.
if "$DRIVER" -c -o "$TMP/inline_asm_addr.o" \
   "$ROOT/tests/inline_asm_addr.c" >"$TMP/inline_asm_addr.log" 2>&1; then
	note_fail "inline_asm_addr: compile should have failed"
elif grep -q "cannot be referenced out of line" \
     "$TMP/inline_asm_addr.log"; then
	note_pass "inline_asm_addr rejected"
else
	note_fail "inline_asm_addr: wrong diagnostic"
fi

# asm diagnostics point at the asm statement itself (line 10 of the test).
if "$DRIVER" -c -o "$TMP/inline_asm_location.o" \
   "$ROOT/tests/inline_asm_location.c" >"$TMP/inline_asm_location.log" 2>&1; then
	note_fail "inline_asm_location: compile should have failed"
elif grep -q ":10: error: unsupported asm constraint 'z'" \
     "$TMP/inline_asm_location.log"; then
	note_pass "inline_asm_location line"
else
	note_fail "inline_asm_location: wrong diagnostic location"
fi

# An unknown "=@cc<cond>" flag output gets a compiler diagnostic.
if "$DRIVER" -c -o "$TMP/asm_flag_bad.o" \
   "$ROOT/tests/asm_flag_bad.c" >"$TMP/asm_flag_bad.log" 2>&1; then
	note_fail "asm_flag_bad: compile should have failed"
elif grep -q "unknown asm flag output '=@ccbogus'" \
     "$TMP/asm_flag_bad.log"; then
	note_pass "asm_flag_bad rejected"
else
	note_fail "asm_flag_bad: wrong diagnostic"
fi

# C11 no-prototype compatibility: float promotes to double, so a float
# parameter cannot match an empty declaration; int parameters can.
if "$DRIVER" -std=gnu11 -c -o "$TMP/noproto_promote.o" \
   "$ROOT/tests/noproto_promote.c" >"$TMP/noproto_promote.log" 2>&1; then
	note_fail "noproto_promote: compile should have failed"
elif grep -q "redeclared with incompatible type" \
     "$TMP/noproto_promote.log"; then
	note_pass "noproto_promote rejected"
else
	note_fail "noproto_promote: wrong diagnostic"
fi
if "$DRIVER" -std=gnu11 -c -o "$TMP/noproto_ok.o" \
   "$ROOT/tests/noproto_ok.c"; then
	linkrun noproto_ok "$TMP/noproto_ok.o" || true
else
	note_fail "noproto_ok: compile"
fi
if "$DRIVER" -c -o "$TMP/hidden_weak_long.o" \
   "$ROOT/tests/hidden_weak_long.c" &&
   readelf -sW "$TMP/hidden_weak_long.o" |
   grep -Eq 'WEAK[[:space:]]+HIDDEN.*aaaa' &&
   readelf -sW "$TMP/hidden_weak_long.o" |
   grep -Eq 'WEAK[[:space:]]+HIDDEN.*bbbb'; then
	note_pass "hidden_weak_long directives"
else
	note_fail "hidden_weak_long: weak+hidden directives missing"
fi

# Freestanding smoke test: no libc, inline asm syscalls.
if compile freestanding; then
	if "$GCC" -nostdlib -static -no-pie "$TMP/freestanding.o" \
	         -o "$TMP/freestanding"; then
		out=$("$TMP/freestanding" || true)
		if [ "$out" = "hello cproc" ]; then
			note_pass freestanding
		else
			note_fail "freestanding: output '$out'"
		fi
	else
		note_fail "freestanding: link"
	fi
else
	note_fail "freestanding: compile"
fi

# Object-level checks.
if compile section_weak_alias; then
	if objdump -h "$TMP/section_weak_alias.o" | grep -q mytest_data &&
	   objdump -h "$TMP/section_weak_alias.o" | grep -q mytest_text; then
		note_pass "section_weak_alias .mytest sections"
	else
		note_fail "section_weak_alias: .mytest sections missing"
	fi
	if nm "$TMP/section_weak_alias.o" | grep -Eq ' [Ww] weakfn$'; then
		note_pass "section_weak_alias weak symbol"
	else
		note_fail "section_weak_alias: weak symbol missing"
	fi
	asym=$(nm "$TMP/section_weak_alias.o" | awk '$3=="alias_fn"{print $1}')
	bsym=$(nm "$TMP/section_weak_alias.o" | awk '$3=="alias_target"{print $1}')
	if [ -n "$asym" ] && [ "$asym" = "$bsym" ]; then
		note_pass "section_weak_alias alias"
	else
		note_fail "section_weak_alias: alias"
	fi
fi

if compile hidden_visibility; then
	if readelf -sW "$TMP/hidden_visibility.o" |
	   grep -Eq 'HIDDEN.*hiddenfn$|hiddenfn.*HIDDEN'; then
		note_pass "hidden_visibility HIDDEN symbol"
	else
		note_fail "hidden_visibility: HIDDEN symbol missing"
	fi
fi

if compile inline_cfg; then
	if nm "$TMP/inline_cfg.o" | grep -q ' keep_used$'; then
		note_pass "inline_cfg keep_used retained"
	else
		note_fail "inline_cfg: keep_used missing"
	fi
fi

if compile obug; then
	if objdump -d --no-show-raw-insn "$TMP/obug.o" | grep -q 'ud2' &&
	   readelf -SW "$TMP/obug.o" | grep -q '__bug_table' &&
	   readelf -rW "$TMP/obug.o" | grep -q 'rela__bug_table' &&
	   readelf -SW "$TMP/obug.o" | grep -q '\.discard\.reachable' &&
	   readelf -rW "$TMP/obug.o" | grep -q 'rela\.discard\.reachable' &&
	   ! nm "$TMP/obug.o" | grep -q '__cproc_asm_'; then
		note_pass "obug inline bug metadata"
	else
		note_fail "obug: inline bug metadata missing"
	fi
else
	note_fail "obug: compile"
fi

if compile rawasm; then
	if objdump -h "$TMP/rawasm.o" | grep -q myraw &&
	   objdump -s -j .myraw "$TMP/rawasm.o" | grep -q '78563412'; then
		note_pass "rawasm top-level asm"
	else
		note_fail "rawasm: .myraw data missing"
	fi
fi

if compile inline_helper && compile inline_call; then
	if nm "$TMP/inline_helper.o" | grep -Eq ' T ext_inline$'; then
		note_pass "inline_helper exported ext_inline"
	else
		note_fail "inline_helper: ext_inline not global"
	fi
	if "$GCC" -no-pie "$TMP/inline_helper.o" "$TMP/inline_call.o" \
	         -o "$TMP/inline_test" && "$TMP/inline_test"; then
		note_pass inline_call
	else
		note_fail inline_call
	fi
else
	note_fail "inline_helper/inline_call: compile"
fi

# Dead argument elision must not replace arguments at calls to an exported,
# default-visibility function: another shared object can interpose the
# symbol at load time, so the callee that runs may read the parameter even
# though the local definition does not.  (Local/static and hidden callees,
# and kernel builds, still elide.)
if "$CPROC" -c -o "$TMP/ip_lib.o" \
      "$ROOT/tests/deadarg_interpose_lib.c" &&
   "$GCC" -shared -o "$TMP/libdeadarg.so" "$TMP/ip_lib.o" &&
   "$GCC" -c -o "$TMP/ip_main.o" \
      "$ROOT/tests/deadarg_interpose_main.c" &&
   "$GCC" -no-pie -o "$TMP/ip_main" "$TMP/ip_main.o" \
      -L"$TMP" -ldeadarg -Wl,-rpath,"$TMP" &&
   "$GCC" -shared -fPIC -o "$TMP/libinterpose.so" \
      "$ROOT/tests/deadarg_interpose_preload.c"; then
	if LD_PRELOAD="$TMP/libinterpose.so" "$TMP/ip_main"; then
		note_pass "deadarg keeps interposable argument"
	else
		note_fail "deadarg elided interposable argument"
	fi
else
	note_fail "deadarg interpose: build"
fi

if "$DRIVER" -c -mcmodel=kernel -mno-sse -fno-pie \
   -o "$TMP/kernel_codegen.o" "$ROOT/tests/kernel_codegen.c"; then
	if objdump -d --no-show-raw-insn "$TMP/kernel_codegen.o" |
	   sed -n '/<kwrap>:/,/<knleaf>:/p' | grep -q 'jmp'; then
		note_pass "kernel_codegen tail call"
	else
		note_fail "kernel_codegen: kwrap did not tail-call"
	fi
	if objdump -d --no-show-raw-insn "$TMP/kernel_codegen.o" |
	   grep -q 'sub.*\$0x8,%rsp'; then
		note_fail "kernel_codegen: kernel-mode frame padded to 16"
	else
		note_pass "kernel_codegen stack align"
	fi
else
	note_fail "kernel_codegen: compile"
fi

if "$DRIVER" -c -mcmodel=kernel -mno-sse -fno-pie \
   -o "$TMP/kernel_caddr.o" "$ROOT/tests/kernel_caddr.c"; then
	if objdump -dr --no-show-raw-insn "$TMP/kernel_caddr.o" |
	   grep -q 'R_X86_64_64.*kcaddr_var+0x80000000'; then
		note_pass "kernel_caddr huge folded offset reloc"
	else
		note_fail "kernel_caddr: huge folded offset split"
	fi
else
	note_fail "kernel_caddr: compile"
fi

if [ -f "$TMP/asm_lower.o" ] &&
   objdump -dr --no-show-raw-insn "$TMP/asm_lower.o" |
   grep -q '<__put_user_8>:'; then
	pushes=$(objdump -d --no-show-raw-insn "$TMP/asm_lower.o" |
	         grep -c 'push.*%rbx' || true)
	pops=$(objdump -d --no-show-raw-insn "$TMP/asm_lower.o" |
	       grep -c 'pop.*%rbx' || true)
	putcalls=$(objdump -dr --no-show-raw-insn "$TMP/asm_lower.o" |
	           grep -c 'R_X86_64_PLT32.*__put_user' || true)
	if [ "$pushes" -eq 1 ] && [ "$pops" -eq 1 ] && [ "$putcalls" -ge 2 ]; then
		note_pass "putuser shared rbx save"
	else
		note_fail "putuser: rbx save not shared (push=$pushes pop=$pops calls=$putcalls)"
	fi
fi

# --- Driver-path checks (tools/cc-cproc) ---
for name in driver_basic driver_config; do
	if "$DRIVER" -c -o "$TMP/$name.drv.o" "$ROOT/tests/$name.c"; then
		linkrun "$name.drv" "$TMP/$name.drv.o" || true
	else
		note_fail "$name: driver compile"
	fi
done

# Host driver link path (config.h startfiles/endfiles/linkcmd).
if "$CPROC" "$ROOT/tests/driver_basic.c" -o "$TMP/driver_link"; then
	if "$TMP/driver_link"; then
		note_pass "cproc host link"
	else
		note_fail "cproc host link: run"
	fi
else
	note_fail "cproc host link: link"
fi

# Preprocessor include path from generated host config.
printf '#include <stddef.h>\nsize_t sz = sizeof(size_t);\n' > "$TMP/stdinc.c"
if "$DRIVER" -c -o "$TMP/stdinc.o" "$TMP/stdinc.c"; then
	note_pass "driver finds stddef.h"
else
	note_fail "driver cannot find stddef.h"
fi

# Dependency files: -Wp,-MMD,-MP must list headers and drive rebuilds.
mkdir -p "$TMP/dep"
printf '#define DEPVAL 42\n' > "$TMP/dep/h.h"
printf '#include "h.h"\nint depfun(void){return DEPVAL;}\n' > "$TMP/dep/a.c"
if "$DRIVER" -Wp,-MMD,"$TMP/dep/a.o.d" -MP -I"$TMP/dep" \
   -c -o "$TMP/dep/a.o" "$TMP/dep/a.c"; then
	if grep -q 'a\.o: .*a\.c' "$TMP/dep/a.o.d" &&
	   grep -q 'h\.h' "$TMP/dep/a.o.d" &&
	   grep -Eq 'h\.h:[[:space:]]*$' "$TMP/dep/a.o.d"; then
		note_pass "depfile lists headers with -MP"
	else
		note_fail "depfile missing header/phony rule"
		cat "$TMP/dep/a.o.d" >&2 || true
	fi
	cat > "$TMP/dep/Makefile" <<EOF
-include a.o.d
a.o: a.c
	"$DRIVER" -Wp,-MMD,a.o.d -MP -I. -c -o a.o a.c
EOF
	if ( cd "$TMP/dep" && rm -f a.o && make -s a.o &&
	     sleep 1 && touch h.h && ! make -q a.o ); then
		note_pass "depfile triggers rebuild on header touch"
	else
		note_fail "depfile did not trigger rebuild on header touch"
	fi
else
	note_fail "depfile compile"
fi
if "$DRIVER" -Wp,-MMD,"$TMP/dep/m.d" -MF "$TMP/dep/m2.d" \
   -MT t1 -MQ 't two' -I"$TMP/dep" -c -o "$TMP/dep/m.o" "$TMP/dep/a.c"; then
	if grep -q 't1 t\\ two: .*a\.c' "$TMP/dep/m2.d" &&
	   grep -q 'h\.h' "$TMP/dep/m2.d"; then
		note_pass "depfile -MF/-MT/-MQ"
	else
		note_fail "depfile -MF/-MT/-MQ output"
		cat "$TMP/dep/m2.d" >&2 || true
	fi
fi

# Semantic-looking unsupported flags must fail closed; safe negatives work.
printf 'int ok(void){return 0;}\n' > "$TMP/ok.c"
for badflag in -fshort-enums -fwrapv -funsigned-bitfields -march=skylake \
               -mcmodel=large -mabi=sysv -fdata-sections; do
	if "$DRIVER" "$badflag" -c -o "$TMP/ok.o" "$TMP/ok.c" >/dev/null 2>&1; then
		note_fail "driver accepted unsupported flag $badflag"
	else
		note_pass "driver rejects $badflag"
	fi
done
if "$DRIVER" -fno-stack-clash-protection -fno-common -fno-PIE \
   -c -o "$TMP/ok.o" "$TMP/ok.c"; then
	note_pass "driver accepts safe negative flags"
else
	note_fail "driver rejected safe negative flags"
fi
inc=
if inc=$("$DRIVER" -print-file-name=include) && [ -d "$inc" ]; then
	note_pass "-print-file-name=include"
else
	note_fail "-print-file-name=include: '$inc'"
fi
cat > "$TMP/fakegcc" <<EOF
#!/bin/sh
echo invoked "\$@" >> "$TMP/fakegcc.log"
exec "$GCC" "\$@"
EOF
chmod +x "$TMP/fakegcc"
rm -f "$TMP/fakegcc.log"
if inc=$(CPROC_GCC="$TMP/fakegcc" "$DRIVER" -print-file-name=include) &&
   [ -d "$inc" ] && [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass "-print-file-name does not invoke gcc"
else
	note_fail "-print-file-name invoked gcc or failed: '$inc'"
fi
if CPROC_GCC="$TMP/fakegcc" "$DRIVER" --version >/dev/null &&
   CPROC_GCC="$TMP/fakegcc" "$DRIVER" -dumpmachine >/dev/null &&
   CPROC_GCC="$TMP/fakegcc" "$DRIVER" -dumpversion >/dev/null &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass "driver probes do not invoke gcc"
else
	note_fail "driver probes invoked gcc"
fi
if CPROC_GCC="$TMP/fakegcc" "$DRIVER" -dM -E -x c /dev/null \
     > "$TMP/macros.out" &&
   grep -q '^#define __GNUC__ 5$' "$TMP/macros.out" &&
   grep -q '^#define __x86_64__ 1$' "$TMP/macros.out" &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass "-dM -E macro dump without gcc"
else
	note_fail "-dM -E macro dump failed or invoked gcc"
fi
rm -f "$TMP/nogcc.tsv"
if CPROC_GCC="$TMP/fakegcc" CPROC_FALLBACK=1 CPROC_RECORD="$TMP/nogcc.tsv" \
   "$DRIVER" -Wp,-MMD,"$TMP/nogcc.d" -MP -I"$TMP/dep" \
   -c -o "$TMP/nogcc.o" "$TMP/dep/a.c" &&
   [ -f "$TMP/nogcc.o" ] && [ -f "$TMP/nogcc.d" ] &&
   grep -q 'cproc	ok' "$TMP/nogcc.tsv" &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass "C compile/deps do not invoke gcc"
else
	note_fail "C compile/deps invoked gcc"
fi

# Dependency generation and assembly compilation without host GCC.
mkdir -p "$TMP/asm"
printf '#define ASMVAL 7\n' > "$TMP/asm/asmhdr.h"
cat > "$TMP/asm/a.S" <<'EOF'
#include "asmhdr.h"
.globl asm_entry
.text
asm_entry:
#ifdef __ASSEMBLER__
	movl $ASMVAL, %eax
#endif
	ret
EOF
if CPROC_GCC="$TMP/fakegcc" "$DRIVER" -Wp,-MMD,"$TMP/asm/a.o.d" -MP \
   -I"$TMP/asm" -c -o "$TMP/asm/a.o" "$TMP/asm/a.S" &&
   [ -f "$TMP/asm/a.o" ] &&
   nm "$TMP/asm/a.o" | grep -q ' T asm_entry$' &&
   objdump -d --no-show-raw-insn "$TMP/asm/a.o" | grep -qE 'mov.*\$0x7,%eax' &&
   grep -q "a\.o: .*a\.S" "$TMP/asm/a.o.d" &&
   grep -q 'asmhdr\.h' "$TMP/asm/a.o.d" &&
   grep -Eq 'asmhdr\.h:[[:space:]]*$' "$TMP/asm/a.o.d" &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass ".S compile and deps without gcc"
else
	note_fail ".S compile/deps failed or invoked gcc"
fi
printf '.globl plain_s\n.text\nplain_s:\n\tret\n' > "$TMP/asm/plain.s"
if CPROC_GCC="$TMP/fakegcc" "$DRIVER" -Wp,-MMD,"$TMP/asm/plain.o.d" \
   -c -o "$TMP/asm/plain.o" "$TMP/asm/plain.s" &&
   nm "$TMP/asm/plain.o" | grep -q ' T plain_s$' &&
   grep -q 'plain\.s' "$TMP/asm/plain.o.d" &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass ".s assembly without gcc"
else
	note_fail ".s assembly failed or invoked gcc"
fi
printf '.globl kind_asm\n.text\nkind_asm:\n\tret\n' > "$TMP/asm/kind.txt"
printf '#define KVAL 3\n.globl kind_pp\n.text\nkind_pp:\n\tmovl $KVAL, %%eax\n\tret\n' \
	> "$TMP/asm/kindpp.txt"
if "$DRIVER" -c -x assembler -o "$TMP/asm/kind.o" "$TMP/asm/kind.txt" &&
   nm "$TMP/asm/kind.o" | grep -q ' T kind_asm$' &&
   "$DRIVER" -c -x assembler-with-cpp -o "$TMP/asm/kindpp.o" "$TMP/asm/kindpp.txt" &&
   nm "$TMP/asm/kindpp.o" | grep -q ' T kind_pp$'; then
	note_pass "-x assembler and assembler-with-cpp"
else
	note_fail "-x assembler modes failed"
fi
printf '.code16\n.globl m16_start\nm16_start:\n\tnop\n\tret\n' > "$TMP/asm/m16.S"
if CPROC_GCC="$TMP/fakegcc" "$DRIVER" -m16 -c -o "$TMP/asm/m16.o" "$TMP/asm/m16.S" &&
   readelf -h "$TMP/asm/m16.o" | grep -q 'ELF32' &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass ".S -m16 ELF32 without gcc"
else
	note_fail ".S -m16 failed or invoked gcc"
fi
if CPROC_GCC="$TMP/fakegcc" "$DRIVER" -m64 -c -o "$TMP/asm/m64.o" "$TMP/asm/a.S" -I"$TMP/asm" &&
   readelf -h "$TMP/asm/m64.o" | grep -q 'ELF64' &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass ".S -m64 ELF64 without gcc"
else
	note_fail ".S -m64 failed or invoked gcc"
fi
cat > "$TMP/fakeas" <<EOF
#!/bin/sh
echo invoked "\$@" >> "$TMP/fakeas.log"
exec as "\$@"
EOF
chmod +x "$TMP/fakeas"
rm -f "$TMP/fakeas.log"
if CPROC_AS="$TMP/fakeas" "$DRIVER" -m16 -c -o "$TMP/asm/fakeas.o" "$TMP/asm/m16.S" &&
   grep -q -- '--32' "$TMP/fakeas.log" &&
   grep -q -- '-o' "$TMP/fakeas.log"; then
	note_pass "CPROC_AS selection and --32 flag"
else
	note_fail "CPROC_AS selection/--32 failed"
fi
printf '.this_is_not_an_instruction\n' > "$TMP/asm/bad.S"
if "$DRIVER" -c -o "$TMP/asm/bad.o" "$TMP/asm/bad.S" >/dev/null 2>&1; then
	note_fail "bad .S accepted"
else
	if [ ! -e "$TMP/asm/bad.o" ]; then
		note_pass "bad .S fails and removes output"
	else
		note_fail "bad .S left output object"
	fi
fi
if "$DRIVER" -c -o "$TMP/asm/multi.o" "$TMP/asm/a.S" "$TMP/asm/plain.s" >/dev/null 2>&1; then
	note_fail "assembly accepted -o with multiple inputs"
else
	note_pass "assembly rejects -o with multiple inputs"
fi
# --- Assembler SIMD encoding/execution regressions -----------------------
# The Linux kernel's lib/crypto x86 SHA-256/BLAKE2s primitives need the
# SSE2/SSSE3/SSE4.1, SHA, BMI2, AVX/AVX2 and AVX-512VL encodings that the
# replacement as gained; tests/asm_simd_enc.s pins their bytes to what GNU
# as produces, tests/asm_simd.S checks the semantics at run time.
AS_BIN=${AS_BIN:-$ROOT/build/binutils/bin/as}
OBJCOPY_BIN=${OBJCOPY_BIN:-$ROOT/build/binutils/bin/objcopy}
if [ -x "$AS_BIN" ] && [ -x "$OBJCOPY_BIN" ]; then
	if "$AS_BIN" -o "$TMP/asm/simd_enc.o" "$ROOT/tests/asm_simd_enc.s" 2>"$TMP/asm/simd_enc.log" &&
	   "$OBJCOPY_BIN" -O binary --only-section=.text "$TMP/asm/simd_enc.o" \
		"$TMP/asm/simd_enc.bin"; then
		got=$(od -An -tx1 -v "$TMP/asm/simd_enc.bin" | tr -d ' \n')
		want='660ffcd1660ffde3660ffed166450fd4f7660ff8f5660ffae3660fdbf566440fdfc766410febc866440fefc7660f60d1660f62e5660f6ce6660f68d1660f6dd7660f76d1660f66e3660fe0f566440fd5c766450ff4d166450fdae366450fdef5660ff6d1f30f6f0ff30f7f5710660f6ff966440f6f050000000066440f7f74242066410f7f0424660f6f408066410f3800e4660f38002500000000660f3a0fc604660f70c91b660f70d7faf30f70d140f20f70d140660f72f119660f72d207660f73d211660f73f905660f73da03660f73f320660f72e412660f71f50966450fd2c866450ff2da66440f6ef9660f7ee0660fd6672066480f7ee866480f6ef30f38cbd10f38ccdc0f38cddec5796fd0c5797ff2c5fa6f26c5fe6f36c5fa7f07c57e7f4720c57d7fc6c5f96ee9c5f9d66720c5f9fec1c4c179fec0c44159fe0c24c57dfe0c86c5d9d4e5c4c159efdfc5e1ebdac5eddbd9c4c25900e5c4e25d002500000000c5f970d7fac5fd70d050c5e972d107c5e172f119c4e3410fc604c4e3450fc604c4e37d46e220c4437d39c001c4627d3100c4627d314808c5f877c463fbf0ea19c4637bf0c00d490fca0fc962f1650872c31062f1750872c10762f16d0872ca0462d36d0825c29662d3650825cb9662724d2876c762724d2876cf'
		if [ "$got" = "$want" ]; then
			note_pass "SIMD encodings match GNU as"
		else
			note_fail "SIMD encoding bytes differ (got $(echo "$got" | cut -c1-32)...)"
		fi
	else
		note_fail "SIMD encoding assembly failed: $(cat "$TMP/asm/simd_enc.log")"
	fi
	# .octa takes comma-separated 128-bit values: the kernel's AVX2
	# SHA-256 shuffle masks are written as `.octa mask, mask`.
	printf '\t.section .rodata.octa_test, "aM", @progbits, 32\n' > "$TMP/asm/octa.s"
	printf '\t.octa 0x0102030405060708090a0b0c0d0e0f10,0x1112131415161718191a1b1c1d1e1f20\n' \
		>> "$TMP/asm/octa.s"
	if "$AS_BIN" -o "$TMP/asm/octa.o" "$TMP/asm/octa.s" &&
	   "$OBJCOPY_BIN" -O binary --only-section=.rodata.octa_test \
		"$TMP/asm/octa.o" "$TMP/asm/octa.bin"; then
		octa=$(od -An -tx1 -v "$TMP/asm/octa.bin" | tr -d ' \n')
		want_octa=100f0e0d0c0b0a090807060504030201201f1e1d1c1b1a191817161514131211
		if [ "$octa" = "$want_octa" ]; then
			note_pass ".octa comma-separated values"
		else
			note_fail ".octa multi-value bytes ($octa)"
		fi
	else
		note_fail ".octa multi-value assembly"
	fi
	# Cross-check against the host assembler when one is installed.
	if command -v as >/dev/null 2>&1 &&
	   as -o "$TMP/asm/simd_enc.gas.o" "$ROOT/tests/asm_simd_enc.s" 2>/dev/null &&
	   "$OBJCOPY_BIN" -O binary --only-section=.text "$TMP/asm/simd_enc.gas.o" \
		"$TMP/asm/simd_enc.gas.bin" &&
	   cmp -s "$TMP/asm/simd_enc.bin" "$TMP/asm/simd_enc.gas.bin"; then
		note_pass "SIMD encodings vs host as"
	elif command -v as >/dev/null 2>&1; then
		note_fail "SIMD encodings differ from host as"
	fi
	# Execute the instructions: assemble with the replacement as, compile
	# the driver with cproc and link both with the host toolchain.
	feat=$(grep -m1 '^flags' /proc/cpuinfo 2>/dev/null |
		grep -oE 'bmi2|avx2' | sort -u | paste -sd, -)
	if CPROC_AS="$AS_BIN" "$DRIVER" -c -o "$TMP/asm/simd_rt.o" \
		"$ROOT/tests/asm_simd.S" &&
	   "$DRIVER" -c -o "$TMP/asm/simd_drv.o" "$ROOT/tests/asm_simd.c" &&
	   "$GCC" -no-pie "$TMP/asm/simd_drv.o" "$TMP/asm/simd_rt.o" \
		-o "$TMP/asm/simd_rt"; then
		if "$TMP/asm/simd_rt" "$feat"; then
			note_pass "SIMD instruction execution"
		else
			note_fail "SIMD instruction execution (rc=$?)"
		fi
	else
		note_fail "SIMD execution build"
	fi
else
	note_fail "SIMD tests need build/binutils/bin/{as,objcopy}"
fi

# --- Replacement binutils regressions (wave 3 fixes) ---------------------
# Each finding from the replacement-tool review has a test here: the
# encodings are pinned to what GNU as produces and cross-checked against
# the host assembler when it is installed, the rejected forms must fail
# for the replacement as *and* for GNU as, and the objcopy/nm fixes are
# checked end to end.
NM_BIN=${NM_BIN:-$ROOT/build/binutils/bin/nm}
AS_BIN=${AS_BIN:-$ROOT/build/binutils/bin/as}
OBJCOPY_BIN=${OBJCOPY_BIN:-$ROOT/build/binutils/bin/objcopy}
if [ -x "$AS_BIN" ] && [ -x "$OBJCOPY_BIN" ] && [ -x "$NM_BIN" ]; then
	if "$AS_BIN" -o "$TMP/asm/fix_enc.o" "$ROOT/tests/asm_fix_enc.s" \
		2>"$TMP/asm/fix_enc.log" &&
	   "$OBJCOPY_BIN" -O binary --only-section=.text "$TMP/asm/fix_enc.o" \
		"$TMP/asm/fix_enc.bin"; then
		got=$(od -An -tx1 -v "$TMP/asm/fix_enc.bin" | tr -d ' \n')
		want='f30fbdd8f3480fbdd866f30fbdd8f30fbcd8f3450fbcd1f30fbc00f3480fbd1862f1750872300362f1f50873300362f1750871100362f1750871200362f1750873380362f1750873180362d1352872200562f16d087134240162f1f5087370040362f1750872b0080000000362d1352873580103c5f573f303c5f573d303c5e5f3cac5edf1cbc5ede2cbc4416dd34810660ff3ca64f30f100865660f6f0867660f6f086466410f6f086466410f7f08640f10086467c5f970080164c4417970080164c5e9fe1864c5f96f0864f30fbc00646766f30fbc0065f30fb80065f3480fbd1864f3410f7e0864c5f96e086467660f388218640fc7086462f175087230036462f17508720007640f38cb10c4e26947d9c4e26d47d9c4e2ed47d9c442a947d9c4e24946fdc4e2694618c4e26d465840c4e26945d9c4e26d45d9c4e2ed45d964c4e2e94718f30fc7f8f3410fc7f866480f6ec8660f6ec866480f6ec866480f7ec8660f7ec866480f7ec8f30f7e08660fd608660f6e08660f7e08c4e1f96ec8c5f96ec8c4e1f96ec8c4e1f97ec8c4e1f97ec8c5fa7e08c5f9d608c5f96e08c5f97e08c4e37bf0d801c4e3fbf0d807c4e3fbf01805c443fbf0d10067e30190e30190e20190e00190e10190900f38cbd10f38cbd10f38cb10450f38cbd1'
		if [ "$got" = "$want" ]; then
			note_pass "asm wave-3 encodings match GNU as"
		else
			note_fail "asm wave-3 encodings differ (got $(echo "$got" | cut -c1-40)...)"
		fi
	else
		note_fail "asm wave-3 assembly failed: $(cat "$TMP/asm/fix_enc.log")"
	fi
	if command -v as >/dev/null 2>&1; then
		if as -o "$TMP/asm/fix_enc.gas.o" "$ROOT/tests/asm_fix_enc.s" 2>/dev/null &&
		   "$OBJCOPY_BIN" -O binary --only-section=.text \
			"$TMP/asm/fix_enc.gas.o" "$TMP/asm/fix_enc.gas.bin" &&
		   cmp -s "$TMP/asm/fix_enc.bin" "$TMP/asm/fix_enc.gas.bin"; then
			note_pass "asm wave-3 encodings vs host as"
		else
			note_fail "asm wave-3 encodings differ from host as"
		fi
	fi
	# Symbolic .if/.rept operands: binary literals are accepted, bad
	# digits are rejected.
	printf '\t.text\n\t.if 0b101 == 5\n\t.byte 0x11\n\t.endif\n\t.rept 0b10\n\t.byte 0x22\n\t.endr\n' \
		> "$TMP/asm/binlit.s"
	if "$AS_BIN" -o "$TMP/asm/binlit.o" "$TMP/asm/binlit.s" 2>/dev/null &&
	   "$OBJCOPY_BIN" -O binary --only-section=.text "$TMP/asm/binlit.o" \
		"$TMP/asm/binlit.bin" &&
	   [ "$(od -An -tx1 -v "$TMP/asm/binlit.bin" | tr -d ' \n')" = 112222 ]; then
		note_pass "as .if/.rept binary literals"
	else
		note_fail "as .if/.rept binary literals"
	fi
	# Forms GNU as rejects must be rejected too (no silent encoding).
	as_must_reject() {
		name=$1
		shift
		printf '%s\n' "$@" > "$TMP/asm/neg.s"
		if "$AS_BIN" -o "$TMP/asm/neg.o" "$TMP/asm/neg.s" \
			>"$TMP/asm/neg.log" 2>&1; then
			note_fail "as accepted $name"
		elif command -v as >/dev/null 2>&1 &&
		     as -o "$TMP/asm/neggas.o" "$TMP/asm/neg.s" >/dev/null 2>&1; then
			note_fail "host as accepts $name (bad negative test)"
		else
			note_pass "as rejects $name"
		fi
	}
	as_must_reject "lzcnt width mix" '\t.text' '\tlzcnt %ax, %eax'
	as_must_reject "tzcnt width mix" '\t.text' '\ttzcnt %eax, %ax'
	as_must_reject "tzcntq with 32-bit registers" '\t.text' '\ttzcntq %eax, %rax'
	as_must_reject "popcnt width mix" '\t.text' '\tpopcnt %ax, %eax'
	as_must_reject "tzcnt control-register source" '\t.text' '\ttzcnt %cr0, %eax'
	as_must_reject "lzcnt segment-register source" '\t.text' '\tlzcnt %ds, %eax'
	as_must_reject "popcnt x87-register source" '\t.text' '\tpopcnt %st(0), %eax'
	as_must_reject "rdpid %eax" '\t.text' '\trdpid %eax'
	as_must_reject "rdpid %ax" '\t.text' '\trdpid %ax'
	as_must_reject "movq with 32-bit GP source" '\t.text' '\tmovq %eax, %xmm1'
	as_must_reject "movq with 32-bit GP destination" '\t.text' '\tmovq %xmm1, %eax'
	as_must_reject "vmovq with 32-bit GP source" '\t.text' '\tvmovq %eax, %xmm1'
	as_must_reject "vmovq with 32-bit GP destination" '\t.text' '\tvmovq %xmm1, %eax'
	as_must_reject "rorx 32/64-bit mix" '\t.text' '\trorx $1, %eax, %rbx'
	as_must_reject "rorx 64/32-bit mix" '\t.text' '\trorx $1, %rax, %ebx'
	as_must_reject "avx2 shift xmm/ymm mix" '\t.text' '\tvpsllvd %ymm1, %ymm2, %xmm3'
	as_must_reject "shift count in a ymm register" '\t.text' \
		'\tvpsllw %ymm3, %ymm2, %ymm1'
	as_must_reject "sha256rnds2 non-xmm0 first operand" '\t.text' \
		'\tsha256rnds2 %xmm3, %xmm1, %xmm2'
	as_must_reject "addq imm outside sign-extended imm32" '\t.text' \
		'\taddq $0x100000000, %rax'
	as_must_reject "andq imm outside sign-extended imm32" '\t.text' \
		'\tandq $0xffffffff, %rax'
	as_must_reject "cmpq imm outside sign-extended imm32" '\t.text' \
		'\tcmpq $0xffffffff, (%rax)'
	as_must_reject "movq imm outside sign-extended imm32" '\t.text' \
		'\tmovq $0x100000000, (%rax)'
	as_must_reject "testq imm outside sign-extended imm32" '\t.text' \
		'\ttestq $0x100000000, %rax'
	as_must_reject "imulq imm outside sign-extended imm32" '\t.text' \
		'\timulq $0x100000000, %rax, %rbx'
	as_must_reject "pushq imm outside sign-extended imm32" '\t.text' \
		'\tpushq $0x100000000'
	as_must_reject "shift count above imm8" '\t.text' '\tshlq $256, %rax'
	as_must_reject "negative shift count" '\t.text' '\tshlq $-1, %rax'
	as_must_reject "SSE shift count above imm8" '\t.text' '\tpslld $300, %xmm1'
	as_must_reject "loop displacement outside rel8" '\t.text' \
		'1:\tloop 2f' '\t.space 200' '2:\tnop'
	as_must_reject "jecxz displacement outside rel8" '\t.text' \
		'1:\tjecxz 2f' '\t.space 200' '2:\tnop'
	as_must_reject "0b12 literal" '\t.text' '\t.set v, 0b12'
	as_must_reject "0x1g literal" '\t.text' '\t.set v, 0x1g'
	as_must_reject ".rept 0b without digits" '\t.text' '\t.rept 0b' \
		'\t.byte 1' '\t.endr'

	# nm --size-sort: sorts by size and shows the size in the value
	# column, leaving --print-size (-S) to add the second column.
	if "$AS_BIN" -o "$TMP/asm/nm_size.o" "$ROOT/tests/nm_size_sort.s" \
		2>/dev/null; then
		want_sizesort="0000000000000001 T nm_b
0000000000000008 T nm_a
0000000000000010 D nm_big"
		want_printsize="0000000000000008 0000000000000001 T nm_b
0000000000000000 0000000000000008 T nm_a
0000000000000000 0000000000000010 D nm_big"
		if [ "$("$NM_BIN" --size-sort "$TMP/asm/nm_size.o")" = "$want_sizesort" ]; then
			note_pass "nm --size-sort"
		else
			note_fail "nm --size-sort: $("$NM_BIN" --size-sort "$TMP/asm/nm_size.o")"
		fi
		if [ "$("$NM_BIN" -S --size-sort "$TMP/asm/nm_size.o")" = "$want_printsize" ]; then
			note_pass "nm -S --size-sort"
		else
			note_fail "nm -S --size-sort"
		fi
		if command -v nm >/dev/null 2>&1; then
			nm --size-sort "$TMP/asm/nm_size.o" > "$TMP/asm/nm.host"
			"$NM_BIN" --size-sort "$TMP/asm/nm_size.o" > "$TMP/asm/nm.ours"
			if cmp -s "$TMP/asm/nm.host" "$TMP/asm/nm.ours"; then
				note_pass "nm --size-sort vs host nm"
			else
				note_fail "nm --size-sort differs from host nm"
			fi
		fi
	else
		note_fail "nm --size-sort fixture"
	fi

	# objcopy --dump-section on a missing section: GNU prints a
	# diagnostic, writes nothing and still copies the file.
	rm -f "$TMP/asm/miss.bin"
	if "$OBJCOPY_BIN" --dump-section .nosuchsection="$TMP/asm/miss.bin" \
		"$TMP/asm/nm_size.o" "$TMP/asm/miss.o" 2>"$TMP/asm/miss.log" &&
	   [ ! -e "$TMP/asm/miss.bin" ] &&
	   grep -q "can't dump section" "$TMP/asm/miss.log"; then
		note_pass "objcopy --dump-section missing section diagnostic"
	else
		note_fail "objcopy --dump-section missing section"
	fi

	# Shared-object behaviour of --prefix-symbols: only .symtab is
	# rewritten, so .dynsym/.dynstr/.dynamic (and the SONAME) survive.
	cat > "$TMP/asm/libfix.c" <<'EOF'
extern int puts(const char *);
int exported_fn(int x) { return x + 1; }
int exported_var = 7;
int exported_calls(void) { return puts("hi"); }
EOF
	if "$GCC" -shared -fPIC -Wl,-soname,libfix.so.1 \
		-o "$TMP/asm/libfix.so" "$TMP/asm/libfix.c" 2>/dev/null &&
	   "$OBJCOPY_BIN" --prefix-symbols=pre_ "$TMP/asm/libfix.so" \
		"$TMP/asm/libfix2.so"; then
		"$OBJCOPY_BIN" --dump-section .dynsym="$TMP/asm/dynsym1.bin" \
			"$TMP/asm/libfix.so" "$TMP/asm/ld1.o"
		"$OBJCOPY_BIN" --dump-section .dynsym="$TMP/asm/dynsym2.bin" \
			"$TMP/asm/libfix2.so" "$TMP/asm/ld2.o"
		if cmp -s "$TMP/asm/dynsym1.bin" "$TMP/asm/dynsym2.bin"; then
			note_pass "objcopy --prefix-symbols keeps .dynsym"
		else
			note_fail "objcopy --prefix-symbols rewrote .dynsym"
		fi
		# Symbol names live in .strtab; the dynamic SONAME lives in
		# .dynstr and .dynamic only points at it.
		"$OBJCOPY_BIN" --dump-section .strtab="$TMP/asm/strtab2.bin" \
			"$TMP/asm/libfix2.so" "$TMP/asm/ld3.o"
		if grep -aq 'pre_exported_fn' "$TMP/asm/strtab2.bin" &&
		   grep -aq 'pre_exported_var' "$TMP/asm/strtab2.bin"; then
			note_pass "objcopy --prefix-symbols rewrites .symtab names"
		else
			note_fail "objcopy --prefix-symbols left .symtab names alone"
		fi
		"$OBJCOPY_BIN" --dump-section .dynstr="$TMP/asm/dynstr2.bin" \
			"$TMP/asm/libfix2.so" "$TMP/asm/ld4.o"
		"$OBJCOPY_BIN" --dump-section .dynamic="$TMP/asm/dyn1.bin" \
			"$TMP/asm/libfix.so" "$TMP/asm/ld5.o"
		"$OBJCOPY_BIN" --dump-section .dynamic="$TMP/asm/dyn2.bin" \
			"$TMP/asm/libfix2.so" "$TMP/asm/ld6.o"
		if grep -aq 'libfix.so.1' "$TMP/asm/dynstr2.bin" &&
		   cmp -s "$TMP/asm/dyn1.bin" "$TMP/asm/dyn2.bin"; then
			note_pass "objcopy --prefix-symbols keeps the SONAME"
		else
			note_fail "objcopy --prefix-symbols damaged the SONAME"
		fi
		if "$GCC" -o "$TMP/asm/dlopen" "$ROOT/tests/binutils_dlopen.c" \
			-ldl 2>/dev/null &&
		   [ "$("$TMP/asm/dlopen" "$TMP/asm/libfix2.so" 2>/dev/null)" = "ok 2 7" ]; then
			note_pass "objcopy --prefix-symbols keeps dlsym working"
		else
			note_fail "objcopy --prefix-symbols broke dlsym"
		fi
	else
		note_fail "objcopy --prefix-symbols shared object build"
	fi

	# --wildcard -R with globbing and '!' negation: '.rel*' drops the
	# relocation sections but '!.rel*.dyn' keeps .rela.dyn.
	wc_check() {
		# $1 = output object; the caller has run the -w removals into it.
		rm -f "$TMP/asm/rd.bin" "$TMP/asm/rp.bin"
		"$OBJCOPY_BIN" --dump-section .rela.dyn="$TMP/asm/rd.bin" \
			"$1" "$TMP/asm/wc1.o" 2>/dev/null
		"$OBJCOPY_BIN" --dump-section .rela.plt="$TMP/asm/rp.bin" \
			"$1" "$TMP/asm/wc2.o" 2>/dev/null
		[ -s "$TMP/asm/rd.bin" ] && [ ! -e "$TMP/asm/rp.bin" ]
	}
	if [ -f "$TMP/asm/libfix.so" ] &&
	   "$OBJCOPY_BIN" -w -R '.rel*' -R '!.rel*.dyn' \
		"$TMP/asm/libfix.so" "$TMP/asm/wc_a.o" 2>/dev/null &&
	   wc_check "$TMP/asm/wc_a.o" &&
	   "$OBJCOPY_BIN" -w -R '!.rel*.dyn' -R '.rel*' \
		"$TMP/asm/libfix.so" "$TMP/asm/wc_b.o" 2>/dev/null &&
	   wc_check "$TMP/asm/wc_b.o"; then
		note_pass "objcopy -w -R glob with ! negation"
	else
		note_fail "objcopy -w -R glob with ! negation"
	fi

	# --prefix-symbols bounds: a symbol table whose size runs past the
	# file and one whose duplicate st_name offsets make the rebuilt
	# .strtab larger than any naive capacity guess.  Both crashed before;
	# run them with the plain and the AddressSanitizer build.
	if "$GCC" -O1 -w -o "$TMP/asm/craft" "$ROOT/tests/binutils_craft.c" &&
	   "$TMP/asm/craft" dup "$TMP/asm/nm_size.o" "$TMP/asm/craft_dup.o" &&
	   "$TMP/asm/craft" bounds "$TMP/asm/nm_size.o" \
		"$TMP/asm/craft_bounds.o"; then
		if "$OBJCOPY_BIN" --prefix-symbols=pre_ "$TMP/asm/craft_dup.o" \
			"$TMP/asm/craft_dup_out.o" 2>"$TMP/asm/craft_dup.log" &&
		   "$NM_BIN" "$TMP/asm/craft_dup_out.o" |
			grep -q 'pre_nm_big$'; then
			note_pass "objcopy --prefix-symbols duplicate st_name"
		else
			note_fail "objcopy --prefix-symbols duplicate st_name"
		fi
		if "$OBJCOPY_BIN" --prefix-symbols=pre_ "$TMP/asm/craft_bounds.o" \
			"$TMP/asm/craft_bounds_out.o" 2>"$TMP/asm/craft_bounds.log"; then
			note_fail "objcopy accepted an out-of-range symbol table"
		elif grep -q 'out of range' "$TMP/asm/craft_bounds.log"; then
			note_pass "objcopy rejects out-of-range symbol table"
		else
			note_fail "objcopy: wrong diagnostic for a corrupt symbol table"
		fi
		if "$GCC" -fsanitize=address -g -O1 -w \
			-I"$ROOT/toolchain/binutils/inc" \
			-o "$TMP/asm/objcopy-asan" \
			"$ROOT/toolchain/binutils/objcopy.c" 2>/dev/null; then
			ASAN_OPTIONS=verify_asan_link_order=0:detect_leaks=0 \
				"$TMP/asm/objcopy-asan" --prefix-symbols=pre_ \
				"$TMP/asm/craft_dup.o" "$TMP/asm/asan_dup.o" \
				>"$TMP/asm/asan_dup.out" \
				2>"$TMP/asm/asan_dup.err" || true
			ASAN_OPTIONS=verify_asan_link_order=0:detect_leaks=0 \
				"$TMP/asm/objcopy-asan" --prefix-symbols=pre_ \
				"$TMP/asm/craft_bounds.o" "$TMP/asm/asan_b.o" \
				>"$TMP/asm/asan_b.out" 2>"$TMP/asm/asan_b.err" || true
			# readelf -s and nm read the same corrupt tables.
			for tool in readelf nm; do
				"$GCC" -fsanitize=address -g -O1 -w \
					-I"$ROOT/toolchain/binutils/inc" \
					-o "$TMP/asm/$tool-asan" \
					"$ROOT/toolchain/binutils/$tool.c" 2>/dev/null ||
					continue
				for elf in craft_bounds craft_dup; do
					ASAN_OPTIONS=verify_asan_link_order=0:detect_leaks=0 \
						"$TMP/asm/$tool-asan" -s \
						"$TMP/asm/$elf.o" >/dev/null \
						2>"$TMP/asm/asan_${tool}_${elf}.err" || true
				done
			done
			bad=
			for err in "$TMP/asm"/asan_*.err; do
				[ -f "$err" ] || continue
				grep -q 'AddressSanitizer' "$err" && bad="$bad $err"
			done
			if [ -z "$bad" ] && [ -s "$TMP/asm/asan_dup.o" ]; then
				note_pass "binutils crafted ELF under AddressSanitizer"
			else
				note_fail "binutils ASan report:$bad"
			fi
		else
			note_pass "binutils crafted ELF (AddressSanitizer unavailable)"
		fi
	else
		note_fail "objcopy crafted ELF fixtures"
	fi
else
	note_fail "wave-3 binutils tests need build/binutils/bin/{as,objcopy,nm}"
fi

# Standalone cpp dependency generation and system-header filtering.
mkdir -p "$TMP/cppdep/sys"
printf '#define SYSVAL 1\n' > "$TMP/cppdep/sys/s.h"
printf '#define USRVAL 2\n' > "$TMP/cppdep/u.h"
printf '#include "u.h"\n#include <s.h>\nint q;\n' > "$TMP/cppdep/q.c"
if "$CPP" -MM -MP -MF "$TMP/cppdep/q.d" -MT t1 -MQ 't two' \
     -I"$TMP/cppdep" -isystem "$TMP/cppdep/sys" "$TMP/cppdep/q.c" &&
   grep -q '^t1 t\\ two: ' "$TMP/cppdep/q.d" &&
   grep -q 'u\.h' "$TMP/cppdep/q.d" &&
   grep -Eq 'u\.h:[[:space:]]*$' "$TMP/cppdep/q.d" &&
   ! grep -q 's\.h' "$TMP/cppdep/q.d"; then
	note_pass "cpp -MM/-MP/-MT/-MQ excludes system headers"
else
	note_fail "cpp dependency generation failed"
	cat "$TMP/cppdep/q.d" >&2 || true
fi
if "$CPP" -M -MF - -I"$TMP/cppdep" -isystem "$TMP/cppdep/sys" \
     "$TMP/cppdep/q.c" > "$TMP/cppdep/m.out" &&
   grep -q 'u\.h' "$TMP/cppdep/m.out" &&
   grep -q 's\.h' "$TMP/cppdep/m.out"; then
	note_pass "cpp -M includes system headers and -MF - writes stdout"
else
	note_fail "cpp -M/-MF - output"
fi
printf '#include "u.h"\nint mdd;\n' > "$TMP/cppdep/mdd.c"
if "$CPP" -MMD -MF "$TMP/cppdep/mdd.d" -o "$TMP/cppdep/mdd.i" \
     -I"$TMP/cppdep" "$TMP/cppdep/mdd.c" &&
   [ -s "$TMP/cppdep/mdd.i" ] && grep -q 'u\.h' "$TMP/cppdep/mdd.d"; then
	note_pass "cpp -MMD emits preprocessed output and deps"
else
	note_fail "cpp -MMD output"
fi
printf '#include "not_there.h"\nint mg;\n' > "$TMP/cppdep/mg.c"
if "$CPP" -M -MG -MF "$TMP/cppdep/mg.d" "$TMP/cppdep/mg.c" &&
   grep -q 'not_there\.h' "$TMP/cppdep/mg.d"; then
	note_pass "cpp -M -MG tolerates missing header"
else
	note_fail "cpp -M -MG output"
fi

# Fallback/strict/record behavior (source with long double: cproc rejects,
# GCC accepts).
printf 'long double x = 1.0L;\nint main(void){return 0;}\n' > "$TMP/fb.c"
if "$DRIVER" -c -o "$TMP/fb_strict.o" "$TMP/fb.c" >/dev/null 2>&1; then
	note_fail "strict mode accepted cproc failure"
else
	note_pass "strict mode fails on cproc error"
fi
if CPROC_FALLBACK=strict "$DRIVER" -c -o "$TMP/fb_strict2.o" "$TMP/fb.c" >/dev/null 2>&1; then
	note_fail "CPROC_FALLBACK=strict accepted cproc failure"
else
	note_pass "CPROC_FALLBACK=strict fails on cproc error"
fi
rm -f "$TMP/fb.tsv"
if CPROC_FALLBACK=1 CPROC_RECORD="$TMP/fb.tsv" \
   "$DRIVER" -c -o "$TMP/fb_fb.o" "$TMP/fb.c" >"$TMP/fb.out" 2>"$TMP/fb.err"; then
	if [ -f "$TMP/fb_fb.o" ] &&
	   grep -q 'gcc-fallback	ok' "$TMP/fb.tsv" &&
	   grep -q 'falling back to gcc' "$TMP/fb.err"; then
		note_pass "fallback records and warns"
	else
		note_fail "fallback record/warning missing"
	fi
else
	note_fail "fallback compile failed"
fi
if CPROC_FALLBACK=1 CPROC_RECORD="$TMP/no-such-dir/x.tsv" \
   "$DRIVER" -c -o "$TMP/fb_nolog.o" "$TMP/fb.c" >/dev/null 2>&1; then
	note_fail "fallback succeeded with unwritable record"
else
	note_pass "fallback fails with unwritable record"
fi
rm -f "$TMP/concurrent.tsv"
pids=
for i in 1 2 3 4 5 6 7 8; do
	(
		CPROC_FALLBACK=1 CPROC_RECORD="$TMP/concurrent.tsv" \
			"$DRIVER" -c -o "$TMP/fb_c$i.o" "$TMP/fb.c" >/dev/null 2>&1
	) &
	pids="$pids $!"
done
ok=1
for p in $pids; do
	wait "$p" || ok=0
done
lines=0
if [ -f "$TMP/concurrent.tsv" ]; then
	lines=$(wc -l < "$TMP/concurrent.tsv")
fi
if [ "$ok" -eq 1 ] && [ "$lines" -eq 16 ] &&
   [ "$(grep -c '^gcc-fallback	ok	' "$TMP/concurrent.tsv" || true)" -eq 8 ]; then
	note_pass "concurrent fallback records"
else
	note_fail "concurrent fallback record count=$lines"
fi

# Host-tool style compile+link in one invocation (Kbuild host-csingle):
# no -c, still writes the dependency file, and uses glibc headers with
# the host macro configuration passed via HOSTCFLAGS.
cat > "$TMP/hosttool.c" <<'EOF'
#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <assert.h>
#include <string.h>
int main(void)
{
	assert(CHAR_BIT == 8);
	/* cproc targets signed char; the preprocessor must not define
	 * __CHAR_UNSIGNED__ (limits.h would then report CHAR_MIN 0). */
	assert(CHAR_MIN == -128);
	assert(sizeof(int_least16_t) == 2);
	if (strcmp(__PRETTY_FUNCTION__, "main") != 0)
		return 2;
	if (strcmp(__FUNCTION__, "main") != 0)
		return 3;
	puts("hosttool-ok");
	return 0;
}
EOF
rm -f "$TMP/hosttool" "$TMP/hosttool.d" "$TMP/fakegcc.log"
if CPROC_GCC="$TMP/fakegcc" "$DRIVER" \
   -D__GNUC__=4 -D__GNUC_MINOR__=2 -D__GNUC_PATCHLEVEL__=0 \
   -Wp,-MMD,"$TMP/hosttool.d" -MP -Wall -O2 -std=gnu11 \
   -o "$TMP/hosttool" "$TMP/hosttool.c" &&
   [ -x "$TMP/hosttool" ] &&
   "$TMP/hosttool" | grep -q '^hosttool-ok$' &&
   grep -q 'hosttool:' "$TMP/hosttool.d" &&
   grep -q 'stdint\.h' "$TMP/hosttool.d" &&
   [ ! -e "$TMP/fakegcc.log" ]; then
	note_pass "host-tool compile+link/deps without gcc"
else
	note_fail "host-tool compile+link/deps failed or invoked gcc"
fi

# Function-like macro invocation whose '(' is on the next source line
# (glibc headers issue __attribute_deprecated_msg__ this way).
cat > "$TMP/mlmacro.c" <<'EOF'
#define ADD1(x) ((x)+1)
int ml = ADD1
(41);
EOF
if "$CPP" -E "$TMP/mlmacro.c" > "$TMP/mlmacro.i" &&
   grep -q '((41)+1)' "$TMP/mlmacro.i"; then
	note_pass "macro invocation with '(' on next line"
else
	note_fail "macro invocation with '(' on next line"
fi

# #include_next must continue after the directory containing the file.
mkdir -p "$TMP/inc1" "$TMP/inc2"
printf '#define OUTER 1\n#include_next <pick.h>\n' > "$TMP/inc1/pick.h"
printf '#define INNER 2\n' > "$TMP/inc2/pick.h"
printf '#include <pick.h>\nint incnext_val = OUTER + INNER;\n' > "$TMP/incnext.c"
if "$CPP" -E -I "$TMP/inc1" -I "$TMP/inc2" "$TMP/incnext.c" \
     > "$TMP/incnext.i" &&
   grep -q 'int incnext_val = 1 + 2;' "$TMP/incnext.i"; then
	note_pass "include_next skips current directory"
else
	note_fail "include_next did not continue to next directory"
	cat "$TMP/incnext.i" >&2 || true
fi

# --- Standalone cpp conformance (wave-3 fixes), compared with GCC -------
if [ -f "$ROOT/tests/cpp/run.sh" ]; then
	rc=0
	CPP="$CPP" GCC="$GCC" CPROC="$CPROC" \
		sh "$ROOT/tests/cpp/run.sh" \
		>"$TMP/cpp-conf.log" 2>"$TMP/cpp-conf.err" || rc=$?
	while IFS= read -r line; do
		case $line in
		PASS\ cpp:\ *) note_pass "${line#PASS cpp: }" ;;
		FAIL\ cpp:\ *) note_fail "${line#FAIL cpp: }" ;;
		esac
	done <"$TMP/cpp-conf.log"
	if [ "$rc" -ne 0 ]; then
		if ! grep -q '^FAIL cpp:' "$TMP/cpp-conf.log"; then
			note_fail "cpp conformance run"
		fi
		cat "$TMP/cpp-conf.err" >&2 || true
	fi
else
	note_fail "tests/cpp/run.sh missing"
fi

echo "self-test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
