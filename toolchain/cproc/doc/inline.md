# Inlining and constant propagation through parameters

cproc emits code while it parses: a function body exists once, is lowered
immediately, and is then discarded.  GCC instead keeps the whole translation
unit in an IR and inlines `__always_inline`/small `static inline` functions
at their call sites, which is what lets constant arguments reach asm `"i"`
operands and constant conditions deep inside a helper.

This note records what the toolchain does today, what a frontend call-site
expansion would need, and the two places where the current single-pass design
stops it.  The kernel hunks that depend on it are listed in
`tools/patches/kernel-hunks-audit.md`.

## What exists

QBE's inliner (`toolchain/qbe/inline.c`) works on the parsed IL, after the
whole input has been read, so it does not have the forward-reference problem.
It inlines

* small local functions (cost budget), and
* functions with a single call site in the input up to the structural cap
  (`INLINE_ONE_INS`/`INLINE_ONE_BLK`) - the classic "called once" heuristic,

and it elides arguments for parameters the callee never reads.  Together with
the constant folding in `toolchain/qbe/{fold,gvn}.c` (integer identities,
constant branches through `copy`/phi chains, repeated fold-and-prune) this is
enough to delete the dead code in `fpu/regset.c` and `include/linux/seqlock.h`
without any kernel patch.

It cannot help with an **asm immediate operand that is a function
parameter**: cproc lowers the `asm` statement (register allocation, operand
block, template with `%c[...]` substituted) while parsing the definition, and
the template needs a literal at that point.  A call to a *later defined*
function cannot be reached from QBE's inliner either, because its arguments
are already part of the caller's IL - which is fine - but the *callee*'s asm
has already been lowered with the parameter unresolved.

## Frontend call-site expansion (prototyped, not enabled)

Design:

1. `pp.c` captures the preprocessed tokens of every inline function body
   while it is parsed (`recordbegin`/`recordend`), with a capture generation
   on each token so `peek()` push-backs are not recorded twice.
2. A call site to an `__always_inline` function evaluates the arguments into
   temporaries, then pushes the callee's tokens back onto the preprocessing
   context (`tokenpush`, terminating in a `TSTOP` token so the parser cannot
   read past the body) and re-parses the body with `stmt()`.
3. Each parameter becomes a local object in a scope whose parent is the file
   scope.  If the body never assigns the parameter and never takes its
   address, a *stable* argument (a constant, or a link-time address) is
   substituted for every read; otherwise the local is materialised and the
   argument stored into it.
4. `return` inside the expanded body stores into a result slot and jumps to a
   continuation block (`stmt.c`'s return path, `struct inlctx`).
5. `asm goto` labels of an expanded body get per-expansion blocks instead of
   the caller's label map, and `asm` immediates resolve against the
   substituted constants.

This compiles most of the kernel, including `_static_cpu_has`,
`alternative_msr_write` and the `test_bit`/`pte_*` families, and it retires
the three asm-immediate hunks except where one of the blockers below hits.
The prototype was not enabled because the blockers cannot be fixed inside the
inliner.

## Blockers

### 1. Forward calls need deferred emission

`cproc` emits a function when its definition is parsed.  A call that appears
*before* the callee's definition sees only a declaration, so there is no body
to expand.  The x86 IDT entry wrappers have exactly this shape:

```c
static inline __always_inline void
__exc_general_protection(struct pt_regs *regs, unsigned long error_code)
	__attribute__((...));                       /* declaration */

void exc_general_protection(...) { ... __exc_general_protection(regs, 0); ... }

static inline __always_inline void
__exc_general_protection(...) { ... static_cpu_has(...) ... }   /* definition */
```

The wrapper is emitted out of line with an unexpanded call, and the callee's
asm immediate cannot resolve, so the hunk is still needed.  Fixing this means
deferring body emission (buffer the IL of every function until the end of the
translation unit, or emit in a second pass), which changes the driver's
memory use and the `inline`-body capture logic - a larger architectural
change than an inliner.

### 2. `__builtin_constant_p` is a front-end predicate

GCC evaluates `__builtin_constant_p(x)` where `x` is written.  Inside a
function body its parameters are never constant, even when every call site
passes one.  Substituting first turns

```c
if (__builtin_constant_p(size) && size <= 64 && size > 0) {
	if (offset >= size) return size;
	val = *addr & GENMASK(size - 1, offset);   /* BUILD_BUG_ON if h < l */
```

into code GCC never instantiates: `GENMASK`'s build check fires for
`offset >= size`, a legal query.  The prototype therefore refuses to expand a
body whose `__builtin_constant_p` depends on a parameter, which also removes
those bodies from the asm-immediate path.

### 3. `rip_rel_ptr` is a genuine code-model difference

```c
static __always_inline __pure void *rip_rel_ptr(void *p)
{
	asm("leaq %c1(%%rip), %0" : "=r"(p) : "i"(p));
	return p;
}
```

The parameter is written by the asm's own output, so substituting the
incoming constant for reads after the asm is only valid when the template is
an identity.  Under cproc's kernel code model every symbol reference is
already RIP-relative (`leaq sym(%rip)`), so `return p;` *is* the same
function; `arch/x86/include/asm/asm.h` keeps a `__cproc__` variant for that
reason rather than relying on an inliner.

## What a future pass should do

1. Defer function-body emission so a translation unit is complete before any
   body is lowered (this also lets `needsinline` propagation see every call
   site).
2. Then enable the token-replay expansion described above; the pieces that
   already worked are worth reusing: capture with a generation counter,
   `TSTOP`-terminated `tokenpush` with a context rewind, per-expansion
   `asm goto` label maps, `copyexpr`/`stableexpr` parameter binding, and the
   `needsinline` marking of definitions whose asm immediates need a call-site
   constant.
3. Keep `__builtin_constant_p` answers stable across expansion (evaluate the
   predicate on the unsubstituted expression, or refuse as the prototype did).
