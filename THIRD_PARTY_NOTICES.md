# Third-party notices and lineage

Cproc-Linux preserves upstream attribution and licenses in place. This notice
does not modify or replace any component license.

## Upstream cproc

- Project: cproc — C compiler using QBE as a backend
- Source: <https://git.sr.ht/~mcf/cproc>
- Pinned vendored commit: `d1c53ddf56571573a7025324c8dd5c6d547a4d1f`
  ("qbe: Use extern for globals with external linkage", 2026-06-01)
- License: ISC (Copyright © 2019-2026 Michael Forney), with the MIT notice
  for musl-derived `tree.c` and public-domain/test notices included in the
  same file: `toolchain/cproc/LICENSE` (kept unchanged)
- Fork provenance and port notes: `toolchain/cproc/ZEHNIX-PORT.md` and
  `docs/attribution.md`

## Upstream QBE

- Project: QBE — compiler backend
- Source: <https://c9x.me/git/qbe.git> (also verified via the faithful mirror
  <https://github.com/omenos/mirror-qbe.git>)
- Vendored baseline: tag `v1.3`, commit
  `c0818978acec60ebb6167fade60fb7012cbf20ca` (2026-05-12)
- License: MIT (Copyright © 2015-2026 Quentin Carbonneaux):
  `toolchain/qbe/LICENSE` (kept unchanged)
- Fork provenance and patch history: `toolchain/qbe/ZEHNIX-PORT.md`

## Zehnix lineage

The cproc/QBE patch sets, the standalone `cpp`, the replacement binutils
(`as`, `ld`, `ar`, and the accompanying minimal tooling), the minimal
headers, and several tools/tests and architecture/design decisions
originate from the **Zehnix** project lineage. Attribution to Zehnix is
preserved in:

- `toolchain/cproc/ZEHNIX-PORT.md`
- `toolchain/qbe/ZEHNIX-PORT.md`
- source comments marked `Zehnix patch` / `Zehnix lineage`
- `docs/attribution.md`, `docs/branding.md`, and
  `docs/zehnix-lineage.md`

**License status: unresolved.** No top-level license file, SPDX identifier,
or copyright/license header was present in the referenced Zehnix snapshot,
and its author/URL/commit were not recorded at vendoring time. This fork
retains the Zehnix attribution, does **not** assert a replacement license
for Zehnix-originated files, and does not extend the project's ISC terms to
them. Consult the Zehnix project/authors for terms before redistributing
those files independently. See `docs/zehnix-lineage.md` for the file scope
and the steps that would resolve the status. This notice is not legal
advice.

## musl libc

- Project: musl — C standard library
- Version: 1.2.5, downloaded separately by `tools/build-musl.sh` (not bundled)
- Source: <https://musl.libc.org/releases/musl-1.2.5.tar.gz>
  (mirror fallback: <https://sources.buildroot.net/musl/musl-1.2.5.tar.gz>,
  byte-identical)
- SHA-256: `a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4`
- License: MIT (Copyright © 2005-2020 Rich Felker, et al.); see the musl
  source tree's `COPYRIGHT` file
- Local compatibility patch: `tools/patches/musl-cproc.patch`

## BusyBox

- Project: BusyBox
- Version: 1.37.0, downloaded separately by `tools/build-busybox.sh` (not
  bundled)
- Source: <https://busybox.net/downloads/busybox-1.37.0.tar.bz2>
  (mirror fallback:
  <https://sources.buildroot.net/busybox/busybox-1.37.0.tar.bz2>,
  byte-identical)
- SHA-256: `3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4`
- License: GPL-2.0; see the BusyBox source tree's `LICENSE` file
- Local compatibility patch: none (built from unmodified 1.37.0 sources)

## Linux kernel source and configuration files

Cproc-Linux does not bundle a Linux kernel source tree. The files under
`configs/` are kernel configuration files intended for use with a separately
obtained Linux kernel source tree (Linux 6.12.122 by default). Linux is
licensed under GPL-2.0-only; the kernel source and build outputs are not
relicensed by Cproc-Linux.

## Brand assets and documentation

The Cproc-Linux name, `assets/mark.svg`, `assets/wordmark.svg`, and original
project docs are part of this fork and are covered by the project licensing
overview in `LICENSE` (ISC for original additions). Upstream cproc and QBE
names and licenses remain the property of their respective authors.
