#ifndef _SYS_ELF_H
#define _SYS_ELF_H

#include <sys/packed.h>

#include <stdint.h>

#define EI_NIDENT   16
#define ELFMAG0     0x7FU
#define ELFMAG1     'E'
#define ELFMAG2     'L'
#define ELFMAG3     'F'

#define ELFCLASS32  1U
#define ELFCLASS64  2U
#define ELFDATA2LSB 1U
#define EV_CURRENT  1U

#define ET_EXEC     2U
#define ET_DYN      3U
#define EM_386      3U
#define EM_X86_64   62U
#define EM_RISCV    243U

#define PT_NULL     0U
#define PT_LOAD     1U
#define PT_DYNAMIC  2U
#define PT_INTERP   3U

#define PF_X        0x1U
#define PF_W        0x2U
#define PF_R        0x4U

typedef struct ZE_PACKED_BEGIN {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} ZE_PACKED_END Elf32_Ehdr;

typedef struct ZE_PACKED_BEGIN {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} ZE_PACKED_END Elf32_Phdr;

typedef struct ZE_PACKED_BEGIN {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} ZE_PACKED_END Elf64_Ehdr;

typedef struct ZE_PACKED_BEGIN {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} ZE_PACKED_END Elf64_Phdr;

/*
 * Dynamic relocation records emitted by the native `ld -shared` and
 * applied by usr/ldso.c (Workstream #4).  The format is the conventional
 * PT_DYNAMIC / DT_RELA table with Cproc-Linux semantics:
 *
 *   - r_offset is the link-time virtual address of the storage location;
 *     the run-time location is r_offset + load_bias.
 *   - r_addend is S + A evaluated at the link-time base (S = target symbol
 *     value, A = explicit or implicit addend).
 *   - r_info packs sym = 0 (all targets are image-internal or absolute)
 *     and the *static* relocation type (R_386_32, R_X86_64_64, ...) so the
 *     field width is recoverable.  Absolute records for image-internal
 *     targets get the load bias added; PC-relative records are invariant
 *     under a uniform bias and are emitted only for targets resolved
 *     outside the image, flagged with ZX_REL_EXT (their value is then
 *     recomputed against the shifted location).
 */
#define DT_NULL      0
#define DT_RELA      7
#define DT_RELASZ    8
#define DT_RELAENT   9
#define DT_TEXTREL   22

/* Extension flag ORed into a dynamic relocation type when the target was
 * resolved to an absolute address outside the shared image (no bias). */
#define ZX_REL_EXT64 0x80000000U   /* x86-64 r_info type word */
#define ZX_REL_EXT32 0x80U         /* i386 r_info type byte */

typedef struct ZE_PACKED_BEGIN {
    uint32_t r_offset;
    uint32_t r_info;
    int32_t  r_addend;
} ZE_PACKED_END Elf32_Rela;

typedef struct ZE_PACKED_BEGIN {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t  r_addend;
} ZE_PACKED_END Elf64_Rela;

typedef struct ZE_PACKED_BEGIN {
    int32_t  d_tag;
    uint32_t d_val;
} ZE_PACKED_END Elf32_Dyn;

typedef struct ZE_PACKED_BEGIN {
    int64_t  d_tag;
    uint64_t d_val;
} ZE_PACKED_END Elf64_Dyn;

#if defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
#define ELFCLASS_NATIVE ELFCLASS64
#define EM_NATIVE       EM_RISCV
typedef Elf64_Ehdr Elf_Ehdr;
typedef Elf64_Phdr Elf_Phdr;
#elif defined(__x86_64__)
#define ELFCLASS_NATIVE ELFCLASS64
#define EM_NATIVE       EM_X86_64
typedef Elf64_Ehdr Elf_Ehdr;
typedef Elf64_Phdr Elf_Phdr;
#else
#define ELFCLASS_NATIVE ELFCLASS32
#define EM_NATIVE       EM_386
typedef Elf32_Ehdr Elf_Ehdr;
typedef Elf32_Phdr Elf_Phdr;
#endif

#endif /* _SYS_ELF_H */
