# Folded toolchain patches (provenance only)

These patches were folded verbatim (with overlaps merged) into the shared
toolchain sources under `toolchain/{cpp,cproc,qbe,binutils}` so that every
consumer (`tools/build-toolchain.sh`, `tools/build-binutils.sh`,
`tools/build-musl.sh`, `tools/verify-kernel*.sh`) uses one shared binary set.
They are kept here only for provenance and are **not applied by any script**.

| Archived file | Folded into |
|---|---|
| `cpp-token-boundary.patch` | `toolchain/cpp/cpp.c` (macro-expansion token boundary spacing; merged with the `##` paste fix from the 7.4 patch) |
| `cproc-musl.patch` | `toolchain/cproc/{cc.h,decl.c,type.c,qbe.c}` (musl prototype compatibility, extern weak/hidden asm, VLA alloc ordering; long double=double is now opt-in via the shared driver's `CPROC_MUSL_PREFIX` musl mode so the default still rejects long double at codegen) |
| `binutils-ar-duplicate-members.patch` | `toolchain/binutils/ar.c` (keep same-basename members from different source directories) |
| `toolchain-7.4-cproc.patch` | `toolchain/{cpp,cproc,qbe,binutils}` (Linux 7.4 toolchain fixes: `__builtin_strcmp` folding, tagged anonymous struct members, empty inner initializers, over-aligned stack locals, asm flag outputs `=@cc`, QBE isel foldscale stale tmp def, QBE object `.size`, no-check uaccess lowering for kernel cmodel, binutils as/ld/objcopy extensions; the original patch was developed under `build/linux74-work/patches/toolchain-7.4-cproc.patch`) |

`tools/patches/musl-cproc.patch` remains an active input to
`tools/build-musl.sh` (musl source compatibility patch, not a toolchain patch).

A few integration adjustments were made beyond a literal apply:
- `cproc` `noproto` compatibility is enabled only in pre-C23 mode (`-std=c99/11/17`, as musl's `-std=c99` build uses), preserving the default C23 `void()` behavior.
- Long double is `double` only when the shared driver runs in musl mode
  (`CPROC_MUSL_PREFIX`, which sets `CPROC_LONG_DOUBLE_64`); default cproc still
  rejects long double at codegen (self-test fallback expectation).
- QBE's no-check get_user/put_user inline lowering is selected for kernel
  builds (`QBE_CMODEL_KERNEL`, set by `cc-cproc` for `-mcmodel=kernel`);
  other builds keep the historical `__*_user_nocheck_*` helper ABI exercised by
  the self-tests, while Linux 7.4 kernel links use the inline path because
  7.4 removed those helpers.
- Replacement `as` handles `lock ; cmpxchg` (prefix before a semicolon-separated
  statement) and dynamically sized source lines (musl `iconv.c` emits a 13 KB
  line), fixes exposed by building musl with the shared replacement binutils.

## BusyBox toolchain fixes (added after initial fold)

| Archived file | Folded into |
|---|---|
| `busybox-cpp-rescan.patch` | `toolchain/cpp/cpp.c` (do not pre-expand macro arguments before substitution/rescan; preserve `m->expanding` across `append_expansion`; reconciled with the token-boundary and `##` paste fixes) |
| `busybox-cproc-rodata.patch` | `toolchain/cproc/qbe.c` (string literals emitted into non-mergeable `.rodata` instead of `.rodata.str1.1` so GNU ld preserves bytes after embedded NULs) |

BusyBox now builds from unmodified sources: `_Pragma` support in
`toolchain/cpp` retired the former `busybox-cproc.patch`. The kernel
compatibility patches live alongside this directory in
`tools/patches/kernel-*.patch`, with a hunk-by-hunk audit in
`tools/patches/kernel-hunks-audit.md`.
