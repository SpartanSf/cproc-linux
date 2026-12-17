# QBE vendored into Cproc-Linux — port notes

> **Cproc-Linux 0.2.0 note.** This tree is maintained as part of
> **Cproc-Linux** (machine name `cproc-linux`, version `0.2.0`); the compiler
> wrapper reports `cproc-linux 0.2.0 (x86_64-linux-gnu) [cproc + QBE]`. The
> original Cproc-Linux port notes below are preserved for attribution and lineage
> context. See `docs/branding.md`, `docs/attribution.md`, and
> `docs/architecture.md`.

This tree is a vendored copy of QBE with Cproc-Linux patches and later Cproc-Linux
fork additions. It is not a git checkout; do not expect upstream history here.

> **Fork overview.** The original port notes below are retained as lineage
> context. This tree is substantially extended by Cproc-Linux: 28 upstream
> files are modified plus new `inline.c` (inliner, presimpl, loop rotation,
> peephole, splitaddr, scheduler), `x86asm.h` (shared with cproc native
> inline-asm lowering), `config.h` (`#define Deftgt T_amd64_sysv`),
> `i386/{all.h,abi.c,isel.c,emit.c,targ.c}`, and tests
> `test/volatile.ssa`/`test/i3861.ssa`. That gives 37 compiled sources
> (`make -s src | wc -w`), not 36. New runtime controls are
> `QBE_CMODEL_KERNEL`, `QBE_NO_ENDBR`, `QBE_CODE16` and `QBE_REGPARM3`
> environment variables; new IL features include volatile loads/stores,
> rawasm/Obug/alias/weak/hidden/used/section emission, fixed-register markers,
> tailcalls, rotate folding and kernel-mode stack/frame handling. The layout is
> not upstream-verbatim, and `config.h` is present.

## Provenance

* Upstream: https://c9x.me/git/qbe.git (QBE — "a compiler
  backend", http://c9x.me/compile/)
* Vendored from: https://github.com/omenos/mirror-qbe.git, a
  faithful mirror of the official repository.
* Exact vendored commit: `c0818978acec60ebb6167fade60fb7012cbf20ca`
  (tag `v1.3`, 2026-05-12, "reduce memory footprint of strings").
  The mirror `master` HEAD observed later was
  `180d2eb4157b706dc480bce50ff6d03a65ec334b`; the four upstream
  commits after v1.3 (`fa19d3c`, `80d745c`, `e786f06`, `180d2eb`)
  were not merged into this tree at vendoring time.
* Vendoring date: 2026-12-09
* Layout: upstream layout originally preserved; current fork adds the
  files listed in the status note above.  LICENSE included unchanged.
  No build artifacts imported (no `.git/`, no objects, no binary);
  `config.h` is a checked-in QBE target selection default, not a
  generated host artifact.

This tree carries the original Cproc-Linux patches on top of v1.3:

1. `volatile` load/store support in the IL (details below).
2. A new `i386` backend (`-t i386`, directory `i386/`).
3. Guest-build compatibility for Cproc-Linux libc (`_USERLAND`
   guards in `all.h`/`main.c`/`parse.c`, and -Werror nits).
4. Two generic fixes required by (1):
   `emiti()` now copies whole `Ins` values, and `rega.c`
   never drops a volatile instruction as dead.

Later fork additions are not documented as Cproc-Linux patches here; see
`docs/attribution.md` and `docs/architecture.md` for the current fork scope,
along with `docs/status.md` for release limitations.

## Volatile loads/stores (fixed IL syntax)

Syntax (agreed with the cproc port; implement exactly this):

```
%a =w loadsw volatile %b
%a =l load volatile %b
storew volatile %a, %b
```

i.e. the opcode followed by the keyword `volatile`, for any
load/store opcode including the `loadw`/`loadl`/`loads`/`loadd`
aliases.  The printer reproduces it.  Semantics: volatile
loads are never CSE'd, eliminated, duplicated or speculated;
volatile stores are never eliminated or reordered relative to
other volatile accesses.  Backends emit the plain
load/store instruction (no special encoding) — volatile is an
optimizer-level property only.

### Implementation

* `all.h`: `Ins` gains a trailing `uint vol:1` bitfield
  (after `arg[2]`, so positional initializers elsewhere are
  unaffected; those were converted to designated initializers
  to silence `-Wmissing-field-initializers` under Cproc-Linux
  `-Werror`).
* `parse.c`: new `Tvolatile` token (string-matched in `lex()`
  rather than through the perfect-hash table), consumed
  immediately after any load/store opcode in `parseline()`
  and stored into `Ins.vol`.  `printfn()` prints ` volatile`
  after the opcode name for load/store ins.
* Pass audit — every pass that can eliminate, forward,
  duplicate or move memory accesses was audited:

  | Site | Treatment |
  |---|---|
  | `gvn.c` `dedupins` | volatile skipped (loads/stores already pinned; explicit `i->vol` guard), never enters GVN table |
  | `copy.c` `copyref` | returns `R` for volatile (defense in depth) |
  | `fold.c` `foldref` | returns `R` for volatile |
  | `gcm.c` `canelim` | volatile load is not eliminable (GCM is QBE's DCE); loads/stores are already `pinned`, so volatile accesses are never moved/speculated by GCM or if-conversion (`ifopt.c` checks `pinned`) |
  | `load.c` `loadopt` | volatile loads are not optimized/forwarded; a volatile access encountered while scanning backwards for a forwardable value is a barrier (`goto Load`) |
  | `mem.c` `promote` | a slot touched by any volatile access is never promoted to a register |
  | `mem.c` `coalesce` | volatile stores keep their slot live (never dead-store-killed); empty-slot kill traversal also guards volatile ins |
  | `alias.c`, `ssa.c`, `live.c`, `spill.c` | volatile accesses are ordinary load/store ins for alias/liveness/spilling purposes; no change needed |
  | `amd64/isel.c` `sel()` | the unused-result drop is skipped for volatile ins |
  | `rega.c` `doblk` | a volatile ins whose result temp was never allocated gets a register instead of being dropped as dead |
  | `util.c` `emiti()` | whole-struct copy (was field rebuild via `emit()`, which dropped `vol`) |

  Backends (amd64/arm64/rv64/i386) emit the plain mov for
  volatile accesses; comments mark the load/store emit sites.

* Tests: `test/volatile.ssa` (upstream harness format),
  plus host checks in PORT-NOTES test notes below: an unused
  volatile load and a volatile store sequence survive into
  the emitted asm on both amd64 and i386 (verified by
  inspecting `-t amd64_sysv` / `-t i386` output), and the
  observable aliasing sequence behaves correctly at runtime.

Note: upstream QBE has no `-O` flag; the full optimization
pipeline always runs, so "survives -O2" here means survives
the default pipeline above.

## i386 backend (`-t i386`)

Architecture: 32-bit x86, AT&T syntax, cdecl.  Mirrors the
amd64 backend's structure (targ/abi-isel/emit split) but is
written against the simpler rv64 shape where possible.

### Registers and frame

* Allocatable GPRs: `%eax %ecx %edx` (caller-save),
  `%ebx %esi %edi` (callee-save).  `%ebp` frame pointer and
  `%esp` are globally live (`rglob`), never allocated.
* Always a frame-pointer frame:

  ```
  %ebp+8+4k   incoming stack arguments (SLOT(-1-k))
  %ebp+4      return address
  %ebp+0      saved %ebp
  %ebp-4..    locals + spill slots, then saved callee-save regs
  ```

* Slot units are 4 bytes everywhere (QBE's `NAlign == 3`
  convention): a negative SLOT index `s` is at
  `8 + 4*(-s-1)` above `%ebp`; a non-negative slot `s` is at
  `-4*(fn->slot - s)` below `%ebp` (same formula as the
  other backends with a frame pointer).

### Calling convention (cdecl, all-stack)

Matches the Cproc-Linux pcc i386 userland convention (prototype-
width stack slots, caller cleans):

* **All** arguments go on the stack, left to right; the
  caller allocates the outgoing area, stores args, calls,
  then releases it (`add %esp, N`).  No register arguments
  (`i386_argregs()` is empty; ` live.c`/spill only need the
  result-register encoding).
* Slot sizes: `w` (and sub-word, post-`elimsb`) = 4 bytes,
  `l` = 8 bytes (low half at the lower address).  This is
  the documented v1 rule: **l args/results are 8-byte slots
  / `%eax:%edx` pairs**, everything else 4 bytes.
* Results: `w` in `%eax`, `l` in `%eax` (lo) : `%edx` (hi).
  abi.c emits one `Ocopy Kl` per half to `%eax`/`%edx`;
  isel.c expands each to the corresponding word copy.
* Variadic *calls* work (all stack anyway).  Variadic
  *callees*: `vastart` stores a pointer to the first unnamed
  stack argument into `*ap`; `vaarg` loads and advances by
  4 (w) or 8 (l).  The va_list layout is QBE-internal
  (a bare pointer), consumed by the same front end that
  emits `vastart`/`vaarg`.
* Aggregates by value and `env` args: `i386/abi.c` contains some
  aggregate/sret handling, but aggregate and `env` paths are not fully
  covered by tests; treat them as experimental rather than a complete
  guarantee.  (The original v1 documentation claimed they were loudly
  unsupported.)

Interlock note for the front end: upstream QBE's type checker
requires load/store *address* operands to be `l`-class
temps (`Km == Kl`), including on i386.  So IL pointers are
`l` values (8-byte slots, hi half zero for real 32-bit
pointers); a `w` pointer needs an `extuw` to `l` before use
as an address.  At C-ABI boundaries where the callee expects
a 4-byte pointer (e.g. libc `printf`), pass the pointer as
`w` (a `copy` from the `l` temp) so the stack layout matches
the C callee; our host test `printf(w %sf, w 42, w %sf,
l 9000000000, ...)` -> `call printf@plt` demonstrates this
pattern.  `l` pointer *parameters* of QBE-defined functions
likewise occupy 8-byte slots (two words pushed by the
caller), not 4.

### `w` (32-bit int): fully supported

Arithmetic, logic, mul/div/rem (via `%edx:%eax` sequences
in isel, mirroring amd64's constraints), shifts (immediate
or `%cl`), comparisons (Oxcmp+Oflag -> `cmpl`/`setcc`),
loads/stores of all widths, calls (direct `call sym` /
`call sym@plt` for `extern`, indirect `call *reg/mem`),
stack allocation (fast locals + dynamic `salloc`),
data/string directives shared with the other ELF backends
(`elf_emitfin`, `.type/.size`).

### `l` (64-bit): stack-slot pair representation

Every `Kl` temporary is represented by a pair of `Kw`
temporaries (lo, hi) pre-allocated in isel for every `Kl`
temp in the function; `Kl` phis become pairs of `Kw` phis.
The generic spiller then keeps each half in a register or
a 4-byte stack slot as it sees fit — i.e. Kl values live
in register pairs or stack-slot pairs, always materialized
as two 32-bit halves, and are assembled/disassembled
through the `%eax`/`%edx` scratch pair at ABI boundaries.
No `Kl` instruction ever reaches emit.c.

Inline sequences are implemented for: `add sub and or xor`,
`neg`, `shl/shr/sar` **by immediate**, `div rem udiv urem`
(see below), all integer comparisons (hi-word compare with
unsigned lo-word tie-break), `load/store` (two word
accesses at `addr`/`addr+4`), `copy`, `exts*`, `addr`,
`alloc`, `swap`.  Loudly rejected in v1: `mul` on `l`,
shifts by register on `l`, int cast to `l`.

`div`/`rem` on `l` call backend-emitted unsigned helpers
`.Lqbe_udivdi3` / `.Lqbe_umoddi3` (cdecl, four stack words
in, `%eax:%edx` out; bitwise shift-subtract, zero divisor
yields 0).  Signed forms do abs-value fixups around the
unsigned helper in w-code.  These helpers are emitted by
this backend itself — **never** libc libcalls.  (Cproc-Linux
libc has no `__udivdi3` family; verified in `usr/lib/libc`.)
The helpers are printed once by `i386_emitfin()` when any
`l` div/rem was selected (`i386_usediv`).

### `s`/`d` (float): loudly unsupported in v1

Any float instruction/parameter/local with float class dies
with `i386 backend: float unsupported yet`.  Nothing is
silently miscompiled.

### Addressing

Absolute (`movl $sym, %reg`, `movl sym, mem`), and
base+index*scale+disp for load/store addresses: isel
matches add/mul-by-const(1/2/4/8)/shl-by-const chains over
the original (post-ABI) defs into a memory operand
`disp(base, index, scale)`; no RIP-relative forms exist on
i386.  Slot-base addresses fold `%ebp+disp` correctly.

## Guest-build compatibility (`_USERLAND`)

Cproc-Linux libc gaps found by compiling the QBE sources (now 37 with
`inline.c`) with the exact Makefile `USER_CFLAGS` for x86_64 and i386
(both now compile warning-free; see below).  Guarded fixes,
all inside this tree and inert on host builds:

* No `<assert.h>` / `__assert_fail` in Cproc-Linux libc:
  `all.h` defines `assert(x)` away under `_USERLAND`
  (assertions compiled out in the guest build).
* No `<inttypes.h>`: `all.h` supplies `PRIi64/PRId64/PRIu64/
  PRId32` under `_USERLAND` (`ld`/`lu` on LP64, `lld`/`llu`
  otherwise).
* No `<getopt.h>` (libc has `getopt.c`): `main.c` declares
  `getopt/optarg/optind` itself under `_USERLAND`.
* No `fscanf`/`strtod`: `parse.c` lexes float constants
  with a small hand scanner (`scanflt`, `_USERLAND` only).
  It is a plain decimal accumulation — exact for typical
  short literals, not correctly rounded for very long ones.
  (i386 float codegen is rejected anyway; this only matters
  for amd64-target output produced by a guest qbe.)
* `-Werror` nits fixed in-tree (these are upstream v1.3
  warnings under Cproc-Linux flags): K&R-style `()` definitions
  in `parse.c`/`rega.c` -> `(void)`; strict-aliasing cast
  in `emit.c`; maybe-uninitialized diagnostics in `gcm.c`
  and `rv64/isel.c`; assert-only variables/parameters in
  `gcm.c`/`gvn.c`/`rega.c` annotated `(void)`.

Link check against the built Cproc-Linux libc (`crt0.o` +
`libc.a`, `usr/user.ld`, `-nostdlib`):

* x86_64 `qbe.elf`: **links clean**.
* i386 `qbe.elf`: links except for four undefined symbols
  emitted by the *host* compiler for 64-bit constant/variable
  division inside QBE itself (`fold.c`, and `arm64/abi.c`
  typclass): `__udivdi3`, `__umoddi3`, `__moddi3`,
  `__divdi3`.  Cproc-Linux i386 libc has no libgcc helpers.
  The parent integration must supply these four helpers in
  libc (or accept x86_64-only guest qbe.elf).  This is a
  property of building QBE *for* i386, unrelated to the
  i386 *backend* above (which emits its own helpers).

## Verification performed (host)

* Host build: `make` in this directory (gcc, both
  `-t amd64_sysv` and `-t i386` in one binary) — clean,
  including `-Wall -Wextra -Wpedantic`.
* Upstream suite: `make check` (tools/test.sh all, native
  amd64) — **All is fine**, including the new
  `test/volatile.ssa` and `test/i3861.ssa`.  Note that `i3861.ssa`
  runs through the default amd64 target in this harness; it does not
  exercise the i386 backend unless invoked with `-t i386` / a
  dedicated check-i386 target.
* i386 execution tests (host GNU as `-m32` + gcc link):
  w arithmetic, 7-argument stack calls, loops/phis,
  array addressing `base+index*4`, l add/sub/shift/or,
  l udiv/urem (incl. 10^10/7 and divisor>dividend),
  signed l compare, volatile aliasing sequence, and an
  external variadic `printf@plt` call printing
  `hello 42 hello %d %s %lld\n 9000000000` — all pass.
* Volatile asm check: unused `loadsw volatile` + `load
  volatile` + `storew volatile` all present in emitted
  asm for `-t amd64_sysv` and `-t i386`.
* Cproc-Linux compile check: all 37 current sources with exact
  x86_64 and i386 `USER_CFLAGS` (see Guest-build above).

## Parent integration (Makefile wiring outline)

Following the existing toolchain rules in the top-level
Makefile (`TOOLCHAIN_PROGS`, `$(BUILD_DIR)/usr/toolchain/%.o`,
`$(BUILD_DIR)/usr/bin/<prog>.elf` linked with
`$(USER_LDFLAGS) $(LIBC_CRT0) <objs> $(LIBC_A) usr/user.ld`):

```make
TOOLCHAIN_PROGS := ld as pcc cc ar make qbe

QBE_COMM = main util parse abi cfg mem ssa alias load copy fold \
           gvn gcm simpl ifopt live spill rega emit
QBE_AMD64 = amd64/targ amd64/sysv amd64/isel amd64/emit amd64/winabi
QBE_ARM64 = arm64/targ arm64/abi arm64/isel arm64/emit
QBE_RV64  = rv64/targ rv64/abi rv64/isel rv64/emit
QBE_I386  = i386/targ i386/abi i386/isel i386/emit
QBE_OBJS := $(foreach o,$(QBE_COMM) $(QBE_AMD64) $(QBE_ARM64) \
             $(QBE_RV64) $(QBE_I386),$(BUILD_DIR)/usr/toolchain/qbe/$(o).o)

# config.h (upstream generates it from uname; do per-ARCH):
$(BUILD_DIR)/usr/toolchain/qbe/config.h:
	mkdir -p $(dir $@)
	# ARCH=x86_64: #define Deftgt T_amd64_sysv
	# ARCH=i386:   #define Deftgt T_i386
	# (riscv64 guest qbe is not wired; keep T_rv64 there)

$(BUILD_DIR)/usr/toolchain/qbe/%.o: usr/toolchain/qbe/%.c $(BUILD_DIR)/usr/toolchain/qbe/config.h
	mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -I$(BUILD_DIR)/usr/toolchain/qbe -c $< -o $@

$(BUILD_DIR)/usr/bin/qbe.elf: $(QBE_OBJS) $(LIBC_CRT0) $(LIBC_A) usr/user.ld
	$(LD) $(USER_LDFLAGS) $(LIBC_CRT0) $(QBE_OBJS) $(LIBC_A) usr/user.ld -o $@
```

Notes for the integrator:

* Adding `qbe` to `TOOLCHAIN_PROGS` automatically puts
  `/bin/qbe` in the rootfs (existing foreach) and adds it
  to `TOOLCHAIN_ELFS`.  `SRC_TC` currently wildcards only
  `usr/toolchain/*.c|h`; extend it if the qbe sources
  should ship in `/usr/src`.
* i386 guest link needs the four `__*di3` helpers in libc
  (above); x86_64 links today.
* `config.h` must be generated into the build directory
  (not the source tree) and found via `-I` before the
  source dir — `main.c` includes `"config.h"`.
* Default target per ARCH: x86_64 guest -> `amd64_sysv`,
  i386 guest -> `i386` (both selectable with `-t` at
  runtime regardless).
