# Kernel compatibility hunk audit

Both kernel patch sets live in this directory:

* `kernel-6.12-cproc.patch` (applied by `tools/verify-kernel.sh`)
* `kernel-7.4-cproc.patch` (applied by `tools/verify-kernel-7.4.sh`)

Classes:

* **(a) toolchain gap** - a cproc/QBE/cpp behaviour GCC provides; fixing the
  toolchain retires the hunk.
* **(b) compiler/arch mode** - genuinely cproc-specific configuration (a type
  or feature cproc does not model).
* **(c) optimisation workaround** - the hunk works around an optimisation GCC
  performs (inlining, constant propagation, dead-argument elimination).
* **(d) unavoidable for now** - needs a feature that is out of scope for this
  pass (recorded with a design note where one exists).

Status "retired" means the hunk has been removed from the patch file and the
corresponding kernel build/boot re-verified.

## Linux 6.12.122 (`kernel-6.12-cproc.patch`)

| Hunk | What it worked around | Class | Status |
|---|---|---|---|
| `include/linux/types.h` - `u128` struct fallback | no `__int128`/`__SIZEOF_INT128__` | (b)+(d) | kept, see `toolchain/cproc/doc/int128.md` |
| `arch/x86/include/asm/bug.h` - inline `__auto_type __flags` into `_BUG_FLAGS` | asm `"i"` operand did not fold a constant-initialised local | (a) | **retired**: cproc folds locals with constant initialisers (verified with `tests/asm_imm_const.c`) |
| `arch/x86/include/asm/cpufeature.h` - `_static_cpu_has` uses `boot_cpu_has` | `%c[feature]` immediate is a function *parameter* of `__always_inline`; needs inlining + constant propagation | (c) | kept |
| `arch/x86/include/asm/asm.h` - `rip_rel_ptr` returns its argument | `"i"(p)` with a parameter pointing at a symbol; needs inlining | (c) | kept |
| `arch/x86/include/asm/nospec-branch.h` - `alternative_msr_write` as a macro | `%c[feat]` immediate is a parameter; needs inlining | (c) | kept |
| `arch/x86/kernel/vmlinux.lds.S` - 3 sections emitted unconditionally | alternative.c passes section boundary symbols to no-op stubs; GCC's IPA drops the arguments | (c) | **retired**: QBE elides arguments of parameters the callee never reads (see `toolchain/qbe/inline.c:deadarg`) |
| `arch/x86/kernel/fpu/regset.c` - compile the IA32 converters even without `CONFIG_IA32_EMULATION` | `save_fsave_header()` (static inline, reachable) references `convert_from_fxsr()`; GCC proves the call dead after inlining both `use_fxsr()` uses | (c)+(d) | kept |
| `include/linux/seqlock.h` - `__scoped_seqlock_invalid_target` becomes a static inline stub | unreachable `case ss_done:` after inlining `__scoped_seqlock_next(target)` with a constant target | (c)+(d) | kept |

## Linux 7.4-rc7 (`kernel-7.4-cproc.patch`)

| Hunk | What it worked around | Class | Status |
|---|---|---|---|
| `include/linux/unroll.h` - `__pick_unrolled` empty | `_Pragma` operator unimplemented in cpp | (a) | **retired**: cpp and cproc's own preprocessor evaluate `_Pragma` (see `tests/pragma_operator.c`) |
| `include/linux/compiler-gcc.h` - `__diag(s)` empty | `_Pragma(__diag_str(...))` | (a) | **retired**, same fix |
| `include/linux/seqlock.h` | as 6.12 | (c)+(d) | kept |
| `include/linux/moduleparam.h` - skip `MODULE_INFO` embedded-NUL assertion | `__builtin_strlen("literal")` not folded in a static assertion | (a) | **retired**: `eval.c` folds `__builtin_strlen` of a literal up to the first NUL (see `tests/builtin_strlen.c`) |
| `include/linux/types.h` - `u128` struct fallback | no `__int128` | (b)+(d) | kept |
| `arch/x86/include/asm/nospec-branch.h` | as 6.12 | (c) | kept |
| `arch/x86/include/asm/cpufeature.h` | as 6.12 | (c) | kept |
| `arch/x86/include/asm/bug.h` - `__WARN_FLAGS`/`__WARN_print_arg` inline the flag word | asm `"i"` operand from a constant-initialised local | (a) | **retired** |
| `arch/x86/include/asm/asm.h` | as 6.12 | (c) | kept |
| `arch/x86/kernel/vmlinux.lds.S` - 3 sections | as 6.12 | (c) | **retired** |
| `arch/x86/kernel/fpu/regset.c` | as 6.12 | (c)+(d) | kept |
| `lib/crypto/sha256.c` - use the generic path | x86 SIMD .S files cannot be assembled by the replacement `as` (`unsupported SSE instruction 'punpckldq'`) | (b) | kept |
| `lib/crypto/Makefile` - drop the x86 SIMD objects | same | (b) | kept |
| `lib/crypto/blake2s.c` - use the generic path | same | (b) | kept |
| `lib/zstd/common/compiler.h` - `DONT_VECTORIZE` empty | `__attribute__((optimize("no-tree-vectorize")))`; cproc already accepts and ignores `optimize`, so the attribute was harmless | (a, already fixed) | **retired** |
| `tools/objtool/check.c` - skip `.Lloc_*` symbols without instructions | replacement `as` emits `STT_NOTYPE` local labels; objtool tolerates them as-is | (a, already fixed) | **retired** |

## Remaining work, in order of value

1. **Frontend inlining of `__always_inline` definitions with constant
   arguments** (or deferring asm-immediate resolution until after QBE's
   inliner + GVN).  This is the single blocker for `cpufeature.h`,
   `asm.h`, `nospec-branch.h`, `seqlock.h` and `fpu/regset.c`; it needs
   both cross-function constant propagation and value-based branch folding.
2. **`__int128`** - see `toolchain/cproc/doc/int128.md`; retires the
   `types.h` hunk in both trees.
3. **SSE/AVX assembly** in the replacement assembler - retires the
   `lib/crypto` hunks and lets the kernel use its SIMD SHA-256/BLAKE2s.
