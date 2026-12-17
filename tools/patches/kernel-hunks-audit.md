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
| `lib/crypto/sha256.c` - use the generic path | the replacement `as` rejected the x86 SIMD `.S` files (`unsupported SSE instruction 'punpckldq'`) | (a) | **retired**: `as` encodes the SSE2/SSSE3/SSE4.1, SHA-NI, BMI2 and AVX/AVX2/AVX-512VL forms the primitives use (see below) |
| `lib/crypto/Makefile` - drop the x86 SIMD objects | same | (a) | **retired**, same fix; `lib/crypto/x86/{sha256-{ssse3,avx,avx2,ni}-asm,blake2s-core}.o` build again |
| `lib/crypto/blake2s.c` - use the generic path | same | (a) | **retired**, same fix |
| `lib/zstd/common/compiler.h` - `DONT_VECTORIZE` empty | `__attribute__((optimize("no-tree-vectorize")))`; cproc already accepts and ignores `optimize`, so the attribute was harmless | (a, already fixed) | **retired** |
| `tools/objtool/check.c` - skip `.Lloc_*` symbols without instructions | replacement `as` emits `STT_NOTYPE` local labels; objtool tolerates them as-is | (a, already fixed) | **retired** |

### x86 SIMD assembler support (retires the `lib/crypto` hunks)

`toolchain/binutils/as.c` now encodes the vector instruction families the
kernel's SHA-256 and BLAKE2s primitives need:

* legacy SSE/SSE2 packed integer ALU, shifts and moves
  (`paddd/q`, `psubd`, `pand(n)`, `por`, `pxor`, `punpck{l,h}{dq,qdq}`,
  `psll/psrl/psra{,d,q}`, `pslldq`, `psrldq`, `movdqa`, `movdqu`);
* SSSE3/SSE4.1 shuffles (`pshufb`, `palignr`, `pshufd`, `pshufhw`, `pshuflw`);
* SHA extensions (`sha256rnds2`, `sha256msg1`, `sha256msg2`, no prefix);
* BMI2 `rorx` and GP `bswap`;
* AVX/AVX2 via 2/3-byte VEX prefixes with `ymm` operands, three-operand
  form (`vpshufb`, `vpalignr`, `vperm2i128`, `vextracti128`, `vpmovzxbd`,
  `vzeroupper`, ...);
* AVX-512VL via EVEX prefixes (`vprord`, `vprold`, `vpternlogd`,
  `vpermi2d`).

The encodings are byte-identical to GNU as for the instructions in
`tests/asm_simd_enc.s` (see `tests/self-test.sh`), `tests/asm_simd.S`
executes the same instructions, and `tests/asm_kernel_simd.sh` links the
kernel objects built by the verifier against reference SHA-256/BLAKE2s
implementations and compares digests over 1..40 blocks.

Two assembler gaps that only surfaced with these files are fixed as well:
comma-separated `.octa` values (the AVX2 shuffle masks are
`.octa mask, mask`, and dropping the second half silently produced wrong
hashes) and GAS operator precedence in displacements (`K256+32*4(%rip)`,
`(\i-32)*4(%rax)`).

Families still not encoded (not needed by any object this config builds):
AES-NI/PCLMUL (`aes-*`, `ghash-pclmul`), AVX-512 crypto (`aria`, `sm4`,
`vaes`), the ChaCha/Poly1305/SHA-1/SHA-512 `.S` files (their
`CONFIG_CRYPTO_LIB_*_ARCH` symbols are off), plus `ymm16..31`/mask-register
operands (`k1..k7`) and EVEX disp8*N compression.

## Remaining work, in order of value

1. **Frontend inlining of `__always_inline` definitions with constant
   arguments** (or deferring asm-immediate resolution until after QBE's
   inliner + GVN).  This is the single blocker for `cpufeature.h`,
   `asm.h`, `nospec-branch.h`, `seqlock.h` and `fpu/regset.c`; it needs
   both cross-function constant propagation and value-based branch folding.
2. **`__int128`** - see `toolchain/cproc/doc/int128.md`; retires the
   `types.h` hunk in both trees.
3. ~~**SSE/AVX assembly** in the replacement assembler~~ - done: the
   `lib/crypto` hunks are retired and the kernel builds and runs its SIMD
   SHA-256/BLAKE2s again.
