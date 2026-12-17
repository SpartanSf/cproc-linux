# Attribution

Cproc-Linux preserves upstream attribution and license files in place.
This page summarizes the provenance and licenses of the combined project;
it does not replace any component's license text. See
[../LICENSE](../LICENSE) for the combined-project overview and
[../THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md) for the notices
file.

## Combined project and fork additions

Unless a file states otherwise, original additions made by this fork and
its project tooling are provided under the ISC License, the same
permissive terms as upstream cproc:

```text
Copyright © 2026 Cproc-Linux contributors

Permission to use, copy, modify, and/or distribute this software for any purpose
with or without fee is hereby granted, provided that the above copyright notice
and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH
REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND
FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT,
INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM
LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR
OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
PERFORMANCE OF THIS SOFTWARE.
```

Files originating from the Zehnix codebase lineage retain their Zehnix
attribution and carry no recorded license grant in this tree; Cproc-Linux
does not assert a replacement license for them and does not extend the ISC
notice above to them. See [zehnix-lineage.md](zehnix-lineage.md) for the
scope and the explicit unresolved status. Consult the Zehnix
authors/project for terms before redistributing those files independently.

## Upstream cproc

- **Project:** cproc — C compiler using QBE as a backend
- **Source:** <https://git.sr.ht/~mcf/cproc>
- **Pinned vendored commit:**
  `d1c53ddf56571573a7025324c8dd5c6d547a4d1f` ("qbe: Use extern for
  globals with external linkage", 2026-06-01)
- **Vendored:** 2026-12-09 in `toolchain/cproc/`
- **License:** ISC, Copyright © 2019-2026 Michael Forney, preserved
  unchanged in [../toolchain/cproc/LICENSE](../toolchain/cproc/LICENSE).
  That file also includes:
  - the MIT notice for musl-derived `tree.c` (based on musl's
    `src/search/tsearch.c` by Szabolcs Nagy; Copyright © 2005-2014
    Rich Felker, et al.);
  - the public-domain / Unlicense notice for `test/*`.

### Fork changes in this tree

The vendored tree is not pristine upstream; it is the Zehnix port plus
later Cproc-Linux modifications. Per
[../toolchain/cproc/ZEHNIX-PORT.md](../toolchain/cproc/ZEHNIX-PORT.md):

- 22 upstream cproc source/header files are modified (`attr.c`, `cc.h`,
  `decl.c`, `eval.c`, `expr.c`, `init.c`, `main.c`, `map.c`, `ops.h`,
  `pp.c`, `qbe.c`, `scan.c`, `scope.c`, `stmt.c`, `targ.c`, `token.c`,
  `tokens.h`, `tree.c`, `type.c`, `util.c`, `util.h`, `driver.c`), plus
  `Makefile` changes for the generated host configuration;
- new files include `asstdin.c` (Zehnix guest assembler-input wrapper,
  not used by the host `cc-cproc` driver path), `config.h` (hand-written
  Zehnix guest configuration), `x86asm.h` (shared with QBE inline-asm
  lowering), and `ZEHNIX-PORT.md`;
- upstream `test/` and `doc/` are preserved. The fork adds C/GNU/C23
  frontend support, inline asm lowering, volatile IL emission, and kernel
  codegen/QBE IL extensions.

## Upstream QBE

- **Project:** QBE — compiler backend
- **Source:** <https://c9x.me/git/qbe.git> (also verified through the
  faithful mirror <https://github.com/omenos/mirror-qbe.git>)
- **Vendored baseline:** tag `v1.3`, commit
  `c0818978acec60ebb6167fade60fb7012cbf20ca` (2026-05-12, "reduce memory
  footprint of strings")
- **Vendored:** 2026-12-09 in `toolchain/qbe/`
- **License:** MIT, Copyright © 2015-2026 Quentin Carbonneaux, preserved
  unchanged in [../toolchain/qbe/LICENSE](../toolchain/qbe/LICENSE).
  The upstream README states the LICENSE file applies to all files
  distributed in the QBE tree.

### Fork changes in this tree

Per [../toolchain/qbe/ZEHNIX-PORT.md](../toolchain/qbe/ZEHNIX-PORT.md):

- the original Zehnix patch set adds volatile IL loads/stores, an i386
  backend, guest-build `_USERLAND` compatibility, and supporting fixes;
- Cproc-Linux modifies 28 upstream files and adds `inline.c` (inliner,
  pre-SSA loop rotation, SSA peepholes, global-address materialization,
  local list scheduling), `x86asm.h` (shared with cproc), `config.h`
  (`#define Deftgt T_amd64_sysv`), the `i386/` backend files, and
  additional tests under `test/` (`volatile.ssa`, `i3861.ssa`, and fork
  regression tests such as the `fix_*.ssa` files). The tree builds 37
  compiled sources (`make -s src`);
- new runtime controls include `QBE_CMODEL_KERNEL`, `QBE_NO_ENDBR`,
  `QBE_CODE16`, and `QBE_REGPARM3`; new IL features cover volatile
  accesses, raw asm/Obug/alias/weak/hidden/used/section emission,
  fixed-register markers, barriers, tailcalls, rotate folding, and
  kernel-mode stack/frame handling.

## Zehnix lineage

The cproc/QBE patch sets, the standalone `cpp` (`toolchain/cpp/`), the
replacement binutils (`toolchain/binutils/`, including the Zehnix-lineage
`as`, `ld`, `ar` and accompanying minimal tools), the minimal headers in
`toolchain/binutils/inc/` and `toolchain/inc/`, and several tools, tests,
and architecture/design decisions originate from the **Zehnix** project
lineage. Attribution to Zehnix is preserved in:

- [../toolchain/cproc/ZEHNIX-PORT.md](../toolchain/cproc/ZEHNIX-PORT.md);
- [../toolchain/qbe/ZEHNIX-PORT.md](../toolchain/qbe/ZEHNIX-PORT.md);
- source comments marked `Zehnix patch` / `Zehnix lineage` (for example in
  `toolchain/cpp/cpp.c`, `toolchain/cpp/cpp_main.c`,
  `toolchain/binutils/as.c`, `toolchain/binutils/ld.c`, and headers under
  `toolchain/binutils/inc/`).

No separate top-level license file, SPDX identifier, or copyright/license
header was present in the referenced Zehnix snapshot, and its
author/URL/commit were not recorded at vendoring time. This fork retains
the Zehnix attribution, does not assert a replacement license for
Zehnix-originated files, and does not extend its ISC notice to them.
Consult the Zehnix project/authors for licensing terms before
redistributing those files independently. The scope, evidence, and the
steps that would resolve this status are recorded in
[zehnix-lineage.md](zehnix-lineage.md). This is a provenance statement, not
legal advice.

## musl libc

- **Project:** musl — C standard library
- **Version used:** 1.2.5 (downloaded separately, not bundled)
- **Source:** <https://musl.libc.org/releases/musl-1.2.5.tar.gz>, fetched by
  `tools/build-musl.sh` through `tools/fetch-verified.sh`; mirror fallback
  <https://sources.buildroot.net/musl/musl-1.2.5.tar.gz> (byte-identical)
- **SHA-256:**
  `a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4`
- **License:** MIT; Copyright © 2005-2020 Rich Felker, et al. See the
  `COPYRIGHT` file in the musl source tree.
- **Changes:** `tools/patches/musl-cproc.patch` adjusts `long double`
  macros, one `va_arg` aggregate case, and x86_64 math/complex selection
  for cproc. These patches are applied to a working copy under `build/`;
  the downloaded source is not relicensed.

## BusyBox

- **Project:** BusyBox
- **Version used:** 1.37.0 (downloaded separately, not bundled)
- **Source:** <https://busybox.net/downloads/busybox-1.37.0.tar.bz2>, fetched
  by `tools/build-busybox.sh`; mirror fallback
  <https://sources.buildroot.net/busybox/busybox-1.37.0.tar.bz2>
  (byte-identical)
- **SHA-256:**
  `3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4`
- **License:** GPL-2.0; see the `LICENSE` file in the BusyBox source tree.
- **Changes:** none as of 0.3.6; BusyBox builds from unmodified upstream
  sources after `_Pragma` support was added to cproc/cpp. The BusyBox
  binary is GPL-2.0; its source is the upstream 1.37.0 release.

## Linux kernel source and configuration files

Cproc-Linux does not bundle a Linux kernel source tree. Files under
`configs/` are Linux kernel configuration files intended for use with a
separately obtained Linux kernel source tree (captured against Linux
6.12.122). Linux is licensed separately under GPL-2.0-only; the kernel
source and any build outputs are not relicensed by Cproc-Linux. The
QEMU smoke-test sources in `tools/boot/` and the build/boot scripts are
project tooling, not kernel source.

## Brand assets and documentation

The Cproc-Linux name, `assets/wordmark.svg`, `assets/mark.svg`, and
original project documentation under `docs/` and `README.md` are part of
this fork and are covered by the project licensing overview in
[../LICENSE](../LICENSE) (ISC for original additions). Upstream cproc,
QBE, and Zehnix names and licenses remain the property of their respective
authors.

## Tooling not redistributed

The repository does not redistribute a host C compiler, Linux kernel
sources, QEMU, or built toolchain binaries; generated artifacts under
`build/` and `tools/cc-cproc` are ignored by Git. License terms for any
external tools used during building or testing (host GCC, QEMU, glibc,
and other system components) apply separately.
