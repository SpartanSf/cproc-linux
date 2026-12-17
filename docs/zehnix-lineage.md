# Zehnix lineage: provenance and license status

**Status as of 2026-12-17: unresolved.** This page records what is and is
not known about the files in this repository that originate from the
**Zehnix** project lineage. It is a factual provenance note, not legal
advice.

## What is known

The following parts of Cproc-Linux identify themselves as Zehnix-lineage
work in their source comments and port notes:

- `toolchain/cpp/` — the standalone preprocessor (`cpp.c`, `cpp.h`,
  `cpp_main.c`), headed "Zehnix C Preprocessor";
- `toolchain/binutils/` — the replacement `as`, `ld`, `ar`, `nm`,
  `objcopy`, and `readelf` (`as.c` is headed "Zehnix dual-architecture
  AT&T x86 / x86-64 ELF assembler"; `ld.c` and others refer to Zehnix
  behaviour);
- `toolchain/binutils/inc/` and `toolchain/inc/` — the minimal/Zehnix
  headers (`zehnix.h`, freestanding `limits.h`, `stdarg.h`, `stdbool.h`,
  `stddef.h`, `stdint.h`);
- Zehnix additions described in `toolchain/cproc/ZEHNIX-PORT.md` and
  `toolchain/qbe/ZEHNIX-PORT.md` (the original port patches, guest-build
  compatibility, the i386 backend, `asstdin.c`, hand-written `config.h`
  files, and related design decisions).

## What is not recorded

In the Zehnix snapshot vendored into this tree:

- there is **no top-level license file** for the Zehnix project;
- the Zehnix-originated files carry **no SPDX identifier**, no copyright
  line, and no license grant in their headers;
- the snapshot's **author, repository URL, and commit/date were not
  recorded** when it was vendored. The cproc/QBE port notes preserve the
  upstream cproc/QBE provenance and the patch lineage, but not equivalent
  metadata for Zehnix itself.

Cproc-Linux therefore **does not assert a license** for Zehnix-originated
files beyond whatever terms their authors intended, and does not relicense
them under the ISC terms used for original Cproc-Linux additions.

## Practical consequences

- The ISC grant in `LICENSE` applies to original Cproc-Linux additions and
  project tooling, not to Zehnix-originated files.
- Do not redistribute a Zehnix-originated file on its own on the assumption
  that this repository's ISC notice covers it.
- Redistributing the combined repository preserves this notice and the
  upstream cproc/QBE license files; anyone needing clearer terms for the
  Zehnix-lineage files should obtain them from the Zehnix authors.
- If explicit terms are later established, add SPDX identifiers and
  copyright lines to the affected files (in coordination with their
  owners) and update this page, `LICENSE`, `THIRD_PARTY_NOTICES.md`, and
  `docs/attribution.md`.

## Relation to other components

Upstream cproc and QBE are separately licensed (ISC and MIT respectively)
and their license files are preserved unchanged in
`toolchain/cproc/LICENSE` and `toolchain/qbe/LICENSE`. musl (MIT) and
BusyBox (GPL-2.0) are downloaded separately by the build scripts, not
bundled, and are not relicensed by this project.

See [attribution.md](attribution.md) for the complete provenance summary.
