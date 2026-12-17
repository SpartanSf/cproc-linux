# Inlining and constant propagation into asm immediates

cproc emits code while parsing: a function body exists once, is lowered
immediately and discarded.  QBE's inliner (`toolchain/qbe/inline.c`) works on
the parsed IL after the whole input has been read, so it handles forward
calls and inlines single-call-site/always-inline helpers, but it cannot help
with an **asm immediate operand that is a function parameter**: the asm
statement is lowered to a thunk (register allocation, `%c[...]` substitution,
template text) while the function definition is parsed, when the parameter
is not a constant.

Three kernel hunks needed call-site constants inside `__always_inline`
bodies: `_static_cpu_has`/`__static_cpu_has` (`%c[feature]`,
`1 << (bit & 7)`, `&boot_cpu_data...[bit >> 3]`), `alternative_msr_write`
(`%c[feat]`) and `rip_rel_ptr` (`"i"(p)` with `p` also an `"=r"` output).
They are now retired by a frontend token-replay expansion instead of by
expanding every `__always_inline` call.

## Implementation

### Token capture and replay (`pp.c`, `pp.c` record generation)

`pp_record_begin()` captures the preprocessed token stream of a function
body.  Each recorded token carries a capture generation so a `peek()`
push-back is not recorded twice.  A brace depth counter stops capture at the
matching closing brace.

`pp_pushtokens()` pushes a copied token list followed by a sentinel `TSTOP`
onto the preprocessor context stack; the caller sets `tok` to the first body
token, parses normally, expects `tok.kind == TSTOP`, then calls
`pp_ctxrewind()` to discard the replay frame and restores the caller's saved
`tok`.  Replay tokens are marked non-expandable (the token stream was already
fully macro-expanded at capture time) and capture is paused while replaying
so expanded tokens are not appended to an enclosing function's capture.
Replay is nestable (inner `__always_inline` calls expanded during an outer
expansion save/restore the same state).

### Which functions are expanded (`needsinline`, `needmask`)

Only functions whose asm `"i"` operand depends on a parameter need frontend
expansion.  While parsing an inline definition, a failing `asmimm_resolve()`
expression is scanned for parameter identifiers; if it uses any, the
definition is marked `needsinline` with those parameter bits in `needmask`,
and the body is skipped by `emitfunc()` rather than emitting an out-of-line
copy with an unresolved immediate.  A genuine non-constant immediate (no
parameter dependency) still gets the normal
`asm immediate operand is not a constant expression` diagnostic.

`funcnoteinline()` records which parameters the body assigns, takes the
address of, or writes through an asm output (`parammod`, `paramasmout`).

### Call-site binding and expansion (`qbe.c:inline_expand`)

At an `EXPRCALL` to a `needsinline` function:

1. For each parameter in `needmask`, the argument is evaluated quietly
   (`asmimm_resolve1(..., note=false)`) on a copy.  Stable arguments are
   integer/pointer constants, link-time symbol addresses (`&var`, array
   decay, `&*p` simplified), or locals with a constant initialiser (numeric
   or symbol address, tracked by `funcinit` and used by the kernel's
   `startup_64_mode`/`gdt` style initialisers).
2. A required argument that is not stable:
   * if the enclosing function is itself an inline definition, the enclosing
     function is marked `needsinline` with the dependency parameter bits from
     `expr_parammask()` (or all its parameters when the dependency is through
     a local), and the call is skipped; its body will be expanded at its own
     call sites later;
   * otherwise compilation fails with the usual asm-immediate diagnostic
     (`tests/inline_asm_nonconst.c`).
3. Each parameter becomes a local declaration in a fresh scope whose parent
   is file scope:
   * a read-only required parameter (`!parammod && !paramasmout`) is
     substituted on every read by a deep copy of the call-site argument,
     marked `inlparam`;
   * any other parameter is materialised as an `alloc` slot, initialised at
     the call point from the lowered argument.  A required stable parameter
     that is only written by an asm output keeps its incoming constant as
     `constsym`/`constoff` metadata on the slot, so the input immediate of
     the same asm resolves to the incoming value while the output operand
     stores into the slot and later reads see the output.  This is what
     makes `rip_rel_ptr` work with the real template rather than assuming it
     is the identity.
4. The body tokens are replayed with `stmt()` into the caller's `func`.
   `return` inside the body stores into an 8-byte result slot and jumps to a
   continuation block (`funcinlret`, `struct inlctx` in `stmt.c`).  Regular
   C labels and `asm goto` labels are prefixed with the expansion id
   (`scopelabel`), so repeated expansions of the same helper in one function
   do not collide.

### `__builtin_constant_p` semantics

GCC evaluates `__builtin_constant_p` where it is written; a parameter is not
a constant inside the body even if every call passes one.  Substituting the
argument first would turn the kernel's

```c
if (__builtin_constant_p(size) && size <= 64 && size > 0) {
        ...
        val = *addr & GENMASK(size - 1, offset);   /* BUILD_BUG_ON if h < l */
```

into code GCC never builds.  Substituted parameter expressions are therefore
marked `inlparam`; `BUILTINCONSTANTP` checks the un-evaluated argument tree
for that marker and answers `0` if present.  Other expressions keep their
normal constant-predicate answer, and a body that mentions
`__builtin_constant_p` is still expandable.

### Forward-declared `__always_inline` calls

A call to an `__always_inline` declaration whose definition has not been
seen yet cannot be expanded immediately.  During its first parse the caller
is marked `deferbody` and its captured body tokens are saved; the body is
reparsed from those tokens after the whole translation unit has been read
(`emitdeferredfuncs()`), when the callee's `bodytoks`/`needsinline` masks are
known.  This covers the x86 IDT entry wrapper shape (wrapper calls
`__func` declared above and defined below) and a direct forward-declared
helper with a constant argument (`tests/inline_asm_const.c`).

## Tests

* `tests/inline_asm_const.c` - constant parameter immediates, wrapper
  propagation, forward-declared `__always_inline`, repeated `asm goto`
  expansion with labels, `__builtin_constant_p(param)` in an expanded body,
  and an input `"i"` operand whose parameter is also the asm output (symbol
  address immediate).
* `tests/inline_asm_nonconst.c` - negative test: a non-constant call-site
  argument to a `needsinline` immediate is rejected.
* Existing `tests/asm_imm_const.c`, `tests/asm_imm_modified.c`,
  `tests/asm_goto.c`, and the cproc golden suite exercise the surrounding
  asm/local-constant and label machinery.

Both kernels build and boot unpatched; see
`tools/patches/kernel-hunks-audit.md`.

## What QBE's inliner still does

QBE's inliner remains the general inline pass for small local functions and
single-call-site helpers, and together with `fold.c`/`gvn.c` it handles the
dead-branch cases (`fpu/regset.c`, `include/linux/seqlock.h`).  The frontend
pass is deliberately limited to functions marked `needsinline`, so kernel
headers full of `static inline` helpers are not duplicated in the frontend.

## Known boundaries

* Expanded return types are limited to `void`, integer/pointer types up to 8
  bytes (not `__int128`/floating point/aggregates); non-scalar returns fall
  back to an ordinary call (which fails if the callee was skipped as
  `needsinline`).
* Static locals in a `needsinline` body are not shared between multiple
  expansions, and `__func__` in an expanded body resolves to the caller's
  name.  The kernel's three cases do not use either; a future pass that
  expands arbitrary inline bodies would need per-callee static-local tables
  and a `__func__` override.
* A `needsinline` function whose address is taken (or that is called
  indirectly) has no emitted out-of-line body.
* Forward-declared callers are reparsed once at end of translation unit.  If
  a deferred **inline wrapper** turns out to need `needsinline` only after
  its own call sites were already parsed, those earlier call sites are not
  retroactively expanded; the kernels' forward wrappers do not have that
  shape (their bodies expand their leaf asm helpers at definition time).
