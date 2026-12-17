# Branding

## Name

**Cproc-Linux** (one hyphenated word, capital `C` and `L`; lowercase
`-linux` in machine identifiers such as the version string
`cproc-linux 0.3.6 (x86_64-linux-gnu) [cproc + QBE]`).

- Use **Cproc-Linux** for the project and release name, documentation,
  and the wordmark.
- Use `cproc-linux` for command `--version` strings, package/machine names,
  and prose where an all-lowercase identifier is required.
- Use upstream names **cproc** and **QBE** when referring to the upstream
  projects, and capitalize them as shown (`cproc`, `QBE`).
- Do not expand the name to "C Procedure Linux" or hyphenate it further
  (`Cproc Linux`, `CProc-Linux`). The hyphen is part of the name.

## Tagline

> **A cproc + QBE toolchain for building Linux without GCC.**

Short form for constrained spaces:

> **Cproc + QBE for Linux.**

The README's descriptive subtitle expands the same idea: a C compiler and
Linux system toolchain fork built on cproc + QBE, with a standalone `cpp`,
custom x86_64/ELF binutils replacements, and GCC-free paths for Linux
7.4-rc7/6.12 (kernel), musl, and BusyBox.
The tagline should not claim full GCC replacement or self-hosting without
a host C compiler; see [status.md](status.md).

## Palette

| Name | Hex | Use |
|---|---|---|
| Ink | `#17212B` | Primary text, wordmark base, marks in light contexts. |
| Slate | `#3D4B5C` | Secondary text, captions, rules. |
| Teal | `#1F8A70` | Primary accent: the `-Linux` wordmark segment, compiler/pipeline highlights, links in brand material. |
| Amber | `#D98E04` | Secondary accent: small kernel/pipeline marker, status highlights. |
| Paper | `#F6F4EE` | Light page/background surfaces. |
| Mist | `#E6EEF1` | Subtle panels, code/background surfaces. |

Rules of thumb:

- Ink on Paper/Mist for primary content; Teal for emphasis and the Linux
  half of the wordmark; Amber sparingly as a small marker or highlight.
- Keep contrast high. Do not place Ink text on dark backgrounds; use Paper
  or Mist text on Ink panels instead.
- Do not introduce gradients, drop shadows, or off-palette accent colors
  in new brand assets.

## Typography

Brand text uses a system sans-serif stack; no font files are bundled with
the project:

```text
ui-sans-serif, system-ui, -apple-system, "Segoe UI", Roboto,
"Helvetica Neue", Arial, sans-serif
```

For code, commands, file paths, and compiler identity strings use a system
monospace stack:

```text
ui-monospace, SFMono-Regular, Menlo, Consolas,
"Liberation Mono", "Courier New", monospace
```

The wordmark is set in bold sans-serif with slight negative tracking.
Documentation headings and body text follow the host Markdown renderer's
typography; brand assets use the system stacks above so SVGs render
without external fonts or network access.

## Mark and wordmark usage

Assets in `assets/`:

- `assets/wordmark.svg` — horizontal wordmark: a rounded-square pipeline
  mark followed by the **Cproc-Linux** wordmark (Ink for `Cproc`, Teal for
  `-Linux`, amber marker inside the mark). Used at the top of `README.md`
  and in documentation headers.
- `assets/mark.svg` — standalone rounded-square mark for icons, avatars,
  favicons, and square placements.

Usage guidelines:

- Keep the SVG transparent-background and self-contained; do not replace
  text with external embedded files or fonts.
- Maintain clear space around the wordmark or mark of at least the height
  of the mark's rounded corner (roughly 12% of the mark's width on each
  side).
- For the wordmark, minimum display width is about 160 px (or 40 mm in
  print); for the mark, about 24 px. Below those sizes use the mark alone.
- Preserve the aspect ratio; scale uniformly. Do not stretch, skew,
  rotate, recolor outside the palette, add outlines/shadows, or remove the
  hyphen in `Cproc-Linux`.
- On a dark background, place the mark on a Paper/Mist tile or use a
  light wordmark variant derived from Paper/Mist/Teal/Amber; do not place
  the Ink text directly on dark surfaces.
- Do not use the Cproc-Linux wordmark or mark to imply endorsement by
  upstream cproc, QBE, or Zehnix authors.

## Upstream and Zehnix lineage

Cproc-Linux stands on three lineages and credits each in
[attribution.md](attribution.md), [../THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md),
and the preserved component license files:

- **cproc** — C compiler frontend by Michael Forney (ISC); upstream
  commit `d1c53ddf56571573a7025324c8dd5c6d547a4d1f`.
- **QBE** — compiler backend by Quentin Carbonneaux (MIT); upstream tag
  `v1.3`, commit `c0818978acec60ebb6167fade60fb7012cbf20ca`.
- **Zehnix** — the source of the original cproc/QBE port patches, the
  standalone `cpp`, and the replacement binutils lineage (`as`, `ld`, `ar`,
  and accompanying minimal tooling), plus several tools, tests, and
  design decisions. Zehnix attribution is preserved in source comments
  and in `toolchain/cproc/ZEHNIX-PORT.md` and
  `toolchain/qbe/ZEHNIX-PORT.md`; no separate top-level Zehnix license was
  present in the referenced snapshot, so this project does not assert a
  replacement license for Zehnix-originated files.

Branding should make the Cproc-Linux identity clear while keeping the
upstream cproc, QBE, and Zehnix names and license notices intact.
