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

3 files remain: `arch/x86/include/asm/cpufeature.h`,
`arch/x86/include/asm/asm.h`, `arch/x86/include/asm/nospec-branch.h`.

| Hunk | What it worked around | Class | Status |
|---|---|---|---|
| `include/linux/types.h` - `u128` struct fallback | no `__int128`/`__SIZEOF_INT128__` | (a) | **retired**: cproc implements `__int128`/`unsigned __int128` and defines `__SIZEOF_INT128__=16`; both kernels compile `lib/math/div64.c`, `cmpxchg_64.h`, `percpu.h` and `include/linux/math64.h` on the native 128-bit paths. See `toolchain/cproc/doc/int128.md` |
| `arch/x86/include/asm/bug.h` - inline `__auto_type __flags` into `_BUG_FLAGS` | asm `"i"` operand did not fold a constant-initialised local | (a) | **retired**: cproc folds locals with constant initialisers (verified with `tests/asm_imm_const.c`) |
| `arch/x86/kernel/vmlinux.lds.S` - 3 sections emitted unconditionally | alternative.c passes section boundary symbols to no-op stubs; GCC's IPA drops the arguments | (c) | **retired**: QBE elides arguments of parameters the callee never reads (see `toolchain/qbe/inline.c:deadarg`) |
| `arch/x86/kernel/fpu/regset.c` - compile the IA32 converters even without `CONFIG_IA32_EMULATION` | `save_fsave_header()` (static inline, reachable) references `convert_from_fxsr()`; GCC proves the call dead after inlining both `use_fxsr()` uses | (c) | **retired**: QBE folds `x &= 0` style identities, propagates the constant through `copy`/single-valued `phi`, folds constant `jnz`, prunes the dead block, and inlines the large single-call-site helper (`__fpu_restore_sig`) so the unreferenced body and its `convert_from_fxsr`/`convert_to_fxsr` references disappear. `tests/dead_branch_fold.c`, `tests/inline_once.c` |
| `include/linux/seqlock.h` - `__scoped_seqlock_invalid_target` becomes a static inline stub | unreachable `case ss_done:` after inlining `__scoped_seqlock_next(target)` with a constant target | (c) | **retired**: same QBE machinery. `__always_inline` bodies called once are inlined, the constant target folds the case comparison chain, and the unreachable block (the only reference to the undefined extern) is dropped |
| `arch/x86/include/asm/cpufeature.h` - `_static_cpu_has` uses `boot_cpu_has` | `%c[feature]` immediate is a function *parameter* of `__always_inline`; needs inlining + constant propagation | (c) | kept, see "asm immediates from parameters" below |
| `arch/x86/include/asm/asm.h` - `rip_rel_ptr` returns its argument | `"i"(p)` where `p` is also the `"=r"` output of the same asm; the immediate must be the value the parameter had *before* the asm | (c)+(b) | kept, see below |
| `arch/x86/include/asm/nospec-branch.h` - `alternative_msr_write` as a macro | `%c[feat]` immediate is a parameter; needs inlining | (c) | kept, see below |

## Linux 7.4-rc7 (`kernel-7.4-cproc.patch`)

3 files remain: `arch/x86/include/asm/nospec-branch.h`,
`arch/x86/include/asm/cpufeature.h`, `arch/x86/include/asm/asm.h`.

| Hunk | What it worked around | Class | Status |
|---|---|---|---|
| `include/linux/unroll.h` - `__pick_unrolled` empty | `_Pragma` operator unimplemented in cpp | (a) | **retired**: cpp and cproc's own preprocessor evaluate `_Pragma` (see `tests/pragma_operator.c`) |
| `include/linux/compiler-gcc.h` - `__diag(s)` empty | `_Pragma(__diag_str(...))` | (a) | **retired**, same fix |
| `include/linux/moduleparam.h` - skip `MODULE_INFO` embedded-NUL assertion | `__builtin_strlen("literal")` not folded in a static assertion | (a) | **retired**: `eval.c` folds `__builtin_strlen` of a literal up to the first NUL (see `tests/builtin_strlen.c`) |
| `include/linux/types.h` - `u128` struct fallback | no `__int128` | (a) | **retired**: cproc implements `__int128`/`__SIZEOF_INT128__=16`, see 6.12 above and `toolchain/cproc/doc/int128.md` |
| `arch/x86/include/asm/bug.h` - `__WARN_FLAGS`/`__WARN_print_arg` inline the flag word | asm `"i"` operand from a constant-initialised local | (a) | **retired** |
| `arch/x86/kernel/vmlinux.lds.S` - 3 sections | as 6.12 | (c) | **retired** |
| `lib/crypto/sha256.c` - use the generic path | the replacement `as` rejected the x86 SIMD `.S` files (`unsupported SSE instruction 'punpckldq'`) | (a) | **retired**: `as` encodes the SSE2/SSSE3/SSE4.1, SHA-NI, BMI2 and AVX/AVX2/AVX-512VL forms the primitives use (see below) |
| `lib/crypto/Makefile` - drop the x86 SIMD objects | same | (a) | **retired**, same fix; `lib/crypto/x86/{sha256-{ssse3,avx,avx2,ni}-asm,blake2s-core}.o` build again |
| `lib/crypto/blake2s.c` - use the generic path | same | (a) | **retired**, same fix |
| `lib/zstd/common/compiler.h` - `DONT_VECTORIZE` empty | `__attribute__((optimize("no-tree-vectorize")))`; cproc already accepts and ignores `optimize`, so the attribute was harmless | (a, already fixed) | **retired** |
| `tools/objtool/check.c` - skip `.Lloc_*` symbols without instructions | replacement `as` emits `STT_NOTYPE` local labels; objtool tolerates them as-is | (a, already fixed) | **retired** |
| `include/linux/seqlock.h` | as 6.12 | (c) | **retired** |
| `arch/x86/kernel/fpu/regset.c` | as 6.12 | (c) | **retired** |
| `arch/x86/include/asm/nospec-branch.h` | as 6.12 | (c) | kept |
| `arch/x86/include/asm/cpufeature.h` | as 6.12 | (c) | kept |
| `arch/x86/include/asm/asm.h` | as 6.12 | (c)+(b) | kept |

## QBE passes added for the dead-code hunks

All of these are general optimisations; none knows about the kernel.

* `toolchain/qbe/fold.c:idref` - integer identities with one constant
  operand (`x & 0`, `x | 0`, `x & -1`, `x * 1`, `x - 0`, `x << 0`, `x / 1`,
  ...).  cproc emits these from C source that GCC folds in the front end
  (`ia32_fxstate &= (IS_ENABLED(...) || ...)`), so folding them exposes the
  constant to the branch folder.
* `toolchain/qbe/gvn.c:constref` - resolves a branch condition through
  `copy` chains and multi-predecessor phis whose incoming values are all the
  same value; `cjmpfold` then collapses the branch, and `gvn()` repeats
  fold/prune until nothing changes because pruning a predecessor can turn a
  phi into a single-valued one.
* `toolchain/qbe/inline.c` - single-call-site inlining budget raised to the
  structural cap (`INLINE_ONE_INS/BLK`), the classic "called once" heuristic.
  This is what makes a large helper's constant arguments visible without
  duplicating code, and it lets the helper itself disappear when its only
  call site was inlined.
* `toolchain/qbe/inline.c:presimpl` - forwards a constant stored into a local
  `alloc` slot to the loads later in the same block (dropped at any call).
  cproc materialises parameter copies and loop variables that way, so the
  constant was otherwise stopped by the slot.
* A GVN regression exposed by the wider inlining budget (CSE across sibling
  blocks left a use dominated by no definition) is fixed by the same
  `constref`/`cjmpfold` iteration over pruned CFGs.

## asm immediates from parameters (3 hunks, kept)

`_static_cpu_has` (`%c[feature]`, `1 << (bit & 7)`, `&boot_cpu_data...[bit >> 3]`),
`alternative_msr_write` (`%c[feat]`) and `rip_rel_ptr` (`"i"(p)` with `p`
also an `"=r"` output) all need the **call site's constant** inside the
callee's asm template.  cproc lowers asm while it parses, before any
cross-function propagation, so the parameter is not a constant there.

A frontend call-site expansion was prototyped: the definition captures its
preprocessed tokens (`pp.c:recordbegin/recordend`), a call site pushes them
back with `tokenpush` and re-parses (`qbe.c:inline_call`), constant arguments
are substituted for clean parameters, and an `asm goto` inside an expanded
body gets its own label blocks.  It compiles, and it retires most of the
kernel, but it cannot finish:

1. **Forward calls.**  cproc emits a function when it is parsed, so a call to
   an `__always_inline` function defined *later* in the translation unit
   cannot be expanded.  The kernel has exactly this shape in the IDT entry
   wrappers (`exc_general_protection` calls `__exc_general_protection`
   declared just above and defined just below), so the wrapper's body is
   emitted out of line with the unexpanded call, and the callee's asm
   immediate cannot resolve.  Fixing this needs deferred body emission (a
   two-pass front end), not an inliner tweak.
2. **`__builtin_constant_p` semantics.**  GCC evaluates the predicate where it
   is written, so a parameter is never constant inside the body; substituting
   the argument first turns `__builtin_constant_p(size)` into 1 and
   instantiates kernel code GCC never builds (`GENMASK`'s
   `BUILD_BUG_ON_ZERO` in `find_next_bit`).  The prototype marks such bodies
   as not expandable, which keeps them out of the asm-immediate path.
3. **`rip_rel_ptr`.**  Its parameter is written by the asm's own `"=r"`
   output, so substituting the incoming constant for later reads is only
   valid if the template is an identity.  Under cproc's kernel code model
   every symbol reference is already RIP-relative, so the helper *is* the
   identity; the hunk is classified (b) and is the natural cproc-specific
   form of `RIP_REL_REF`.

`toolchain/cproc/doc/inline.md` records the prototype design and these
blockers.  The QBE-level passes above are the part that is enabled.

### x86 SIMD assembler support (retires the `lib/crypto` hunks)

`toolchain/binutils/as.c` encodes the vector instruction families the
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

1. ~~**`__int128`**~~ - done: see `toolchain/cproc/doc/int128.md`; the
   `types.h` hunk is retired in both trees.  Remaining gaps (128-bit
   division/modulo, signed 128-bit `_BitInt`-style edge cases, float
   conversions, varargs) are listed there; none is used by the kernels.
2. **Deferred function emission** (two-pass front end) so `__always_inline`
   calls that appear before the definition can be expanded; that is the
   precondition for retiring the three asm-immediate hunks, see
   `toolchain/cproc/doc/inline.md`.
3. ~~**SSE/AVX assembly** in the replacement assembler~~ - done: the
   `lib/crypto` hunks are retired and the kernel builds and runs its SIMD
   SHA-256/BLAKE2s again.
