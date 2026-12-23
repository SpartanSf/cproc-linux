# Changelog

All notable changes to Cproc-Linux are recorded here. The project version
is tracked in `VERSION`.

## Unreleased — verification, provenance, and portability hardening

This pass makes the 0.3.5 verification claims reproducible and honest; the
project version remains 0.3.5.

### Kernel verification

- The 7.4-rc7 verifier now requires a non-empty `CPROC_RECORD` TSV
  (`CPROC_FALLBACK=1` with `CPROC_GCC=/bin/false`) and fails unless every
  row is `cproc ok`, with zero `cproc error`, `gcc-fallback`, or malformed
  rows. It also fails when the fake `gcc`/`cc`/`g++`/`clang` wrapper log is
  non-empty or the build log contains `falling back to gcc`.
- `cc-cproc` records `cproc ok`/`cproc error` rows when `CPROC_RECORD` is
  set even without enabling fallback; a cproc failure is reported directly
  instead of invoking a host compiler.
- Re-run result: 683 `CC` + 18 `HOSTCC`, 715 cproc C compiles (715 ok,
  0 errors, 0 fallbacks), 49 `.S` inputs (45 Kbuild `AS`), `RESULT OK`.
  Linux 6.12.122 also re-ran cleanly (681 cproc ok, 0 errors/fallbacks).
- `QEMU_CPU=<model>` pins the boot CPU model; `CPROC_SIMD_CHECK=1` wires
  `tests/asm_kernel_simd.sh` into the verifier summary. Boots with
  `QEMU_CPU=Skylake-Client` and `QEMU_CPU=Cascadelake-Server` were
  re-verified (`RESULT OK`; QEMU TCG warns about unsupported CPUID
  features but boots).
- Both verifiers standardize on `HOSTCC` (with `HOST_CC` as an alias) and
  preflight a `-static` link instead of listing `gcc` as a prerequisite.

### Downloads and userland tests

- musl 1.2.5 and BusyBox 1.37.0 are fetched from their official release
  URLs (with documented byte-identical Buildroot mirror fallbacks) through
  the new `tools/fetch-verified.sh`, which downloads to a `mktemp` part
  file in `build/src/` and verifies the pinned SHA-256 before extraction.
  A mismatched cached tarball is a hard error. Provenance docs list the
  actual URLs and hashes.
- New `tests/musl/` suite plus `tools/verify-musl.sh` (also run by
  `build-musl.sh`): argc/argv, environment, malloc/realloc/free, stdio,
  qsort, file I/O, stat, errno, setjmp/longjmp, fork/waitpid/execl,
  pthreads/mutex, and static TLS (host `as`; explicit `SKIP` when absent).
  Result: 7 passed, 0 failed.
- BusyBox's ash check now exercises `>`, `>>`, `<`, and `2>` redirection
  instead of only claiming redirection coverage.
- `tools/musl-cc` resolves `MUSL_CC_AS` given as a bare name or relative
  path through `command -v` / a private symlink directory.
- `tools/build-system.sh` writes a reproducible initramfs (sorted paths,
  `cpio --reproducible`, and a stripped `cproc-exit` helper); repeated
  builds from the same staged tree are byte-identical. Fresh-download runs
  of musl (tarball hash verified) and BusyBox (tarball hash verified)
  rebuilt, passed the 7-test musl suite / 61-applet checks, and the system
  boot re-ended at `CPROC_SYSTEM: RESULT OK`.

### Provenance and licensing

- `docs/attribution.md` records the unresolved status of the
  Cproc-Linux lineage `cpp`, binutils, and minimal headers: no Cproc-Linux license
  file, SPDX identifier, copyright line, or snapshot metadata is present,
  so Cproc-Linux does not relicense those files. `LICENSE`,
  `THIRD_PARTY_NOTICES.md`, and `docs/attribution.md` now state this
  explicitly.

### Portability and documentation

- Generated kernel/BusyBox compiler wrappers are POSIX `sh` instead of
  `bash`; the non-POSIX `-nt` comparison is removed.
- `cc-cproc` honours `TMPDIR`, derives its root from the last matching
  `/build/bin/` or `/tools/` component and validates `build/bin/cproc`,
  and takes its version string from `VERSION` at build time.
  `build-toolchain.sh` prints PGO used/fallback status and fails on a
  version mismatch between the built tools and `VERSION`.
- Docs now state the self-test prerequisites, the optional host-`as`
  cross-check, the `HOSTCC`/static-libc requirement, the actual musl test
  coverage, `long double` behaviour (16-byte default/rejected
  initialized values; 8-byte only in musl mode), the exact initramfs size,
  `45` Kbuild `AS` + `49` wrapper `.S` counts, and refreshed next steps.

## 0.3.7 — 2026-12-23

Linux 7.4 stable support.

### Kernel verification

- The 7.4 verifier now downloads the official Linux 7.4 release tarball
  from `cdn.kernel.org/pub/linux/kernel/v7.x/` and verifies the published
  SHA-256 `df84946a4ed73cf1a180ba0e277663cf6876ad670d8edc6d82998c9ac1706cbe`.
- Linux 7.4 builds from an unmodified tarball and boots: 683 `CC` + 18
  `HOSTCC`, 715/715 cproc compiles recorded, 0 errors, 0 fallbacks,
  `bzImage` 1,549,312 bytes, `vmlinux` 10,991,704 bytes,
  `CPROC_BOOT: RESULT OK`.
- Warnings: 1,753 objtool + 13 modpost + 0 compiler.
- Linux 6.12.122 remains verified (681 cproc compiles, boot OK).
- Updated CI, container demo, build scripts, test paths, configs, and
  documentation from `7.4-rc7` to Linux 7.4; CI still boots the
  cproc-built userland.
- `VERSION` and compiler identity bumped to `0.3.7`.

## 0.3.6 — 2026-12-17

Final adversarial review and hardening pass. Four independent review agents
audited the fork against upstream cproc/QBE; a second wave reproduced every
finding; a third wave fixed the confirmed bugs in isolated worktrees and
re-verified the merged result. Linux 6.12.122 and 7.4-rc7 still build
unpatched and boot with the GCC-free system.

### cproc frontend

- `__int128` no longer carries `PROPINT`; integer contexts explicitly accept
  `PROPINT|PROPINT128`, and unsupported 128-bit switch/array/asm cases get
  clear diagnostics.
- Fixed `copyexpr()` copying the sibling `next` link (multi-argument inline
  substitution, double side effects and false rejections).
- Fixed the inline-body miscompile: `needsinline` bodies whose asm was
  skipped are no longer classified/constant-folded, which had turned every
  `__static_cpu_has()` test true and halted early boot with `#UD`.
- Recursive `needsinline` expansion is diagnosed instead of crashing;
  out-of-line references get a deferred error rather than an undefined
  symbol; unused inline bodies stay silent.
- Constant 128-bit multiply, 128→`_Bool`, asm-immediate casts, asm-output
  invalidation, const-local propagation, `_Pragma` capture, weak+hidden
  directives, `noproto` promotions, unnamed inline arguments, asm diagnostic
  locations, and const pointer-to-symbol immediates fixed.
- cproc driver now consumes separate `-MF`/`-MT`/`-MQ` arguments correctly.

### QBE backend

- `presimpl` invalidates its constant map on every store/clobber (including
  blit, VLA salloc, cproc asm memory ops), tracks store width/sign, and
  avoids stale/aliased forwarding; base redefinition and address escape are
  handled.
- Inliner no longer binds `Oparc` by-value aggregate parameters to the
  caller's object (write-through bug); such callees are not inlined.
- GVN `jnz` folding truncates to the low 32 bits, matching QBE semantics.
- `paramunused` only treats unescaped alloc-derived slots as dead, and
  `deadarg` respects exported/interposable callees while preserving kernel
  cmodel elision.

### cpp

- Correct `#if` character escapes, multi-character constants, and
  signed/unsigned arithmetic (fixes musl `limits.h` `CHAR_MIN`).
- Signed-char default (`__CHAR_UNSIGNED__` only with `-funsigned-char`).
- `#line`/linemarkers and physical/logical line tracking, including
  multiline macro arguments and `__LINE__`/`__FILE__`.
- Nested `#include_next`, `defined`/`__has_include` boundaries and search
  rules, GNU `, ## __VA_ARGS__` comma elision, cross-line macro invocation,
  effective `-nostdinc`, ordered `-D/-U`, `-iquote`/`-isystem`/`-idirafter`
  phases, `//` line continuation, and dependency target naming.

### binutils

- `lzcnt` no longer encodes as `tzcnt`; VEX immediate shifts with memory
  sources use EVEX; segment overrides are emitted by all memory encoders;
  AVX2 variable shifts added; `rdpid` REX.B and width corrected.
- Operand-width validation for `movd/movq/vmovd/vmovq/rorx`, `.if` binary
  literals, `jecxz` prefix/range, 64-bit immediate ranges, 3-operand
  `sha256rnds2`, tzcnt/lzcnt/popcnt validation, and missing
  `--dump-section`.
- `nm --size-sort`, `objcopy --prefix-symbols` (symtab only, no `.dynstr`
  corruption), objcopy bounds/overflow hardening, and real glob matching
  with `!` negation for `--remove-section`.

### Integration, downloads, tests

- Both kernel verifiers require per-file compile records with zero errors
  and zero fallbacks; forbidden-compiler and fallback gates enforced.
- musl and BusyBox downloads use official URLs with pinned SHA-256 values,
  mirror fallback, and `build/src` temp files; musl has a 7-test runner.
- BusyBox builds with Linux UAPI headers after `-nostdinc` became effective;
  ash redirection checks added.
- Reproducible initramfs, `QEMU_CPU` support, static-libc preflight,
  `TMPDIR`/version handling in `cc-cproc`, PGO status reporting, license
  status documentation, and refreshed release documentation.

### Release engineering

- `ci/check.sh` plus GitHub Actions and Codeberg/Forgejo workflow examples
  run the toolchain build, self-tests, cproc golden suite, QBE suite, and
  the pinned-download kernel verifiers on a fresh checkout; a fast QEMU-free
  job and a scheduled 7.4-rc7 build/boot job are included.
- `tools/container/` builds 6.12.122 and 7.4-rc7 inside a Debian image with
  no compiler executables and boots the results on the host; kernel
  tarballs stay out of the image and are SHA-256-checked through the
  verifiers.
- `tools/make-release.sh` emits a versioned source tarball, SHA-256 file,
  and manifest, and refuses dirty trees unless `--allow-dirty` is given.
- `CPROC_NO_BOOT=1` on both verifiers supports build-only CI/container
  runs without QEMU or a host C compiler.

### Final verification

- Self-tests: **205 passed, 0 failed**.
- cproc golden: **213/213**; QBE suite: all fine (93 `.ssa` cases).
- Linux 6.12.122: 681 cproc compiles (630 + 51), 0 fallback, unpatched,
  `bzImage` 1,311,744 bytes, boot OK.
- Linux 7.4-rc7: 683 `CC` + 18 `HOSTCC`, 715/715 recorded cproc compiles,
  0 fallback, unpatched, `bzImage` 1,549,312 bytes, boot OK; 1,753 objtool
  + 13 modpost + 0 compiler warnings.
- musl 7/7 userland tests, BusyBox 61 applets (433,112 bytes), reproducible
  454,144-byte initramfs, full system boot on both kernels, and Skylake/
  Cascadelake QEMU CPU models: `CPROC_SYSTEM: RESULT OK`.

## 0.3.5 — 2026-12-17

Zero kernel patches: Linux 6.12.122 and Linux 7.4-rc7 build from
unmodified released tarballs and boot with the cproc toolchain. Both
`tools/patches/kernel-*.patch` files are now empty (0 bytes).

### Constant-parameter inline expansion

The remaining three hunks (`cpufeature.h`, `nospec-branch.h`, `asm.h`)
were asm `"i"` immediates that are parameters of `__always_inline`
helpers. The cproc frontend now:

- captures preprocessed inline function bodies and marks definitions
  whose asm `"i"` operand depends on a parameter (`needsinline` with a
  need mask), skipping out-of-line emission for them;
- expands `__always_inline`/inline calls with stable constant or
  symbol-address arguments, substituting read-only constant parameters as
  `inlparam` expressions while preserving `__builtin_constant_p(param) == 0`
  inside the expanded body;
- materialises parameters written by an asm output while keeping their
  incoming constant metadata for input immediates of the same asm (so
  `rip_rel_ptr` uses the real asm template, including local
  symbol-address initialisers);
- supports wrapper propagation, per-expansion label namespacing for
  `asm goto`, result slots/continuations for returns, and deferred
  reparse of callers of forward-declared `__always_inline` functions;
- still rejects non-constant call-site immediates with a normal
  diagnostic.

Documented boundaries (`toolchain/cproc/doc/inline.md`): expanded returns
are limited to `void` and scalar/pointer types up to 8 bytes; static
locals in expanded bodies are not shared across multiple expansions;
`__func__` resolves to the caller name; taking the address of such a
function leaves no out-of-line body; transitive propagation through a
forward-declared inline wrapper is not retroactive. None of the verified
kernel paths rely on those cases.

### Replacement binutils

Review of the host-runnable `as`/`nm`/`objcopy`/`readelf` replacements
fixed encoding, validation and robustness gaps, all checked byte-for-byte
against GNU Binutils 2.44:

- `as`: `lzcnt` now uses 0F BD (it was encoded as `tzcnt`); VEX
  immediate shifts with a memory source are encoded as GNU as does
  (EVEX), with the correct W bit per form; AVX2 variable shifts
  (`vpsllvd`/`vpsllvq`/`vpsrlvd`/`vpsrlvq`/`vpsravd`) added, including the
  ymm form whose count is an xmm register; `rdpid` requires a 64-bit GP
  destination and sets REX.B for r8–r15; `movd`/`movq`/`vmovd`/`vmovq`
  widths are validated (a 64-bit GP source still promotes `movd`, `movq`
  with a 32-bit GP register is an error) and `movq` from memory uses
  GNU's F3 0F 7E form; `rorx` operand widths must agree;
  `sha256rnds2` accepts GNU's 3-operand form; `jecxz` emits the 0x67
  override in 64-bit code and rel8 targets are range-checked; immediates
  outside a sign-extended imm32 field and shift counts outside imm8 are
  rejected instead of truncated; `.if`/`.set`/`.rept` accept `0b[01]+`
  and reject bad digits. Segment overrides are now emitted (first, in
  GNU's prefix order) by every memory encoder — SSE, VEX, EVEX, tzcnt/
  lzcnt/popcnt, invpcid, cmpxchg8b/16b, x87 and the far-pointer forms.
- `nm`: `--size-sort` sorts by size and shows the size in the value
  column (GNU behaviour) instead of toggling `--print-size`; `-r` also
  reverses numeric order; `-t` no longer walks past the option string
  (which corrupted argv parsing).
- `objcopy`: `--dump-section` of a missing section is diagnosed like GNU;
  `--prefix-symbols` only touches `.symtab`, leaving `.dynsym`/`.dynstr`/
  `.dynamic` (exported names, SONAME, dlsym) intact; the rebuild
  bounds-checks both tables and sizes the new string table by the exact
  per-symbol sum (duplicate `st_name` overflow); `--wildcard -R` uses a
  real glob matcher with `?`/`[...]` and leading `!` negation, so
  `-R '.rel*' -R '!.rel*.dyn'` keeps `.rela.dyn`.
- `readelf`: `-s` bounds-checks both the symbol table and its string
  table.

### Tests and verification

- Self-tests: **160 passed, 0 failed** (new `inline_asm_const`,
  `inline_asm_nonconst` negative case; new `asm_fix_enc.s` byte-for-byte
  encoding checks against GNU as, ~30 rejected-form checks, `nm
  --size-sort`, `objcopy --dump-section`/`--prefix-symbols`/`--wildcard`
  end-to-end tests and corrupt-ELF fixtures under AddressSanitizer).
- cproc golden: **206/206**; QBE suite all fine.
- Linux 6.12.122: unpatched, 681 cproc ok (630 + 51), 0 gcc fallback,
  30 s, boot OK, `bzImage` 1,303,552 bytes.
- Linux 7.4-rc7: unpatched, `CC=683` + `HOSTCC=18`, `AS=45`, 0 fallback,
  38 s, boot OK, `bzImage` 1,541,120 bytes; warnings 1,585 lines (1,572
  objtool, 13 modpost, 0 compiler).
- Extra CPU-model boots for both kernels (`Skylake-Client`,
  `Cascadelake-Server`): `CPROC_BOOT: RESULT OK`.
- musl (1,280 objects, 218 headers), BusyBox (61 applets), and full system
  boot on both kernels: OK.
- `VERSION` and tool strings bumped to `0.3.5`.

## 0.3.4 — 2026-12-17

Native `__int128` support, retiring the `u128` kernel workaround. Both
kernel compatibility patches drop from 4 files to 3.

### `__int128`

- New `TYPEINT128` type (`PROPINT128` kept separate from `PROPINT` so
  size≤8 promotion/switch/asm assumptions stay untouched), 16-byte
  alignment, signed and unsigned forms, `__SIZEOF_INT128__=16` predefined
  in both host and Cproc-Linux driver configs.
- Two-word aggregate value model `{u64 lo, hi}` reusing cproc's aggregate
  ABI: by-value args/returns, asm operands, struct/union members, pointer
  casts, explicit `align 16` in QBE types.
- Implemented: conversions to/from integers and pointers, `_Bool`,
  sizeof/alignof, `+ - *`, unary `-`, bitwise ops, `++/--`, compound
  assignments, constant and variable shifts, signed arithmetic right
  shift, all comparisons, logical ops, truthiness, 128-bit constants and
  static initialisers.
- Verified with host differential tests against GCC across random and edge
  operands and cross-compiler ABI calls, plus new golden/self-tests.
- Not supported (documented in `toolchain/cproc/doc/int128.md`): 128-bit
  `/` and `%` (clear error), float↔128 conversions, 128-bit constants in
  64-bit-only constant expressions (switch/case, array bounds,
  `_Static_assert` of 128-bit values), varargs `__int128`,
  `_BitInt(128)`.

### Patch reduction

- Linux 6.12.122 and 7.4-rc7: kernel patch **4 → 3 files** (retired
  `include/linux/types.h` `u128` fallback).
- Remaining (both): `cpufeature.h`, `asm.h`, `nospec-branch.h` — asm
  immediates that are `__always_inline` parameters; deferred second-pass
  function emission is designed in `toolchain/cproc/doc/inline.md`.

### Tests and verification

- Self-tests: **110 passed, 0 failed** (new `int128.c`).
- cproc golden: **206/206** (five new `int128-*` cases).
- 6.12.122: 681 cproc ok, 0 fallback, boot OK.
- 7.4-rc7: 683 CC + 18 HOSTCC, 0 fallback, boot OK, 1,572 objtool + 11
  modpost + 0 compiler warnings.
- musl, BusyBox, and full system boot remain green.
- `VERSION` and tool strings bumped to `0.3.4`.

## 0.3.3 — 2026-12-17

QBE optimisation work retires the dead-branch/dead-call kernel workarounds:
both kernel compatibility patches drop from 6 files to 4, and 7.4-rc7
warnings fall from 1,655 to 1,582 lines.

### QBE optimiser

- **Integer identity folding** (`fold.c`): `x&0`, `x|0`, `x&-1`, `x*1`,
  `x-0`, shifts by 0, `/1`, `%1`, etc. These are the shapes cproc emits
  from kernel `IS_ENABLED() || ...` expressions.
- **Branch folding through copies and phis** (`gvn.c`): resolve branch
  conditions through copy chains and single-valued phis, fold the branch,
  prune the CFG, and repeat until stable. This exposes the next branch as
  phis become single-valued.
- **Larger single-call-site inlining budget** (`inline.c`): the classic
  "called once" structural cap now applies to `__fpu_restore_sig`-sized
  functions (158 instructions / 35 blocks) without duplicating code, so
  unreferenced inline bodies and their calls disappear.
- **Constant local forwarding** (`inline.c`): a constant stored into a
  local `alloc` slot is forwarded to later loads in the same block
  (invalidated at calls), letting the inliner see `ia32_fxstate == 0`.
- Fixed a latent GVN/CFG bug where CSE across sibling blocks produced a
  use not dominated by any definition; the fold/prune loop keeps the
  pruned CFG consistent.

### Patch reduction

- Linux 6.12.122: kernel patch **6 → 4 files** (retired
  `arch/x86/kernel/fpu/regset.c` and `include/linux/seqlock.h`).
- Linux 7.4-rc7: kernel patch **6 → 4 files** (same two hunks).
- Remaining: `include/linux/types.h` (`u128`/`__int128`) and the
  `cpufeature.h` / `asm.h` / `nospec-branch.h` asm immediates that are
  `__always_inline` parameters. The latter needs deferred second-pass
  function emission; a prototype and the precise findings are in
  `toolchain/cproc/doc/inline.md`.

### Tests and verification

- Self-tests: **109 passed, 0 failed** (new `dead_branch_fold`,
  `inline_once`).
- cproc golden: **201/201**.
- 6.12.122: 681 cproc compiles, 0 fallback, 28 s, boot OK, `bzImage`
  1,299,456 bytes.
- 7.4-rc7: 0 fallback, 37 s, boot OK, `bzImage` 1,532,928 bytes,
  1,571 objtool + 11 modpost + 0 compiler warnings.
- musl, BusyBox, and full system boot remain green.
- `VERSION` and tool strings bumped to `0.3.3`.

## 0.3.2 — 2026-12-17

The replacement assembler learns the x86 SIMD instructions the kernel uses,
retiring the last `lib/crypto` workarounds and letting SHA-256/BLAKE2s run
their assembly implementations again.

### Assembler (`toolchain/binutils/as.c`)

- Added table-driven encodings for ~90 mnemonics: SSE2 packed integer
  (`padd*`, `psub*`, `pand(n)`, `por`, `pxor`, `punpck*`, `pcmpeq*`,
  `pcmpgt*`, `pavg*`, `pmullw`, `pmuludq`, `pminub`, `pmaxub`, `psadbw`,
  `movdqa`, `movdqu`), packed shifts, SSSE3/SSE4.1 (`pshufb`, `palignr`,
  `pshufd/hw/lw`), SHA (`sha256rnds2`, `sha256msg1/2`), BMI2 (`rorx`),
  `bswap`, AVX/AVX2 three-operand and `ymm` forms with GAS-compatible
  2-/3-byte VEX selection, and an EVEX subset (`vprord`, `vprold`,
  `vpternlogd`, `vpermi2d`).
- Fixed `.octa a, b` emitting only its first value (corrupted AVX2
  shuffle masks and produced wrong SHA-256 digests), and added GAS
  operator precedence/parenthesised displacements (`K256+32*4(%rip)`,
  `(\i-32)*4(%rax)`).
- Kernel SHA-256/BLAKE2s objects now assemble byte-identically to GNU as
  (instruction streams and `.rodata`), apart from alignment NOP fill and
  branch-size policy.

### Patch reduction

- Linux 7.4-rc7: kernel compatibility patch **9 → 6 files** (the
  `lib/crypto/{sha256.c,Makefile,blake2s.c}` fallbacks are gone).
- Linux 6.12.122: remains 6 files.
- Remaining: `u128`/`__int128`, parameter asm immediates needing
  inlining/constant propagation, `_static_cpu_has`/alternative runtime
  fallbacks, `get_user`/`put_user` asm-goto forms.

### Tests and verification

- Self-tests: **107 passed, 0 failed** (was 103). New assembler tests pin
  GNU-as byte encodings, execute SIMD instructions against C references,
  and verify kernel SHA-256/BLAKE2s digests.
- cproc golden suite: **201/201**.
- Both kernels build/boot (`CPROC_BOOT: RESULT OK`); 7.4-rc7 has 1,644
  objtool warnings, 11 modpost warnings, 0 compiler warnings; `AS=45`
  (the five SIMD objects now build). musl, BusyBox, and full system boot
  remain green, including ad-hoc QEMU runs with Skylake/Cascadelake CPU
  models.
- `VERSION` and tool strings bumped to `0.3.2`.

## 0.3.1 — 2026-12-17

Compiler hardening: the kernel compatibility patches shrink from 8 to 6
files for Linux 6.12.122 and from 16 to 9 files for 7.4-rc7, while the
GCC-free system remains fully verified.

### Capabilities added to cproc/QBE/cpp

- **Inline-asm immediate operands:** `"i"` operands now fold
  constant-initialised auto locals (with mutation/address-taken checks and
  a deferred diagnostic when the object changes later). This retires the
  `bug.h` workarounds in both kernels.
- **Constant `const` objects in asm immediates:** file-/block-scope
  `const` objects with constant initialisers are folded by value instead
  of emitting a symbol address.
- **`__builtin_strlen("literal")`** is folded up to the first NUL; retires
  the 7.4 `moduleparam.h` hunk.
- **`_Pragma` operator** is evaluated and consumed (pragmas ignored);
  retires the 7.4 `unroll.h`/`compiler-gcc.h` hunks and removes the last
  BusyBox source patch. BusyBox is now built from unmodified sources.
- **Dead-argument elision:** direct calls to same-translation-unit
  functions whose parameter is never read pass 0, preserving the ABI and
  retiring the `vmlinux.lds.S` workarounds.
- **Kernel patch extraction:** the verifiers now apply
  `tools/patches/kernel-6.12-cproc.patch` and
  `tools/patches/kernel-7.4-cproc.patch`, with every hunk classified in
  `tools/patches/kernel-hunks-audit.md`.

### Patch reduction

| Kernel | Before | After |
|---|---|---|
| Linux 6.12.122 | 8 files / 12 hunks | 6 files / 9 hunks |
| Linux 7.4-rc7 | 16 files / 24 hunks | 9 files / 12 hunks |

Remaining hunks are `u128`/`__int128`, asm immediates that are function
parameters requiring inlining/constant propagation, and x86 SIMD crypto
assembly the replacement `as` does not support. `__int128` is not faked:
a frontend-only type would be dead code without arithmetic/ABI support;
the smallest viable design is documented in `toolchain/cproc/doc/int128.md`.

### Tests

- Self-tests: **103 passed, 0 failed** (was 96).
- cproc golden suite: **201/201 passed** (was 196).
- New tests: `pragma_operator`, `builtin_strlen`, `asm_imm_const`,
  `asm_imm_modified` (negative), `empty_inner_init`, `local_align64`,
  `dead_argument`, plus five new cproc golden cases.

### Verification

- Linux 6.12.122: 681 cproc ok, 0 gcc fallback, 28–29 s, boot OK.
- Linux 7.4-rc7: 683 CC + 18 HOSTCC, 0 gcc fallback, boot OK, warning
  lines 1,656 (1,645 objtool, 11 modpost, 0 compiler).
- musl, BusyBox (61 applets), and full system boot: OK.
- `VERSION` and tool version strings bumped to `0.3.1`.

## 0.3.0 — 2026-12-17

The first release that boots a complete GCC-free Linux system: a Linux
7.4-rc7 or 6.12.122 kernel, a cproc-built static musl, and a cproc-built
static BusyBox, running together in QEMU.

### Kernel support

- Linux 7.4-rc7 builds and boots with cproc/QBE: 683 `CC` + 18 `HOSTCC`
  invocations, 0 gcc fallback, `bzImage` 1,520,640 bytes, QEMU
  `CPROC_BOOT: RESULT OK`. It needs a 16-file kernel compatibility patch
  and produces 1,644 non-fatal `objtool` warnings plus 11 modpost
  warnings.
- Linux 6.12.122 LTS remains verified end-to-end: 681 cproc-compiled
  files (630 target + 51 host-tool), 0 fallbacks, `bzImage` 1,246,208
  bytes, QEMU boot OK.
- Added `tools/verify-kernel-7.4.sh`; both verifier scripts now use the
  shared toolchain, download and hash-check the kernel tarball, apply the
  compatibility patch, build, boot, and assert the result.

### Toolchain fixes folded in

- cproc: empty inner initializer `{ {} }` for incomplete arrays,
  over-aligned (>16) stack locals, `_Pragma` and MS anonymous tagged-struct
  fallbacks, `__cproc__`/kernel constructs found by 6.12/7.4.
- QBE: `foldscale` stale temporary definitions, over-aligned codegen,
  no-check `get_user`/`put_user` asm-goto lowering with `__ex_table`
  fixups, string literals emitted into non-mergeable `.rodata` (GNU ld
  merged embedded-NUL option strings).
- cpp: token-boundary preservation, macro-argument rescan/hide-set fixes
  for BusyBox struct-via-macro and `##` idioms, with a corrected
  object-like-only fallback that preserves nested macro expansion in the
  kernel.
- binutils: duplicate archive-member basenames (`ar`), integer suffixes in
  assembly immediates, long-branch layout, `cmov` condition aliases, x87
  segment prefixes (`as`/`ld`/`objcopy`).
- Upstream golden suites remain green: cproc 196/196, QBE all fine,
  self-tests 96/96.

### Userland and system

- `tools/build-musl.sh` + `tools/musl-cc`: static musl 1.2.5 built with
  cproc/QBE/replacement `as`; 1,280 objects, `libc.a`, crt files, 218
  headers. Patches cover 8-byte `long double`, one aggregate `va_arg`
  case, and x86_64 math/complex exclusions. GCC is used only to bootstrap
  the local patched build tools.
- `tools/build-busybox.sh` + `tools/busybox-cproc.config`: static BusyBox
  1.37.0 with 61 applets (433,088-byte ELF), built against the
  cproc-built musl with no GCC/Clang compiling BusyBox C.
- `tools/build-system.sh` + `tools/verify-system.sh`: bootable initramfs
  (458,240 bytes) with a BusyBox `/init`, applet self-checks, interactive
  `cproc.mode=interactive` shell, and a cproc-built `cproc-exit` helper
  for deterministic QEMU shutdown.
- Verified system boot on both Linux 7.4-rc7 and 6.12.122:
  `CPROC_SYSTEM: RESULT OK`.

### Documentation

- Recreated `docs/`, `assets/`, and release notes; README rewritten around
  the GCC-free system result, with honest caveats for remaining kernel
  patches, objtool warnings, language gaps, and bootstrap requirements.

### Version

- `VERSION` and all tool version strings bumped to `0.3.0`.

## 0.2.0 — 2026-12-17

First documented release of the Cproc-Linux 0.2.0 baseline in this
repository.

### Toolchain and components

- Forked and integrated cproc (upstream commit
  `d1c53ddf56571573a7025324c8dd5c6d547a4d1f`, ISC) with 22 modified
  upstream source/header files plus Makefile changes and new
  `asstdin.c`, `config.h`, `x86asm.h`, and `PORT-NOTES.md`. The fork adds
  volatile IL emission, GNU/C23 extensions (statement expressions,
  `__label__` labels, `__auto_type`, cleanup attributes, packed/FAM/
  transparent-union handling, overflow builtins), inline asm lowering,
  kernel-oriented code generation and QBE IL extensions, and Cproc-Linux
  guest-compatibility patches.
- Forked and integrated QBE (upstream tag `v1.3`, commit
  `c0818978acec60ebb6167fade60fb7012cbf20ca`, MIT) with the Cproc-Linux patch
  set and later Cproc-Linux changes: `inline.c` optimization passes
  (small-function inliner, pre-SSA loop rotation, SSA peepholes,
  global-address materialization, local list scheduling), kernel-mode
  codegen controls (`QBE_CMODEL_KERNEL`, `QBE_NO_ENDBR`, `QBE_CODE16`,
  `QBE_REGPARM3`), volatile IL support, raw asm/BUG metadata/alias/weak/
  hidden/used/section emission, fixed-register markers, tailcalls, rotate
  folding, i386 backend, and added tests. The tree builds 37 compiled
  sources.
- Added the standalone Cproc-Linux lineage `cpp` (`toolchain/cpp/`) with its
  own command-line driver, dependency generation (`-M`/`-MM`/`-MD`/
  `-MMD`, `-MF`/`-MT`/`-MQ`/`-MP`/`-MG`, `-dM`), host/multiarch include
  search, and preprocessing fixes (including multi-line function-like
  macro invocations and `#include_next`).
- Added C x86_64/ELF replacement binutils in `toolchain/binutils/`:
  `as` (Cproc-Linux lineage dual-architecture AT&T x86/x86-64 ELF assembler),
  `ld` (minimal GNU-compatible ELF linker for kernel static/relocatable
  links), `ar`, `nm`, `objcopy`, and `readelf`, with minimal headers in
  `toolchain/binutils/inc/`. Version output reports GNU Binutils 2.44 for
  Linux Kconfig/Kbuild compatibility.
- Replaced the old Python wrapper with the C driver `tools/cc-cproc.c`
  (`tools/cc-cproc`), which embeds host include/lib paths at build time
  and handles GCC-dialect Kbuild flags, `-mcmodel=kernel`, `-m16`/`-m32`/
  `-m64`, `.S`/`.s` preprocessing and assembly, dependency files,
  fail-closed rejection of unsupported flags, and compiler probes without
  invoking host GCC. Optional `CPROC_FALLBACK=1` records `cproc`/
  `gcc-fallback` rows to a TSV file.
- Added build, kernel, and boot scripts: `tools/build-toolchain.sh`
  (optional PGO via `CPROC_PGO_DIR`), `tools/build-binutils.sh`,
  `tools/build-kernel.sh`, `tools/mk-initramfs.sh`, `tools/boot-qemu.sh`,
  and `tools/boot/{init,hello}.c`.
- Added captured x86_64 Linux 6.12.122 kernel configurations:
  `configs/boot-cproc.config`, `configs/cproc-tiny.config`, and
  `configs/boot-tiny.config` (GCC reference).
- Added the Cproc-Linux self-test suite (`tests/self-test.sh` plus test
  sources) covering compiler/driver regressions, inline asm, kernel
  codegen, dependency files, no-GCC assembly/preprocessing, fallback
  recording, and host-tool compile/link.

### Documentation and branding

- Added `docs/architecture.md`, `docs/building.md`, `docs/testing.md`,
  `docs/status.md`, `docs/branding.md`, and `docs/attribution.md`.
- Added `assets/wordmark.svg` and `assets/mark.svg`.
- Updated `README.md` to fix the wording around host bootstrapping and
  the directory layout, and linked all documentation.
- Updated the stale `assets/logo.svg` reference in
  `THIRD_PARTY_NOTICES.md` to `assets/mark.svg`.

### Verification at release

- Self-tests: `tests/self-test.sh` — **96 passed, 0 failed**
  (re-verified on 2026-12-17).
- Upstream cproc golden `runtests` — **196/196 passed** (re-verified on
  2026-12-17).
- QBE `tools/test.sh all` on native amd64 — **All is fine!** (re-verified
  on 2026-12-17).
- Reported GCC-free Linux 6.12.122 kernel build with
  `configs/boot-cproc.config` and failing fake `gcc`/`cc`/`g++`/`clang`
  wrappers — **681 cproc ok (630 target C + 51 host-tool C), 0
  gcc-fallback, 0 cproc errors** (as reported for 0.2.0; not re-run in
  the 2026-12-17 documentation pass).
- Reported QEMU smoke boot — **QEMU rc 33**, serial log
  **`CPROC_BOOT: RESULT OK`** (as reported for 0.2.0; not re-run in the
  2026-12-17 documentation pass).

### Known limitations

- Bootstrapping the host toolchain, replacement binutils, and initramfs
  still requires a host C compiler.
- Replacement `ld` is scoped to kernel static/relocatable links;
  host-tool final dynamic links use host GNU `ld`.
- Replacement `as`/`ld` kernel builds produce non-fatal `objtool`
  warnings and a larger `vmlinux`.
- SMP, kernel modules, and non-x86_64 architectures are not validated.
- No Linux kernel source tree is bundled; configurations target Linux
  6.12.122.
- cproc rejects `_Atomic`, `_Complex`, and `long double` in code
  generation and is not a general drop-in GCC replacement.
- GCC fallback is opt-in (`CPROC_FALLBACK=1`) and disabled by default;
  toolchain identity strings emulate GCC 5.1/Binutils 2.44 for Kbuild.

See [docs/status.md](docs/status.md) for the full scope and caveats.
