/*
 * Cproc-Linux dual-architecture AT&T x86 / x86-64 ELF assembler.
 */

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/elf.h>
#include <unistd.h>
#include <sys/packed.h>

#define SHT_NULL      0U
#define SHT_PROGBITS  1U
#define SHT_SYMTAB    2U
#define SHT_STRTAB    3U
#define SHT_RELA      4U
#define SHT_NOBITS    8U
#define SHT_REL       9U

#define SHF_WRITE     0x1U
#define SHF_ALLOC     0x2U
#define SHF_EXECINSTR 0x4U
#ifndef SHF_MERGE
#define SHF_MERGE     0x10U
#endif
#ifndef SHF_STRINGS
#define SHF_STRINGS   0x20U
#endif
#ifndef SHF_INFO_LINK
#define SHF_INFO_LINK 0x40U
#endif
#ifndef SHT_NOTE
#define SHT_NOTE      7U
#endif

#define SHN_UNDEF     0U
#define SHN_ABS       0xFFF1U
#define SHN_COMMON    0xFFF2U

#define STB_LOCAL     0U
#define STB_GLOBAL    1U
#define STT_NOTYPE    0U
#define STT_OBJECT    1U
#define STT_FUNC      2U
#define STT_SECTION   3U

#define R_386_32       1U
#define R_386_PC32     2U
#define R_X86_64_64    1U
#define R_X86_64_PC32  2U
#define R_X86_64_PLT32 4U
#define R_X86_64_32    10U
#define R_X86_64_32S   11U
#define R_X86_64_GOTPCREL 9U
#define R_X86_64_PC64 24U
#define R_X86_64_PC16 13U
#define R_X86_64_PC8  15U
#define R_X86_64_16   12U
#define R_X86_64_8    14U
#define R_386_PC32     2U
#define R_386_PC16     21U
#define R_386_PC8      23U
#define R_386_16       20U
#define R_386_8        22U
#define STB_WEAK       2U

typedef struct ZE_PACKED_BEGIN {
    uint32_t sh_name;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_addr;
    uint32_t sh_offset;
    uint32_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint32_t sh_addralign;
    uint32_t sh_entsize;
} ZE_PACKED_END Elf32_Shdr;

typedef struct ZE_PACKED_BEGIN {
    uint32_t st_name;
    uint32_t st_value;
    uint32_t st_size;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
} ZE_PACKED_END Elf32_Sym;

typedef struct ZE_PACKED_BEGIN {
    uint32_t r_offset;
    uint32_t r_info;
} ZE_PACKED_END Elf32_Rel;

typedef struct ZE_PACKED_BEGIN {
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
} ZE_PACKED_END Elf64_Shdr;

typedef struct ZE_PACKED_BEGIN {
    uint32_t st_name;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
} ZE_PACKED_END Elf64_Sym;

/* Elf64_Rela comes from <sys/elf.h>. */

enum {
    SEC_TEXT = 0,
    SEC_RODATA,
    SEC_DATA,
    SEC_BSS,
    SEC_MULTIBOOT,
    SEC_BOOT_TEXT,
    SEC_BOOT_DATA,
    SEC_BOOT_RODATA,
    SEC_TEXT_ENTRY,
    SEC_INTERP,
    SEC_COUNT
};

struct reloc_ent {
    uint64_t offset;
    int      sym_idx;
    uint32_t type;
    int64_t  addend;
};

struct sec_buf {
    const char       *name;
    uint32_t          sh_type;
    uint32_t          sh_flags;
    uint32_t          sh_align;
    uint8_t          *data;
    size_t            len;
    size_t            cap;
    struct reloc_ent *relocs;
    size_t            nreloc;
    size_t            cap_reloc;
    int               used;
    size_t            entsize;
};

struct sym_ent {
    char    *name;
    int      sec;     /* -1 = undef, -2 = common, -3 = abs, 0..3 = sec */
    uint64_t val;
    uint64_t size;
    uint8_t  bind;
    uint8_t  type;
    int      type_set; /* .type directive seen (RISC-V label typing) */
    int      elf_idx;
    int      alias_to;   /* >=0: transparent alias to another symbol */
    int64_t  alias_add;
};

struct local_lbl {
    int      num;
    int      sec;
    uint64_t off;
};

struct equate {
    char   *name;
    int64_t val;
    int     is_reg;
    int     disabled; /* symbolic-alias shadowed numeric equate */
    char   *reg;
};

static struct equate *equates = NULL;
static size_t         nequates = 0, cap_equates = 0;

static int opt_64 =
#if defined(__x86_64__)
    1;
#else
    0;
#endif
static const char *opt_out = "a.out.o";
/* RISC-V backend (Stage S1, opt-in -mriscv): QBE kern-pipe subset only.
 * Default (x86 -32/-64) behaviour is unchanged. */
static int opt_riscv = 0;
static int *rv_expand_tab = NULL;   /* per-source-line long-branch expansion */
static size_t rv_expand_cap = 0;
static int rv_layout_changed = 0;
static int rv_anchor_counter = 0;
#define EM_RISCV_ZX 243U
#define R_RISCV_32_ZX        1U
#define R_RISCV_64_ZX        2U
#define R_RISCV_BRANCH_ZX    16U
#define R_RISCV_JAL_ZX       17U
#define R_RISCV_CALL_PLT_ZX  19U
#define R_RISCV_PCREL_HI20_ZX 23U
#define R_RISCV_PCREL_LO12_I_ZX 24U
#define R_RISCV_PCREL_LO12_S_ZX 25U
#define R_RISCV_HI20_ZX      26U
#define R_RISCV_LO12_I_ZX    27U

static struct sec_buf *secs = NULL;
static int            nsecs = 0, cap_secs = 0;
static int            cur_sec = SEC_TEXT, prev_sec = SEC_TEXT;
static int            sec_stack[64], sec_stack_sp = 0;
static int            code16_mode = 0;
static int            code16gcc_mode = 0;
static int            code32_mode = 0;
static int            code64_mode = 0;
static int            cur_pass = 1;
static int            cur_line = 0;
static size_t         llbl_seq = 0;
static int            x86_relax_iter = 0;
static struct branch_site {
    unsigned char was_short;
    uint64_t      prev_off;
    int           prev_sec;
} *branch_sites = NULL;
static size_t branch_sites_n = 0, branch_sites_cap = 0, branch_site_cur = 0;
static uint64_t *prev_sym_val = NULL;
static int      *prev_sym_sec = NULL;
static size_t    prev_nsym = 0, cap_prev_nsym = 0;
static struct local_lbl *prev_llbls = NULL;
static size_t            prev_nllbl = 0, cap_prev_llbl = 0;

static struct sym_ent *syms = NULL;
static size_t          nsym = 0, cap_sym = 0;

static struct local_lbl *llbls = NULL;
static size_t            nllbl = 0, cap_llbl = 0;
/* Numeric-label table recorded during a RISC-V pass-2 layout iteration;
 * swapped into llbls only when that iteration flipped a long-branch
 * decision (see main), so forward 1f/2b distances are never resolved
 * against offsets from a different layout. */
static struct local_lbl *llbls2 = NULL;
static size_t            nllbl2 = 0, cap_llbl2 = 0;

_Noreturn static void die_line(const char *msg)
{
    fprintf(stderr, "as:%d: %s\n", cur_line, msg);
    exit(1);
}

_Noreturn static void die_linef(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "as:%d: ", cur_line);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1U);
    if (p == NULL) die_line("out of memory");
    return p;
}

static void *xcalloc(size_t n, size_t sz)
{
    void *p = calloc(n ? n : 1U, sz ? sz : 1U);
    if (p == NULL) die_line("out of memory");
    return p;
}

static char *xstrdup(const char *s)
{
    size_t l = strlen(s) + 1U;
    char *d = (char *)xmalloc(l);
    memcpy(d, s, l);
    return d;
}

static int find_or_add_sym(const char *name);

static struct equate *equate_find(const char *name)
{
    for (size_t i = 0; i < nequates; i++) {
        if (strcmp(equates[i].name, name) == 0) return &equates[i];
    }
    return NULL;
}

static struct equate *equate_alloc(const char *name)
{
    struct equate *e = equate_find(name);
    if (e != NULL) return e;
    if (nequates >= cap_equates) {
        cap_equates = cap_equates ? cap_equates * 2U : 16U;
        equates = (struct equate *)realloc(equates,
                                           cap_equates * sizeof(struct equate));
        if (equates == NULL) die_line("out of memory");
    }
    e = &equates[nequates++];
    memset(e, 0, sizeof(*e));
    e->name = xstrdup(name);
    return e;
}

static void equate_set_num(const char *name, int64_t val)
{
    struct equate *e = equate_alloc(name);
    e->val = val;
    e->is_reg = 0;
    e->disabled = 0;
    free(e->reg);
    e->reg = NULL;
    /* GNU as also publishes numeric .set/assignment values as absolute
       symbols (locals unless already .globl/.weak).  Skip compiler-local
       .L* size helpers: they live only in the expression table. */
    if (!(name[0] == '.' && name[1] == 'L')) {
        int idx = find_or_add_sym(name);
        syms[idx].sec = -3; /* SHN_ABS */
        syms[idx].val = (uint64_t)val;
        syms[idx].size = 0;
        if (!syms[idx].type_set) syms[idx].type = STT_NOTYPE;
    }
}

static void equate_set_reg(const char *name, const char *reg)
{
    struct equate *e = equate_alloc(name);
    e->val = 0;
    e->is_reg = 1;
    e->disabled = 0;
    free(e->reg);
    if (reg[0] == '%') {
        e->reg = xstrdup(reg);
    } else {
        e->reg = (char *)xmalloc(strlen(reg) + 2U);
        e->reg[0] = '%';
        strcpy(e->reg + 1, reg);
    }
}

static void secs_ensure(int need) {
    if (need <= cap_secs) return;
    while (cap_secs < need) cap_secs = cap_secs ? cap_secs * 2 : 64;
    secs = (struct sec_buf *)realloc(secs, (size_t)cap_secs * sizeof(struct sec_buf));
    if (secs == NULL) die_line("out of memory");
}
static struct sec_buf *sec_new(const char *name) {
    if (nsecs >= cap_secs) secs_ensure(nsecs + 1);
    struct sec_buf *sb = &secs[nsecs];
    memset(sb, 0, sizeof(*sb));
    sb->name = xstrdup(name);
    sb->sh_type = SHT_PROGBITS;
    sb->sh_flags = 0;
    sb->sh_align = 1;
    sb->used = 1;
    return sb;
}
static int sec_find(const char *name) {
    for (int i = 0; i < nsecs; i++)
        if (secs[i].name && strcmp(secs[i].name, name) == 0) return i;
    return -1;
}
static int sec_get_or_add(const char *name) {
    int i = sec_find(name);
    if (i >= 0) { secs[i].used = 1; return i; }
    sec_new(name);
    return nsecs++;
}
static void init_secs(void) {
    nsecs = 0;
    secs_ensure(64);
    static const char *const names[] = {
        ".text", ".rodata", ".data", ".bss", ".multiboot",
        ".boot.text", ".boot.data", ".boot.rodata", ".text.entry", ".interp"
    };
    static const uint32_t types[] = {
        SHT_PROGBITS, SHT_PROGBITS, SHT_PROGBITS, SHT_NOBITS, SHT_PROGBITS,
        SHT_PROGBITS, SHT_PROGBITS, SHT_PROGBITS, SHT_PROGBITS, SHT_PROGBITS
    };
    static const uint32_t flags[] = {
        SHF_ALLOC | SHF_EXECINSTR, SHF_ALLOC,
        SHF_ALLOC | SHF_WRITE, SHF_ALLOC | SHF_WRITE, SHF_ALLOC,
        SHF_ALLOC | SHF_EXECINSTR, SHF_ALLOC | SHF_WRITE,
        SHF_ALLOC, SHF_ALLOC | SHF_EXECINSTR, SHF_ALLOC
    };
    for (int i = 0; i < SEC_COUNT; i++) {
        struct sec_buf *sb = &secs[i];
        memset(sb, 0, sizeof(*sb));
        sb->name = names[i];
        sb->sh_type = types[i];
        sb->sh_flags = flags[i];
        sb->sh_align = 1;
        sb->used = (i == SEC_TEXT || i == SEC_DATA || i == SEC_BSS) ? 1 : 0;
    }
    nsecs = SEC_COUNT;
    if (opt_riscv) {
        secs[SEC_BOOT_TEXT].name = ".text.boot";
    }
    cur_sec = SEC_TEXT;
    prev_sec = SEC_TEXT;
    sec_stack_sp = 0;
}

static void reset_secs_for_pass(void)
{
    for (int i = 0; i < nsecs; i++) {
        secs[i].len = 0;
        secs[i].nreloc = 0;
    }
    cur_sec = SEC_TEXT;
    rv_anchor_counter = 0;
    nllbl2 = 0;
    llbl_seq = 0;
    branch_site_cur = 0;
}

static void emit_byte(uint8_t b)
{
    struct sec_buf *sb = &secs[cur_sec];
    sb->used = 1;
    if (cur_pass == 2 && sb->sh_type != SHT_NOBITS) {
        if (sb->len >= sb->cap) {
            sb->cap = sb->cap ? sb->cap * 2U : 256U;
            sb->data = (uint8_t *)realloc(sb->data, sb->cap);
            if (sb->data == NULL) die_line("out of memory");
        }
        sb->data[sb->len] = b;
    }
    sb->len++;
}

static void emit_le16(uint16_t v)
{
    emit_byte((uint8_t)(v & 0xFFU));
    emit_byte((uint8_t)((v >> 8) & 0xFFU));
}

static void emit_le32(uint32_t v)
{
    emit_byte((uint8_t)(v & 0xFFU));
    emit_byte((uint8_t)((v >> 8) & 0xFFU));
    emit_byte((uint8_t)((v >> 16) & 0xFFU));
    emit_byte((uint8_t)((v >> 24) & 0xFFU));
}

static void emit_le64(uint64_t v)
{
    emit_le32((uint32_t)(v & 0xFFFFFFFFULL));
    emit_le32((uint32_t)(v >> 32));
}

static void emit_align_fill(uint32_t align, int has_fill, uint8_t fill)
{
    if (align <= 1U) return;
    struct sec_buf *sb = &secs[cur_sec];
    sb->used = 1;
    if (align > sb->sh_align) sb->sh_align = align;
    if (opt_riscv &&
        (cur_sec == SEC_TEXT || cur_sec == SEC_BOOT_TEXT ||
         cur_sec == SEC_TEXT_ENTRY)) {
        /* GAS RISC-V code fill, decomposed from the pad count:
         * 4-byte nops, then a c.nop (01 00) for a remainder of 2, a
         * 0x00 byte + c.nop for 3, a single 0x00 byte for 1 (verified
         * on the 1-byte .text of ap_boot.S). */
        size_t total = (size_t)((align - (sb->len & (align - 1U))) & (align - 1U));
        while (total >= 4U) {
            emit_le32(0x00000013U);
            total -= 4U;
        }
        if (total == 3U) {
            emit_byte(0);
            emit_byte(0x01U);
            emit_byte(0x00U);
        } else if (total == 2U) {
            emit_byte(0x01U);
            emit_byte(0x00U);
        } else if (total == 1U) {
            emit_byte(0);
        }
        return;
    }
    uint8_t pad = has_fill ? fill :
        ((sb->sh_flags & SHF_EXECINSTR) != 0U ? 0x90U : 0x00U);
    while ((sb->len & (align - 1U)) != 0) {
        emit_byte(pad);
    }
}

static void emit_align(uint32_t align)
{
    emit_align_fill(align, 0, 0);
}

static int find_or_add_sym(const char *name)
{
    for (size_t i = 0; i < nsym; i++) {
        if (strcmp(syms[i].name, name) == 0) return (int)i;
    }
    if (nsym == cap_sym) {
        cap_sym = cap_sym ? cap_sym * 2U : 64U;
        syms = (struct sym_ent *)realloc(syms, cap_sym * sizeof(struct sym_ent));
        if (syms == NULL) die_line("out of memory");
    }
    struct sym_ent *s = &syms[nsym];
    memset(s, 0, sizeof(*s));
    s->name = xstrdup(name);
    s->sec  = -1;
    s->bind = STB_LOCAL;
    s->type = STT_NOTYPE;
    s->alias_to = -1;
    s->alias_add = 0;
    return (int)nsym++;
}

static void add_reloc(int sym_idx, uint32_t type, int64_t addend)
{
    if (cur_pass != 2) return;
    struct sec_buf *sb = &secs[cur_sec];
    if (sb->nreloc >= sb->cap_reloc) {
        sb->cap_reloc = sb->cap_reloc ? sb->cap_reloc * 2U : 64U;
        sb->relocs = (struct reloc_ent *)realloc(
            sb->relocs, sb->cap_reloc * sizeof(struct reloc_ent));
        if (sb->relocs == NULL) die_line("out of memory");
    }
    sb->relocs[sb->nreloc].offset  = sb->len;
    sb->relocs[sb->nreloc].sym_idx = sym_idx;
    sb->relocs[sb->nreloc].type    = type;
    sb->relocs[sb->nreloc].addend  = addend;
    sb->nreloc++;
}

/* -------------------------------------------------------------------------
 * Register & operand parsing
 * ------------------------------------------------------------------------- */

enum reg_sz { RSZ_NONE = 0, RSZ_8 = 1, RSZ_16 = 2, RSZ_32 = 4, RSZ_64 = 8 };

struct reg_info {
    const char *name;
    uint8_t     id;     /* 0..15 */
    enum reg_sz sz;
    int         high8;  /* ah,ch,dh,bh */
    int         is_xmm; /* xmm/ymm vector register, not a GP register */
};

static const struct reg_info reg_table[] = {
    {"al",0,RSZ_8,0,0},{"cl",1,RSZ_8,0,0},{"dl",2,RSZ_8,0,0},{"bl",3,RSZ_8,0,0},
    {"ah",4,RSZ_8,1,0},{"ch",5,RSZ_8,1,0},{"dh",6,RSZ_8,1,0},{"bh",7,RSZ_8,1,0},
    {"spl",4,RSZ_8,0,0},{"bpl",5,RSZ_8,0,0},{"sil",6,RSZ_8,0,0},{"dil",7,RSZ_8,0,0},
    {"r8b",8,RSZ_8,0,0},{"r9b",9,RSZ_8,0,0},{"r10b",10,RSZ_8,0,0},{"r11b",11,RSZ_8,0,0},
    {"r12b",12,RSZ_8,0,0},{"r13b",13,RSZ_8,0,0},{"r14b",14,RSZ_8,0,0},{"r15b",15,RSZ_8,0,0},
    {"ax",0,RSZ_16,0,0},{"cx",1,RSZ_16,0,0},{"dx",2,RSZ_16,0,0},{"bx",3,RSZ_16,0,0},
    {"sp",4,RSZ_16,0,0},{"bp",5,RSZ_16,0,0},{"si",6,RSZ_16,0,0},{"di",7,RSZ_16,0,0},
    {"r8w",8,RSZ_16,0,0},{"r9w",9,RSZ_16,0,0},{"r10w",10,RSZ_16,0,0},{"r11w",11,RSZ_16,0,0},
    {"r12w",12,RSZ_16,0,0},{"r13w",13,RSZ_16,0,0},{"r14w",14,RSZ_16,0,0},{"r15w",15,RSZ_16,0,0},
    {"eax",0,RSZ_32,0,0},{"ecx",1,RSZ_32,0,0},{"edx",2,RSZ_32,0,0},{"ebx",3,RSZ_32,0,0},
    {"esp",4,RSZ_32,0,0},{"ebp",5,RSZ_32,0,0},{"esi",6,RSZ_32,0,0},{"edi",7,RSZ_32,0,0},
    {"r8d",8,RSZ_32,0,0},{"r9d",9,RSZ_32,0,0},{"r10d",10,RSZ_32,0,0},{"r11d",11,RSZ_32,0,0},
    {"r12d",12,RSZ_32,0,0},{"r13d",13,RSZ_32,0,0},{"r14d",14,RSZ_32,0,0},{"r15d",15,RSZ_32,0,0},
    {"rax",0,RSZ_64,0,0},{"rcx",1,RSZ_64,0,0},{"rdx",2,RSZ_64,0,0},{"rbx",3,RSZ_64,0,0},
    {"rsp",4,RSZ_64,0,0},{"rbp",5,RSZ_64,0,0},{"rsi",6,RSZ_64,0,0},{"rdi",7,RSZ_64,0,0},
    {"r8",8,RSZ_64,0,0},{"r9",9,RSZ_64,0,0},{"r10",10,RSZ_64,0,0},{"r11",11,RSZ_64,0,0},
    {"r12",12,RSZ_64,0,0},{"r13",13,RSZ_64,0,0},{"r14",14,RSZ_64,0,0},{"r15",15,RSZ_64,0,0},
    /* SSE vector registers (QBE amd64 backend).  sz is nominal: SSE
       operand size comes from the mnemonic prefix (66/F2/F3), not from
       this field.  ymm registers carry vec_l = 1 and are only accepted
       by the VEX/EVEX encoders; legacy-encoded instructions reject them
       instead of silently dropping the upper half. */
    {"xmm0",0,RSZ_64,0,1},{"xmm1",1,RSZ_64,0,1},{"xmm2",2,RSZ_64,0,1},
    {"xmm3",3,RSZ_64,0,1},{"xmm4",4,RSZ_64,0,1},{"xmm5",5,RSZ_64,0,1},
    {"xmm6",6,RSZ_64,0,1},{"xmm7",7,RSZ_64,0,1},{"xmm8",8,RSZ_64,0,1},
    {"xmm9",9,RSZ_64,0,1},{"xmm10",10,RSZ_64,0,1},{"xmm11",11,RSZ_64,0,1},
    {"xmm12",12,RSZ_64,0,1},{"xmm13",13,RSZ_64,0,1},{"xmm14",14,RSZ_64,0,1},
    {"xmm15",15,RSZ_64,0,1},
    /* ymm registers share the xmm encoding slots (VEX.L selects the
       width); lookup_reg marks them through the name's first letter. */
    {"ymm0",0,RSZ_64,0,1},{"ymm1",1,RSZ_64,0,1},{"ymm2",2,RSZ_64,0,1},
    {"ymm3",3,RSZ_64,0,1},{"ymm4",4,RSZ_64,0,1},{"ymm5",5,RSZ_64,0,1},
    {"ymm6",6,RSZ_64,0,1},{"ymm7",7,RSZ_64,0,1},{"ymm8",8,RSZ_64,0,1},
    {"ymm9",9,RSZ_64,0,1},{"ymm10",10,RSZ_64,0,1},{"ymm11",11,RSZ_64,0,1},
    {"ymm12",12,RSZ_64,0,1},{"ymm13",13,RSZ_64,0,1},{"ymm14",14,RSZ_64,0,1},
    {"ymm15",15,RSZ_64,0,1},
    {NULL,0,RSZ_NONE,0,0}
};

static int lookup_reg(const char *s, int *out_id, enum reg_sz *out_sz,
                      int *out_rip, int *out_xmm, int *out_vec_l)
{
    *out_xmm = 0;
    if (out_vec_l != NULL) *out_vec_l = 0;
    if (strcmp(s, "rip") == 0) {
        *out_id  = 0;
        *out_sz  = RSZ_64;
        *out_rip = 1;
        return 1;
    }
    *out_rip = 0;
    for (int i = 0; reg_table[i].name != NULL; i++) {
        if (strcmp(s, reg_table[i].name) == 0) {
            *out_id  = reg_table[i].id;
            *out_sz  = reg_table[i].sz;
            *out_xmm = reg_table[i].is_xmm;
            /* ymmN is the 256-bit view of vector register N. */
            if (out_vec_l != NULL)
                *out_vec_l = reg_table[i].is_xmm &&
                             reg_table[i].name[0] == 'y';
            return 1;
        }
    }
    return 0;
}

enum op_kind {
    OP_NONE = 0,
    OP_REG,
    OP_IMM,
    OP_MEM
};

struct expr_val {
    int64_t num;
    int     has_sym;
    char    sym[128];
    int     has_sym2;
    char    sym2[128];
    int     is_local_ref; /* 1=forward 'f', -1=backward 'b' */
    int     local_num;
    int     is_local_ref2; /* subtracted numeric local ref */
    int     local_num2;
    int     reloc;        /* @suffix: 0 none, 1 @plt, 2 @gotpcrel */
};

struct operand {
    enum op_kind    kind;
    int             indirect; /* prefixed with '*' */
    int             special;  /* 0 none, 1 seg-absolute, 2 control reg,
                                 3 segment reg (special_num gives the index) */
    int             special_num;
    int             reg;
    int             is_xmm;
    int             vec_l;    /* xmm operand: 0 = 128-bit, 1 = 256-bit */
    enum reg_sz     reg_sz;
    struct expr_val expr;
    int             has_base;
    int             base_reg;
    enum reg_sz     base_sz;
    int             is_rip;
    int             has_index;
    int             index_reg;
    enum reg_sz     index_sz;
    int             scale; /* 1,2,4,8 */
};

static char *skip_ws(char *p)
{
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static int parse_expr_term(const char **pp, struct expr_val *ev);
static int parse_expr(const char **pp, struct expr_val *ev);
static int x86_mode(void);
static int expr_try_resolve_diff(const struct expr_val *ev, int64_t *out);
static int64_t resolve_local_ref(const struct expr_val *ev, int *out_sec, uint64_t *out_off);
static void emit_data_expr(const struct expr_val *ev, int sz);
static void emit_val_bytes(int sz, uint64_t v);
static void emit_reloc_field(int sz, int64_t addend);
static int get_local_sym(int tsec, uint64_t toff);
static uint32_t abs_reloc_type_for(int sz);
static uint32_t pc_reloc_type_for(int sz);

/* Software 64-bit divmod (immediate expressions only; the guest libc
   has no __divdi3/__moddi3 helpers). */
static int64_t i64_divmod(int64_t a, int64_t b, int64_t *rem_out)
{
    uint64_t ua = a < 0 ? (uint64_t)(-(a + 1)) + 1U : (uint64_t)a;
    uint64_t ub = b < 0 ? (uint64_t)(-(b + 1)) + 1U : (uint64_t)b;
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((ua >> i) & 1U);
        if (r >= ub) {
            r -= ub;
            q |= 1ULL << i;
        }
    }
    if (rem_out != NULL) {
        *rem_out = (a < 0) ? -(int64_t)r : (int64_t)r;
    }
    return ((a < 0) != (b < 0)) ? -(int64_t)q : (int64_t)q;
}

static void expr_combine(struct expr_val *dst, int sign, const struct expr_val *src)
{
    if (src->is_local_ref != 0) {
        if (sign > 0) {
            if (dst->is_local_ref == 0 && !dst->has_sym && !dst->has_sym2 &&
                dst->is_local_ref2 == 0) {
                dst->is_local_ref = src->is_local_ref;
                dst->local_num = src->local_num;
                dst->num += src->num;
                return;
            }
        } else {
            if (dst->is_local_ref2 == 0) {
                dst->is_local_ref2 = src->is_local_ref;
                dst->local_num2 = src->local_num;
                dst->num -= src->num;
                return;
            }
        }
        die_line("unsupported expression with multiple local labels");
    }
    if (src->has_sym || src->has_sym2) {
        if (src->reloc != 0) {
            if (dst->reloc != 0 && dst->reloc != src->reloc)
                die_line("conflicting relocation suffixes in expression");
            dst->reloc = src->reloc;
        }
        /* fold src (a or b or a-b) into dst with the given sign */
        const char *add_sym = sign > 0 ? (src->has_sym ? src->sym : NULL)
                                       : (src->has_sym2 ? src->sym2 : NULL);
        const char *sub_sym = sign > 0 ? (src->has_sym2 ? src->sym2 : NULL)
                                       : (src->has_sym ? src->sym : NULL);
        dst->num += sign * src->num;
        if (add_sym != NULL) {
            if (!dst->has_sym) {
                dst->has_sym = 1;
                strncpy(dst->sym, add_sym, sizeof(dst->sym) - 1U);
            } else if (!dst->has_sym2) {
                dst->has_sym2 = 1;
                strncpy(dst->sym2, add_sym, sizeof(dst->sym2) - 1U);
                /* two positive symbols: keep first, second becomes a
                   subtraction handled by resolve (same-section diff);
                   represent as sym - (-sym2) is not expressible, so
                   only the a-b form is supported by callers. */
                die_line("unsupported expression: two symbols");
            } else {
                die_line("unsupported expression");
            }
        }
        if (sub_sym != NULL) {
            if (!dst->has_sym2) {
                dst->has_sym2 = 1;
                strncpy(dst->sym2, sub_sym, sizeof(dst->sym2) - 1U);
            } else {
                die_line("unsupported expression");
            }
        }
        return;
    }
    dst->num += sign * src->num;
}

/* Parse an '@suffix' relocation operator after a symbol (GAS syntax):
 * @plt is consumed (call/branch sites already use PLT32), @gotpcrel is
 * recorded for the RIP-relative emitter, and everything else dies
 * loudly.  Cproc-Linux ld has no TLS segment and no GOT-absolute model, so
 * @got/@gottpoff/@tpoff/@tlsdesc/@tlvp must never silently degrade to a
 * plain absolute relocation (the old behaviour for @gotpcrel). */
static void parse_at_suffix(const char **pp, struct expr_val *ev)
{
    const char *p = *pp;
    if (*p != '@') return;
    p++;
    char suf[24];
    size_t i = 0;
    while (isalnum((unsigned char)*p) || *p == '_') {
        if (i + 1U < sizeof(suf)) suf[i++] = (char)tolower((unsigned char)*p);
        p++;
    }
    suf[i] = '\0';
    if (strcmp(suf, "plt") == 0) {
        ev->reloc = 1;
    } else if (strcmp(suf, "gotpcrel") == 0) {
        if (!opt_64) die_line("@gotpcrel is x86-64 only (i386 @got forms unsupported)");
        ev->reloc = 2;
    } else if (strcmp(suf, "got") == 0 || strcmp(suf, "gotpc") == 0) {
        die_line("GOT-relative relocation (@got) unsupported: Cproc-Linux ld has no dynamic GOT base; use @gotpcrel with %rip");
    } else if (strcmp(suf, "gottpoff") == 0 || strcmp(suf, "tpoff") == 0 ||
               strcmp(suf, "tlsdesc") == 0 || strcmp(suf, "tlvp") == 0 ||
               strcmp(suf, "dtpoff") == 0 || strcmp(suf, "tlsie") == 0 ||
               strcmp(suf, "tlsldm") == 0 || strcmp(suf, "tls") == 0) {
        die_line("TLS relocation unsupported: Cproc-Linux ld/kernel has no PT_TLS segment; avoid __thread / thread-local externs (QBE SExtThr/SThr)");
    } else {
        fprintf(stderr, "as:%d: unsupported relocation suffix '@%s'\n", cur_line, suf);
        exit(1);
    }
    *pp = p;
}

static int parse_expr_term(const char **pp, struct expr_val *ev)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;

    if (*p == '~') {
        /* Unary bitwise-not (GAS: ~(3 << 11) in hand RISC-V asm).
         * Numeric terms only; the operand is a single term so ~ binds
         * tighter than the binary operators in expr_parse_add. */
        p++;
        struct expr_val inner;
        memset(&inner, 0, sizeof(inner));
        if (!parse_expr_term(&p, &inner)) return 0;
        if (inner.has_sym || inner.has_sym2 || inner.is_local_ref)
            die_line("unsupported '~' on a symbol expression");
        *ev = inner;
        ev->num = ~inner.num;
        *pp = p;
        return 1;
    }

    int sign = 1;
    if (*p == '+') {
        p++;
    } else if (*p == '-') {
        sign = -1;
        p++;
        while (*p == ' ' || *p == '\t') p++;
    }

    if (*p == '(') {
        p++;
        struct expr_val inner;
        memset(&inner, 0, sizeof(inner));
        if (!parse_expr(&p, &inner)) return 0;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != ')') return 0;
        p++;
        if (sign < 0) {
            struct expr_val neg;
            memset(&neg, 0, sizeof(neg));
            neg.num = -inner.num;
            if (inner.has_sym) {
                neg.has_sym2 = 1;
                strncpy(neg.sym2, inner.sym, sizeof(neg.sym2) - 1U);
            }
            if (inner.has_sym2) {
                neg.has_sym = 1;
                strncpy(neg.sym, inner.sym2, sizeof(neg.sym) - 1U);
            }
            neg.is_local_ref = inner.is_local_ref;
            neg.local_num = inner.local_num;
            *ev = neg;
        } else {
            *ev = inner;
        }
        *pp = p;
        return 1;
    }

    if (*p == '%') {
        const char *q = p + 1;
        if (isalpha((unsigned char)*q) || *q == '_') {
            size_t i = 0;
            while (isalnum((unsigned char)*q) || *q == '_' || *q == '.') {
                if (i + 1U < sizeof(ev->sym)) ev->sym[i++] = *q;
                q++;
            }
            ev->sym[i] = '\0';
            ev->has_sym = 1;
            *pp = q;
            return 1;
        }
    }
    if (isdigit((unsigned char)*p)) {
        const char *q = p;
        while (isdigit((unsigned char)*q)) q++;
        if ((*q == 'f' || *q == 'b') && !isalnum((unsigned char)q[1]) && q[1] != '_') {
            ev->is_local_ref = (*q == 'f') ? 1 : -1;
            ev->local_num = (int)strtol(p, NULL, 10);
            *pp = q + 1;
            return 1;
        }
        char *endp = NULL;
        uint64_t uv;
        if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B') &&
            (p[2] == '0' || p[2] == '1')) {
            /* GAS binary literal (the kernel's pshufd/vpshufd masks). */
            const char *bp = p + 2;
            uv = 0;
            while (*bp == '0' || *bp == '1') uv = (uv << 1) | (uint64_t)(*bp++ - '0');
            if (isalnum((unsigned char)*bp) || *bp == '_')
                die_linef("bad binary literal '%.*s'",
                          (int)(strcspn(p, " \t,)")), p);
            endp = (char *)bp;
        } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
            die_linef("bad binary literal '%.*s'",
                      (int)(strcspn(p, " \t,)")), p);
        } else {
            uv = (uint64_t)strtoull(p, &endp, 0);
        }
        /* C integer suffixes (U, UL, ULL, L...) in kernel immediates */
        while (*endp == 'u' || *endp == 'U' || *endp == 'l' || *endp == 'L')
            endp++;
        ev->num = sign * (int64_t)uv;
        *pp = endp;
        return 1;
    }
    if (isalpha((unsigned char)*p) || *p == '_' || *p == '.' || *p == '"') {
        /* Symbol name, either bare or double-quoted.  QBE quotes symbol
           operands whose names start with '.' (e.g. ".Lfp0"(%rip)) and
           GAS accepts the quoted form everywhere a bare symbol is. */
        size_t i = 0;
        int quoted = (*p == '"');
        if (quoted) {
            p++;
            while (*p != '\0' && *p != '"') {
                char c = *p++;
                if (c == '\\' && *p != '\0') c = *p++;
                if (i + 1U >= sizeof(ev->sym)) {
                    fprintf(stderr, "as: symbol name too long (max %u chars)\n",
                            (unsigned)(sizeof(ev->sym) - 1U));
                    exit(1);
                }
                ev->sym[i++] = c;
            }
            if (*p != '"') die_line("unterminated quoted symbol");
            p++;
        } else {
            while ((isalnum((unsigned char)*p) || *p == '_' || *p == '.') && i + 1U < sizeof(ev->sym)) {
                ev->sym[i++] = *p++;
            }
            if (isalnum((unsigned char)*p) || *p == '_' || *p == '.') {
                fprintf(stderr, "as: symbol name too long (max %u chars)\n",
                        (unsigned)(sizeof(ev->sym) - 1U));
                exit(1);
            }
        }
        ev->sym[i] = '\0';
        parse_at_suffix(&p, ev);
        /* Transparent symbol aliases (.set alias, undefined_target) are
           substituted at expression use sites, matching GAS. */
        for (int guard = 0; guard < 16; guard++) {
            int aidx = -1;
            for (size_t si = 0; si < nsym; si++) {
                if (strcmp(syms[si].name, ev->sym) == 0) {
                    aidx = (int)si;
                    break;
                }
            }
            if (aidx < 0 || syms[aidx].alias_to < 0) break;
            int tidx = syms[aidx].alias_to;
            if (tidx < 0 || tidx >= (int)nsym) break;
            ev->num += (int64_t)sign * syms[aidx].alias_add;
            strncpy(ev->sym, syms[tidx].name, sizeof(ev->sym) - 1U);
            ev->sym[sizeof(ev->sym) - 1U] = '\0';
        }
        for (size_t ei = 0; ei < nequates; ei++) {
            if (strcmp(equates[ei].name, ev->sym) == 0) {
                if (equates[ei].is_reg || equates[ei].disabled) continue;
                if (ev->reloc != 0) die_line("relocation suffix on an equate");
                ev->sym[0] = '\0';
                ev->num = sign * equates[ei].val;
                *pp = p;
                return 1;
            }
        }
        if (sign < 0) {
            ev->has_sym2 = 1;
            strncpy(ev->sym2, ev->sym, sizeof(ev->sym2) - 1U);
            ev->sym[0] = '\0';
        } else {
            ev->has_sym = 1;
        }
        *pp = p;
        return 1;
    }
    if (*p == '\'') {
        p++;
        uint8_t ch = (uint8_t)*p++;
        if (ch == '\\') {
            uint8_t esc = (uint8_t)*p++;
            if (esc == 'n') ch = '\n';
            else if (esc == 't') ch = '\t';
            else if (esc == 'r') ch = '\r';
            else if (esc == '0') ch = '\0';
            else ch = esc;
        }
        if (*p == '\'') p++;
        ev->num = sign * (int64_t)ch;
        *pp = p;
        return 1;
    }
    return 0;
}

/* Applies one symbol-free binary operator; resolves a same-section
   symbol difference (e.g. (. - base)/40) first. */
static void expr_apply_op(struct expr_val *ev, char opc, struct expr_val *rhs)
{
    int64_t tmpdiff = 0;
    if (ev->has_sym2 && expr_try_resolve_diff(ev, &tmpdiff)) {
        memset(ev, 0, sizeof(*ev));
        ev->num = tmpdiff;
    }
    if (rhs->has_sym2 && expr_try_resolve_diff(rhs, &tmpdiff)) {
        memset(rhs, 0, sizeof(*rhs));
        rhs->num = tmpdiff;
    }
    /* bitwise / arithmetic: numeric operands only */
    if (ev->has_sym || ev->has_sym2 || ev->is_local_ref || ev->is_local_ref2 ||
        rhs->has_sym || rhs->has_sym2 || rhs->is_local_ref || rhs->is_local_ref2) {
        die_line("unsupported expression operator on symbol");
    }
    switch (opc) {
    case '|': ev->num |= rhs->num; break;
    case '&': ev->num &= rhs->num; break;
    case '^': ev->num ^= rhs->num; break;
    case '*': ev->num *= rhs->num; break;
    case '/': {
        if (rhs->num == 0) die_line("division by zero in expression");
        int64_t rem = 0;
        ev->num = i64_divmod(ev->num, rhs->num, &rem);
        break;
    }
    case '%': {
        if (rhs->num == 0) die_line("division by zero in expression");
        int64_t rem = 0;
        (void)i64_divmod(ev->num, rhs->num, &rem);
        ev->num = rem;
        break;
    }
    case '<': ev->num <<= rhs->num; break;
    case '>': ev->num >>= rhs->num; break;
    default: break;
    }
}

static int expr_is_mul_op(char opc, const char *p)
{
    if (opc == '*' || opc == '/' || opc == '%') return 1;
    if ((opc == '<' || opc == '>') && p[1] == opc) return 2;
    return 0;
}

/* Multiplicative/shift level: binds tighter than + and -, as in GAS
   (`K256+32*4` is K256+128, not (K256+32)*4). */
static int expr_parse_mul(const char **pp, struct expr_val *ev)
{
    if (!parse_expr_term(pp, ev)) return 0;
    const char *p = *pp;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        char opc = *p;
        int kind = expr_is_mul_op(opc, p);
        if (kind == 0) break;
        p++;
        if (kind == 2) p++;
        struct expr_val rhs;
        memset(&rhs, 0, sizeof(rhs));
        const char *rp = p;
        if (!parse_expr_term(&rp, &rhs)) break;
        p = rp;
        expr_apply_op(ev, opc, &rhs);
    }
    *pp = p;
    return 1;
}

static int expr_parse_add(const char **pp, struct expr_val *ev)
{
    if (!expr_parse_mul(pp, ev)) return 0;
    const char *p = *pp;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        char opc = *p;
        if (opc != '+' && opc != '-' && opc != '|' && opc != '&' && opc != '^')
            break;
        p++;
        struct expr_val rhs;
        memset(&rhs, 0, sizeof(rhs));
        const char *rp = p;
        if (!expr_parse_mul(&rp, &rhs)) break;
        p = rp;
        if (opc == '+' || opc == '-') {
            expr_combine(ev, opc == '+' ? 1 : -1, &rhs);
        } else {
            expr_apply_op(ev, opc, &rhs);
        }
    }
    *pp = p;
    return 1;
}

static int parse_expr(const char **pp, struct expr_val *ev)
{
    memset(ev, 0, sizeof(*ev));
    if (!expr_parse_add(pp, ev)) return 0;
    /* GAS lets the relocation suffix bind to the whole additive
       expression (sym+8@gotpcrel) as well as to a bare symbol term
       (handled in parse_expr_term). */
    {
        const char *before = *pp;
        parse_at_suffix(pp, ev);
        if (*pp != before && !ev->has_sym)
            die_line("relocation suffix without a symbol");
    }
    return 1;
}

/* -------------------------------------------------------------------------
 * Assembly-time conditional expression evaluator for .if/.rept/.irp.
 * Supports arithmetic, shifts, comparisons and logical ops, numeric
 * equates, register aliases and symbolic register tokens (%rsp etc.).
 * ------------------------------------------------------------------------- */
struct ce_value {
    int64_t num;
    int     has_sym;
    char    sym[128];
};

static int ce_parse_expr(const char **pp, struct ce_value *v);
static int ce_asm_mode = 0;

static void ce_skip(const char **pp)
{
    while (**pp == ' ' || **pp == '\t' || **pp == '\r') (*pp)++;
}

static void ce_num(struct ce_value *v, int64_t n)
{
    memset(v, 0, sizeof(*v));
    v->num = n;
}

static int ce_apply(const char *op, struct ce_value *a, const struct ce_value *b)
{
    if (strcmp(op, "&&") == 0) { a->num = ((a->num != 0) && (b->num != 0)) ? -1 : 0; a->has_sym = 0; return 1; }
    if (strcmp(op, "||") == 0) { a->num = ((a->num != 0) || (b->num != 0)) ? -1 : 0; a->has_sym = 0; return 1; }
    if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0) {
        int eq;
        if (a->has_sym && b->has_sym) eq = (strcmp(a->sym, b->sym) == 0);
        else if (!a->has_sym && !b->has_sym) eq = (a->num == b->num);
        else if (a->has_sym) eq = (a->num == 0 && b->num == 0 && strcmp(a->sym, "") == 0);
        else eq = (b->num == 0 && strcmp(b->sym, "") == 0);
        ce_num(a, (op[0] == '=' ? eq : !eq) ? -1 : 0);
        return 1;
    }
    if (a->has_sym || b->has_sym) {
        return 0;
    }
    if (strcmp(op, "<") == 0) a->num = (a->num < b->num) ? -1 : 0;
    else if (strcmp(op, "<=") == 0) a->num = (a->num <= b->num) ? -1 : 0;
    else if (strcmp(op, ">") == 0) a->num = (a->num > b->num) ? -1 : 0;
    else if (strcmp(op, ">=") == 0) a->num = (a->num >= b->num) ? -1 : 0;
    else if (strcmp(op, "<<") == 0) a->num = (int64_t)((uint64_t)a->num << (b->num & 63));
    else if (strcmp(op, ">>") == 0) a->num = a->num >> (b->num & 63);
    else if (strcmp(op, "&") == 0) a->num &= b->num;
    else if (strcmp(op, "|") == 0) a->num |= b->num;
    else if (strcmp(op, "^") == 0) a->num ^= b->num;
    else if (strcmp(op, "+") == 0) a->num += b->num;
    else if (strcmp(op, "-") == 0) a->num -= b->num;
    else if (strcmp(op, "*") == 0) a->num *= b->num;
    else if (strcmp(op, "/") == 0) { if (b->num == 0) return 0; a->num /= b->num; }
    else if (strcmp(op, "%") == 0) { if (b->num == 0) return 0; a->num %= b->num; }
    else return 0;
    return 1;
}

static int ce_parse_primary(const char **pp, struct ce_value *v)
{
    ce_skip(pp);
    const char *p = *pp;
    if (*p == '(') {
        p++;
        if (!ce_parse_expr(&p, v)) return 0;
        ce_skip(&p);
        if (*p != ')') return 0;
        p++;
        *pp = p;
        return 1;
    }
    if (*p == '!') {
        p++;
        if (!ce_parse_primary(&p, v)) return 0;
        ce_skip(&p);
        v->num = (v->num == 0) ? -1 : 0;
        v->has_sym = 0;
        *pp = p;
        return 1;
    }
    if (*p == '~' || *p == '-' || *p == '+') {
        char op = *p++;
        if (!ce_parse_primary(&p, v)) return 0;
        if (v->has_sym) return 0;
        if (op == '~') v->num = ~v->num;
        else if (op == '-') v->num = -v->num;
        *pp = p;
        return 1;
    }
    if (isdigit((unsigned char)*p)) {
        const char *q = p;
        while (isdigit((unsigned char)*q)) q++;
        if (ce_asm_mode && (*q == 'f' || *q == 'b') &&
            !(isalnum((unsigned char)q[1]) || q[1] == '_')) {
            int ln = (int)strtol(p, NULL, 10);
            int dir = (*q == 'f') ? 1 : -1;
            struct expr_val tmp;
            memset(&tmp, 0, sizeof(tmp));
            tmp.is_local_ref = dir;
            tmp.local_num = ln;
            int tsec = 0; uint64_t toff = 0;
            int64_t val = 0;
            if (resolve_local_ref(&tmp, &tsec, &toff)) val = (int64_t)toff;
            ce_num(v, val);
            *pp = q + 1;
            return 1;
        }
        if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
            /* GAS binary literal: 0b[01]+ (no other digits allowed). */
            const char *bp = p + 2;
            if (*bp != '0' && *bp != '1')
                die_linef("bad binary literal '%.*s'", (int)(strcspn(p, " \t,)")), p);
            int64_t u = 0;
            while (*bp == '0' || *bp == '1')
                u = (u << 1) | (int64_t)(*bp++ - '0');
            if (isalnum((unsigned char)*bp) || *bp == '_')
                die_linef("bad binary literal '%.*s'", (int)(strcspn(p, " \t,)")), p);
            ce_num(v, u);
            *pp = bp;
            return 1;
        }
        char *end = NULL;
        unsigned long long u = strtoull(p, &end, 0);
        if (end == p) return 0;
        /* C integer suffixes (U, UL, ULL, L...) appear in assembly
         * immediates expanded from kernel headers (e.g. 0x0700a169U). */
        while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L')
            end++;
        if (isalnum((unsigned char)*end) || *end == '_')
            die_linef("junk after number '%.*s'", (int)(strcspn(p, " \t,)")), p);
        ce_num(v, (int64_t)u);
        *pp = end;
        return 1;
    }
    if (*p == '\'') {
        p++;
        int64_t ch = (unsigned char)*p++;
        if (ch == '\\' && *p) {
            char e = *p++;
            if (e == 'n') ch = '\n'; else if (e == 't') ch = '\t';
            else if (e == 'r') ch = '\r'; else if (e == '0') ch = 0; else ch = (unsigned char)e;
        }
        if (*p == '\'') p++;
        ce_num(v, ch);
        *pp = p;
        return 1;
    }
    if (isalpha((unsigned char)*p) || *p == '_' || *p == '.' || *p == '%') {
        char nm[128];
        size_t ni = 0;
        if (*p == '%' && ni + 1U < sizeof(nm)) nm[ni++] = *p++;
        while (isalnum((unsigned char)*p) || *p == '_' || *p == '.' || *p == '$') {
            if (ni + 1U >= sizeof(nm)) return 0;
            nm[ni++] = *p++;
        }
        if (ni == 0) return 0;
        nm[ni] = '\0';
        struct equate *e = (nm[0] == '%') ? NULL : equate_find(nm);
        if (e != NULL) {
            if (e->is_reg) {
                ce_num(v, 0);
                v->has_sym = 1;
                snprintf(v->sym, sizeof(v->sym), "%s", e->reg ? e->reg : "");
            } else {
                ce_num(v, e->val);
            }
        } else if (ce_asm_mode) {
            int64_t val = 0;
            if (strcmp(nm, ".") == 0) {
                val = (int64_t)secs[cur_sec].len;
            } else {
                int found = 0;
                for (size_t i = 0; i < nsym; i++) {
                    if (strcmp(syms[i].name, nm) == 0) {
                        if (syms[i].sec >= 0 || syms[i].sec == -3) {
                            val = (int64_t)syms[i].val;
                            found = 1;
                        }
                        break;
                    }
                }
                (void)found;
            }
            ce_num(v, val);
        } else {
            ce_num(v, 0);
            v->has_sym = 1;
            snprintf(v->sym, sizeof(v->sym), "%s", nm);
        }
        *pp = p;
        return 1;
    }
    return 0;
}

static int ce_parse_mul(const char **pp, struct ce_value *v)
{
    if (!ce_parse_primary(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        char op[3] = {0,0,0};
        if (*p == '*' || *p == '/' || *p == '%') { op[0] = *p++; }
        else break;
        struct ce_value rhs;
        if (!ce_parse_primary(&p, &rhs)) return 0;
        if (!ce_apply(op, v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_add(const char **pp, struct ce_value *v)
{
    if (!ce_parse_mul(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        char op[3] = {0,0,0};
        if ((*p == '+' || *p == '-')) { op[0] = *p++; }
        else break;
        struct ce_value rhs;
        if (!ce_parse_mul(&p, &rhs)) return 0;
        if (!ce_apply(op, v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_shift(const char **pp, struct ce_value *v)
{
    if (!ce_parse_add(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        char op[3] = {0,0,0};
        if ((p[0] == '<' && p[1] == '<') || (p[0] == '>' && p[1] == '>')) {
            op[0] = p[0]; op[1] = p[1]; p += 2;
        } else break;
        struct ce_value rhs;
        if (!ce_parse_add(&p, &rhs)) return 0;
        if (!ce_apply(op, v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_rel(const char **pp, struct ce_value *v)
{
    if (!ce_parse_shift(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        char op[3] = {0,0,0};
        if ((p[0] == '<' || p[0] == '>') && p[1] == '=') { op[0]=p[0]; op[1]='='; p+=2; }
        else if ((p[0] == '<' || p[0] == '>') && p[1] != p[0]) { op[0]=p[0]; p++; }
        else break;
        struct ce_value rhs;
        if (!ce_parse_shift(&p, &rhs)) return 0;
        if (!ce_apply(op, v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_eq(const char **pp, struct ce_value *v)
{
    if (!ce_parse_rel(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        char op[3] = {0,0,0};
        if ((p[0] == '=' && p[1] == '=') || (p[0] == '!' && p[1] == '=')) { op[0]=p[0]; op[1]='='; p+=2; }
        else break;
        struct ce_value rhs;
        if (!ce_parse_rel(&p, &rhs)) return 0;
        if (!ce_apply(op, v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_bitand(const char **pp, struct ce_value *v)
{
    if (!ce_parse_eq(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        if (*p != '&' || p[1] == '&') break;
        p++;
        struct ce_value rhs;
        if (!ce_parse_eq(&p, &rhs)) return 0;
        if (!ce_apply("&", v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_bitxor(const char **pp, struct ce_value *v)
{
    if (!ce_parse_bitand(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        if (*p != '^') break;
        p++;
        struct ce_value rhs;
        if (!ce_parse_bitand(&p, &rhs)) return 0;
        if (!ce_apply("^", v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_bitor(const char **pp, struct ce_value *v)
{
    if (!ce_parse_bitxor(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        if (*p != '|' || p[1] == '|') break;
        p++;
        struct ce_value rhs;
        if (!ce_parse_bitxor(&p, &rhs)) return 0;
        if (!ce_apply("|", v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_logand(const char **pp, struct ce_value *v)
{
    if (!ce_parse_bitor(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        if (!(p[0] == '&' && p[1] == '&')) break;
        p += 2;
        struct ce_value rhs;
        if (!ce_parse_bitor(&p, &rhs)) return 0;
        if (!ce_apply("&&", v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int ce_parse_expr(const char **pp, struct ce_value *v)
{
    if (!ce_parse_logand(pp, v)) return 0;
    for (;;) {
        ce_skip(pp);
        const char *p = *pp;
        if (!(p[0] == '|' && p[1] == '|')) break;
        p += 2;
        struct ce_value rhs;
        if (!ce_parse_logand(&p, &rhs)) return 0;
        if (!ce_apply("||", v, &rhs)) return 0;
        *pp = p;
    }
    return 1;
}

static int eval_cond_ok(const char *expr, int64_t *out)
{
    struct ce_value v;
    const char *p = expr;
    if (!ce_parse_expr(&p, &v)) return 0;
    ce_skip(&p);
    if (*p != '\0') return 0;
    if (v.has_sym) return 0;
    *out = v.num;
    return 1;
}

/* Evaluate a directive expression using current section/label offsets.
   Returns 1 and sets *out; stops at comma/end/NUL and stores end pointer. */
static int dir_eval_expr(const char *expr, const char **endp, int64_t *out)
{
    struct ce_value v;
    const char *p = expr;
    ce_asm_mode = 1;
    int ok = ce_parse_expr(&p, &v);
    ce_asm_mode = 0;
    ce_skip(&p);
    if (!ok || v.has_sym) return 0;
    *out = v.num;
    if (endp != NULL) *endp = p;
    return 1;
}

/* Resolve a sym[-sym2]+num expression when both symbols are defined
   in the same section in this file (or are the current location '.').
   Returns 1 and *out on success. */
static int lookup_expr_sym(const char *name, int *sec, int64_t *val)
{
    if (strcmp(name, ".") == 0) {
        *sec = cur_sec;
        *val = (int64_t)secs[cur_sec].len;
        return 1;
    }
    for (size_t i = 0; i < nsym; i++) {
        if (strcmp(syms[i].name, name) == 0) {
            if (syms[i].sec < 0 && syms[i].sec != -3) return 0;
            *sec = syms[i].sec;
            *val = (int64_t)syms[i].val;
            return 1;
        }
    }
    return 0;
}

static int expr_try_resolve_diff(const struct expr_val *ev, int64_t *out)
{
    if (!ev->has_sym2) return 0;
    int sec2 = -1, sec1 = -1;
    int64_t v2 = 0, v1 = 0;
    if (!lookup_expr_sym(ev->sym2, &sec2, &v2)) return 0;
    if (ev->has_sym) {
        if (!lookup_expr_sym(ev->sym, &sec1, &v1)) return 0;
        if (sec1 != sec2) return 0;
        *out = v1 - v2 + ev->num;
    } else {
        *out = ev->num - v2;
    }
    return 1;
}

static int64_t resolve_local_ref(const struct expr_val *ev, int *out_sec,
                                 uint64_t *out_off);

static int resolve_local_slot(const struct expr_val *ev, int secondary,
                              int *out_sec, uint64_t *out_off)
{
    struct expr_val tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (!secondary) {
        if (ev->is_local_ref == 0) return 0;
        tmp.is_local_ref = ev->is_local_ref;
        tmp.local_num = ev->local_num;
    } else {
        if (ev->is_local_ref2 == 0) return 0;
        tmp.is_local_ref = ev->is_local_ref2;
        tmp.local_num = ev->local_num2;
    }
    return resolve_local_ref(&tmp, out_sec, out_off);
}

/* Emit a fixed-width absolute expression field (data word, immediate,
   base-relative displacement).  Same-section differences fold to a
   constant; cross-section A - B (where B is in the current section)
   becomes a PC-relative relocation whose addend compensates for the
   field offset, matching GAS. */
static void emit_abs_field(const struct expr_val *ev, int width,
                           uint32_t abs_type, uint32_t pc_type, int64_t field_off)
{
    if (ev->reloc == 2)
        die_line("@gotpcrel is only valid as sym@gotpcrel(%rip)");
    if (cur_pass == 1) {
        for (int i = 0; i < width; i++) emit_byte(0);
        return;
    }
    int resolved = 0;
    int64_t cval = 0;

    if (!ev->has_sym && !ev->has_sym2 && ev->is_local_ref == 0 &&
        ev->is_local_ref2 == 0) {
        cval = ev->num;
        resolved = 1;
    }

    /* primary local label, optionally minus a symbol */
    if (!resolved && ev->is_local_ref != 0 && ev->is_local_ref2 == 0 &&
        !ev->has_sym) {
        int sL = 0; uint64_t oL = 0;
        if (!resolve_local_slot(ev, 0, &sL, &oL))
            die_line("undefined local label in expression");
        if (!ev->has_sym2) {
            int sidx = get_local_sym(sL, oL);
            uint32_t rt = abs_type ? abs_type : abs_reloc_type_for(width);
            if (rt == 0) die_line("unsupported absolute relocation width");
            add_reloc(sidx, rt, ev->num);
            emit_reloc_field(width, ev->num);
            return;
        }
        int sB = 0; int64_t vB = 0;
        if (lookup_expr_sym(ev->sym2, &sB, &vB)) {
            if (sB == sL) {
                cval = (int64_t)oL - vB + ev->num;
                resolved = 1;
            } else if (sB == cur_sec) {
                int sidx = get_local_sym(sL, oL);
                uint32_t rt = pc_type ? pc_type : pc_reloc_type_for(width);
                if (rt == 0) die_line("unsupported PC relocation width");
                int64_t add = field_off - vB + ev->num;
                add_reloc(sidx, rt, add);
                emit_reloc_field(width, add);
                return;
            }
        }
        if (!resolved) die_line("cannot resolve local-symbol difference");
    }

    /* A - secondary local label */
    if (!resolved && ev->has_sym && !ev->has_sym2 && ev->is_local_ref == 0 &&
        ev->is_local_ref2 != 0) {
        int sB = 0; uint64_t oB = 0;
        if (!resolve_local_slot(ev, 1, &sB, &oB))
            die_line("undefined local label in expression");
        int sA = 0; int64_t vA = 0;
        int adef = lookup_expr_sym(ev->sym, &sA, &vA);
        if (adef && sA == sB) {
            cval = vA - (int64_t)oB + ev->num;
            resolved = 1;
        } else if (sB == cur_sec) {
            int sidx = find_or_add_sym(ev->sym);
            uint32_t rt = pc_type ? pc_type : pc_reloc_type_for(width);
            if (rt == 0) die_line("unsupported PC relocation width");
            int64_t add = field_off - (int64_t)oB + ev->num;
            add_reloc(sidx, rt, add);
            emit_reloc_field(width, add);
            return;
        }
        if (!resolved) die_line("cannot resolve symbol-local difference");
    }

    /* A - B with two named symbols */
    if (!resolved && ev->has_sym && ev->has_sym2 && ev->is_local_ref == 0 &&
        ev->is_local_ref2 == 0) {
        int sA = 0, sB = 0; int64_t vA = 0, vB = 0;
        int adef = lookup_expr_sym(ev->sym, &sA, &vA);
        int bdef = lookup_expr_sym(ev->sym2, &sB, &vB);
        if (adef && bdef && sA == sB) {
            cval = vA - vB + ev->num;
            resolved = 1;
        } else if (bdef && sB == cur_sec) {
            int sidx = find_or_add_sym(ev->sym);
            uint32_t rt = pc_type ? pc_type : pc_reloc_type_for(width);
            if (rt == 0) die_line("unsupported PC relocation width");
            int64_t add = field_off - vB + ev->num;
            add_reloc(sidx, rt, add);
            emit_reloc_field(width, add);
            return;
        }
        if (!resolved) die_line("cannot resolve symbol difference");
    }

    /* local1 - local2 */
    if (!resolved && ev->is_local_ref != 0 && ev->is_local_ref2 != 0 &&
        !ev->has_sym && !ev->has_sym2) {
        int s1 = 0, s2 = 0; uint64_t o1 = 0, o2 = 0;
        if (!resolve_local_slot(ev, 0, &s1, &o1) ||
            !resolve_local_slot(ev, 1, &s2, &o2) || s1 != s2)
            die_line("cannot resolve local-local difference");
        cval = (int64_t)o1 - (int64_t)o2 + ev->num;
        resolved = 1;
    }

    /* Plain absolute symbol reference */
    if (!resolved && ev->has_sym && !ev->has_sym2 && ev->is_local_ref == 0 &&
        ev->is_local_ref2 == 0) {
        int sidx = find_or_add_sym(ev->sym);
        uint32_t rt = abs_type ? abs_type : abs_reloc_type_for(width);
        if (rt == 0) die_line("unsupported absolute relocation width");
        add_reloc(sidx, rt, ev->num);
        emit_reloc_field(width, ev->num);
        return;
    }

    if (!resolved) die_line("unresolved expression in field");
    emit_val_bytes(width, (uint64_t)cval);
}

static int try_resolve_abs_const(const struct expr_val *ev, int64_t *out)
{
    if (!ev->has_sym && !ev->has_sym2 && ev->is_local_ref == 0 &&
        ev->is_local_ref2 == 0) {
        *out = ev->num;
        return 1;
    }
    if (ev->is_local_ref != 0 && ev->is_local_ref2 == 0 && !ev->has_sym) {
        if (!ev->has_sym2) return 0;
        int sL = 0; uint64_t oL = 0;
        if (!resolve_local_slot(ev, 0, &sL, &oL)) return 0;
        int sB = 0; int64_t vB = 0;
        if (!lookup_expr_sym(ev->sym2, &sB, &vB) || sB != sL) return 0;
        *out = (int64_t)oL - vB + ev->num;
        return 1;
    }
    if (ev->has_sym && !ev->has_sym2 && ev->is_local_ref == 0 &&
        ev->is_local_ref2 != 0) {
        int sB = 0; uint64_t oB = 0;
        if (!resolve_local_slot(ev, 1, &sB, &oB)) return 0;
        int sA = 0; int64_t vA = 0;
        if (!lookup_expr_sym(ev->sym, &sA, &vA) || sA != sB) return 0;
        *out = vA - (int64_t)oB + ev->num;
        return 1;
    }
    if (ev->has_sym && ev->has_sym2 && ev->is_local_ref == 0 &&
        ev->is_local_ref2 == 0) {
        int sA = 0, sB = 0; int64_t vA = 0, vB = 0;
        if (!lookup_expr_sym(ev->sym, &sA, &vA)) return 0;
        if (!lookup_expr_sym(ev->sym2, &sB, &vB) || sA != sB) return 0;
        *out = vA - vB + ev->num;
        return 1;
    }
    if (ev->is_local_ref != 0 && ev->is_local_ref2 != 0 && !ev->has_sym &&
        !ev->has_sym2) {
        int s1 = 0, s2 = 0; uint64_t o1 = 0, o2 = 0;
        if (!resolve_local_slot(ev, 0, &s1, &o1)) return 0;
        if (!resolve_local_slot(ev, 1, &s2, &o2) || s1 != s2) return 0;
        *out = (int64_t)o1 - (int64_t)o2 + ev->num;
        return 1;
    }
    return 0;
}

static void emit_expr32(const struct expr_val *ev, uint32_t reloc_type)
{
    emit_abs_field(ev, 4, reloc_type, pc_reloc_type_for(4),
                   (int64_t)secs[cur_sec].len);
}

static int64_t resolve_local_ref(const struct expr_val *ev, int *out_sec, uint64_t *out_off)
{
    uint64_t cur_off = secs[cur_sec].len;
    if (!opt_riscv && cur_pass == 2) {
        if (ev->is_local_ref > 0) {
            for (size_t i = llbl_seq; i < nllbl; i++) {
                if (llbls[i].num == ev->local_num) {
                    *out_sec = llbls[i].sec; *out_off = llbls[i].off; return 1;
                }
            }
        } else if (ev->is_local_ref < 0) {
            for (size_t i = llbl_seq; i > 0; i--) {
                if (llbls[i-1].num == ev->local_num) {
                    *out_sec = llbls[i-1].sec; *out_off = llbls[i-1].off; return 1;
                }
            }
        }
        return 0;
    }
    if (ev->is_local_ref > 0) {
        for (size_t i = 0; i < nllbl; i++) {
            if (llbls[i].num == ev->local_num && llbls[i].sec == cur_sec &&
                llbls[i].off >= cur_off) {
                *out_sec = llbls[i].sec;
                *out_off = llbls[i].off;
                return 1;
            }
        }
    } else if (ev->is_local_ref < 0) {
        for (size_t i = nllbl; i > 0; i--) {
            if (llbls[i - 1U].num == ev->local_num && llbls[i - 1U].sec == cur_sec &&
                llbls[i - 1U].off <= cur_off) {
                *out_sec = llbls[i - 1U].sec;
                *out_off = llbls[i - 1U].off;
                return 1;
            }
        }
    }
    return 0;
}

static int parse_reg_tok(const char **pp, int *id, enum reg_sz *sz,
                         int *is_rip, int *is_xmm, int *vec_l)
{
    const char *p = *pp;
    if (*p != '%') return 0;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    char buf[16];
    size_t i = 0;
    while (isalnum((unsigned char)*p) && i + 1U < sizeof(buf)) {
        buf[i++] = (char)tolower((unsigned char)*p++);
    }
    buf[i] = '\0';
    if (!lookup_reg(buf, id, sz, is_rip, is_xmm, vec_l)) return 0;
    *pp = p;
    return 1;
}

static int parse_any_reg(const char **pp, int *id, enum reg_sz *sz,
                         int *is_rip, int *is_xmm, int *vec_l)
{
    const char *p = *pp;
    if (*p == '%') {
        return parse_reg_tok(pp, id, sz, is_rip, is_xmm, vec_l);
    }
    if (!(isalpha((unsigned char)*p) || *p == '_' || *p == '.')) return 0;
    const char *st = p;
    while (isalnum((unsigned char)*p) || *p == '_' || *p == '.') p++;
    size_t nl = (size_t)(p - st);
    for (size_t i = 0; i < nequates; i++) {
        if (equates[i].is_reg && strlen(equates[i].name) == nl &&
            strncmp(equates[i].name, st, nl) == 0) {
            const char *rp = equates[i].reg ? equates[i].reg : "%rax";
            int ok = parse_reg_tok(&rp, id, sz, is_rip, is_xmm, vec_l);
            if (!ok) return 0;
            *pp = p;
            return 1;
        }
    }
    return 0;
}

static void parse_operand(const char *str, struct operand *op)
{
    memset(op, 0, sizeof(*op));
    op->scale = 1;
    const char *p = str;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0') return;

    if (*p == '*') {
        op->indirect = 1;
        p++;
        while (*p == ' ' || *p == '\t') p++;
    }

    if (*p == '$') {
        op->kind = OP_IMM;
        p++;
        if (!parse_expr(&p, &op->expr)) die_line("bad immediate operand");
        return;
    }

    if (!(*p == '%')) {
        int aid = 0, arip = 0, axmm = 0, avl = 0;
        enum reg_sz asz = RSZ_NONE;
        const char *ap = p;
        if (parse_any_reg(&ap, &aid, &asz, &arip, &axmm, &avl) && !arip) {
            while (*ap == ' ' || *ap == '\t') ap++;
            if (*ap == '\0') {
                op->kind = OP_REG;
                op->reg = aid;
                op->is_xmm = axmm;
                op->vec_l = avl;
                op->reg_sz = asz;
                return;
            }
        }
    }
    if (*p == '%') {
        static const char *const segabs[6] = {
            "%es:", "%cs:", "%ss:", "%ds:", "%fs:", "%gs:"
        };
        static const char *const segreg[6] = {
            "%es", "%cs", "%ss", "%ds", "%fs", "%gs"
        };
        int matched = 0;
        for (int si = 0; si < 6 && !matched; si++) {
            if (strncmp(p, segabs[si], 4) == 0) {
                struct operand segop;
                parse_operand(p + 4, &segop);
                if (segop.kind != OP_MEM)
                    die_line("segment override requires memory operand");
                *op = segop;
                op->kind = OP_MEM;
                op->special = 1;
                op->special_num = si;
                return;
            }
        }
        if (p[1] == 's' && p[2] == 't') {
            int stn = 0;
            if (p[3] == '\0') {
                stn = 0;
            } else if (p[3] == '(' && p[4] >= '0' && p[4] <= '7' &&
                       p[5] == ')' && p[6] == '\0') {
                stn = p[4] - '0';
            } else {
                stn = -1;
            }
            if (stn >= 0) {
                op->kind = OP_REG;
                op->special = 6; /* x87 stack register %st(n) */
                op->special_num = stn;
                op->reg_sz = RSZ_64;
                return;
            }
        }
        if (p[1] == 'c' && p[2] == 'r' && isdigit((unsigned char)p[3]) &&
            !isalnum((unsigned char)p[4])) {
            op->kind = OP_REG;
            op->special = 2;
            op->special_num = p[3] - '0';
            op->reg_sz = x86_mode() == 64 ? RSZ_64 : RSZ_32;
            return;
        }
        if (p[1] == 'd' && (p[2] == 'b' || p[2] == 'r') &&
            p[3] >= '0' && p[3] <= '7' && !isalnum((unsigned char)p[4])) {
            op->kind = OP_REG;
            op->special = 4; /* debug register */
            op->special_num = p[3] - '0';
            op->reg_sz = x86_mode() == 64 ? RSZ_64 : RSZ_32;
            return;
        }
        if (p[1] == 't' && p[2] == 'r' && p[3] >= '0' && p[3] <= '7' &&
            !isalnum((unsigned char)p[4])) {
            op->kind = OP_REG;
            op->special = 5; /* test register */
            op->special_num = p[3] - '0';
            op->reg_sz = x86_mode() == 64 ? RSZ_64 : RSZ_32;
            return;
        }
        for (int si = 0; si < 6 && !matched; si++) {
            if (strncmp(p, segreg[si], 3) == 0 &&
                !isalnum((unsigned char)p[3]) && p[3] != ':') {
                op->kind = OP_REG;
                op->special = 3;
                op->special_num = si;
                op->reg_sz = RSZ_16;
                matched = 1;
            }
        }
        if (matched) return;
        int id = 0, is_rip = 0;
        enum reg_sz sz = RSZ_NONE;
        int is_xmm = 0, vec_l = 0;
        if (!parse_reg_tok(&p, &id, &sz, &is_rip, &is_xmm, &vec_l) || is_rip) {
            die_line("bad register operand");
        }
        op->kind   = OP_REG;
        op->reg    = id;
        op->is_xmm = is_xmm;
        op->vec_l  = vec_l;
        op->reg_sz = sz;
        return;
    }

    op->kind = OP_MEM;
    if (*p == '(') {
        /* `(expr)` with no register/comma inside the first paren group
           is a displacement expression, not a base register form; it
           may be followed by `(base[,index])`. */
        int depth = 0;
        int has_reg_or_comma = 0;
        for (const char *q = p; *q != '\0'; q++) {
            if (*q == '(') depth++;
            else if (*q == ')') {
                depth--;
                if (depth == 0) break;
            } else if (*q == '%' || *q == ',') {
                has_reg_or_comma = 1;
            }
        }
        if (!has_reg_or_comma) {
            /* A register equate may name the base without a `%`, as in
               `movdqa (TBL), %xmm9` where TBL = %r12; such a group is a
               base register, not a displacement. */
            const char *rp = p + 1;
            int rid = 0, rrip = 0, rxmm = 0, rvl = 0;
            enum reg_sz rsz = RSZ_NONE;
            while (*rp == ' ' || *rp == '\t') rp++;
            if (parse_any_reg(&rp, &rid, &rsz, &rrip, &rxmm, &rvl)) {
                while (*rp == ' ' || *rp == '\t') rp++;
                if (*rp == ')' || *rp == ',') has_reg_or_comma = 1;
            }
        }
        if (!has_reg_or_comma) {
            /* A parenthesised displacement may be followed by further
               arithmetic before the base register, as in the kernel's
               `(\i-32)*4(%rax)`; parse_expr() consumes the whole
               displacement expression, parens and all. */
            if (!parse_expr(&p, &op->expr)) { fprintf(stderr, "as:%d: bad memory operand '%s'\n", cur_line, str); exit(1); };
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '(') return;
            /* fall through to base/index parsing below, with the
               displacement already in op->expr */
            p++;
            while (*p == ' ' || *p == '\t') p++;
            {
                int id = 0, is_rip = 0, is_xmm = 0;
                enum reg_sz sz = RSZ_NONE;
                if (parse_any_reg(&p, &id, &sz, &is_rip, &is_xmm, NULL) && !is_xmm) {
                    op->has_base = 1;
                    op->base_reg = id;
                    op->base_sz = sz;
                    op->is_rip = is_rip;
                    while (*p == ' ' || *p == '\t') p++;
                }
            }
            if (*p == ',') {
                p++;
                while (*p == ' ' || *p == '\t') p++;
                {
                    int id = 0, is_rip = 0, is_xmm = 0;
                    enum reg_sz sz = RSZ_NONE;
                    if (parse_any_reg(&p, &id, &sz, &is_rip, &is_xmm, NULL) && !is_rip && !is_xmm) {
                        op->has_index = 1;
                        op->index_reg = id;
                        op->index_sz = sz;
                        while (*p == ' ' || *p == '\t') p++;
                    }
                }
                if (*p == ',') {
                    p++;
                    op->scale = (int)strtol(p, (char **)&p, 10);
                    if (op->scale != 1 && op->scale != 2 && op->scale != 4 && op->scale != 8) {
                        die_line("bad SIB scale");
                    }
                }
            }
            while (*p == ' ' || *p == '\t') p++;
            if (*p != ')') die_line("expected ')' in memory operand");
            return;
        }
    }
    if (*p != '(') {
        if (!parse_expr(&p, &op->expr)) { fprintf(stderr, "as:%d: bad memory operand '%s'\n", cur_line, str); exit(1); };
        while (*p == ' ' || *p == '\t') p++;
    }
    if (*p == '(') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        {
            int id = 0, is_rip = 0, is_xmm = 0;
            enum reg_sz sz = RSZ_NONE;
            if (parse_any_reg(&p, &id, &sz, &is_rip, &is_xmm, NULL) && !is_xmm) {
                op->has_base = 1;
                op->base_reg = id;
                op->base_sz = sz;
                op->is_rip   = is_rip;
                while (*p == ' ' || *p == '\t') p++;
            }
        }
        if (*p == ',') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            {
                int id = 0, is_rip = 0, is_xmm = 0;
                enum reg_sz sz = RSZ_NONE;
                if (parse_any_reg(&p, &id, &sz, &is_rip, &is_xmm, NULL) && !is_rip && !is_xmm) {
                    op->has_index = 1;
                    op->index_reg = id;
                    op->index_sz = sz;
                    while (*p == ' ' || *p == '\t') p++;
                }
            }
            if (*p == ',') {
                p++;
                op->scale = (int)strtol(p, (char **)&p, 10);
                if (op->scale != 1 && op->scale != 2 && op->scale != 4 && op->scale != 8) {
                    die_line("bad SIB scale");
                }
            }
        }
        while (*p == ' ' || *p == '\t') p++;
        if (*p != ')') die_line("expected ')' in memory operand");
    }
}

/* -------------------------------------------------------------------------
 * x86 / x86-64 Machine Instruction Encoder
 * ------------------------------------------------------------------------- */

static int x86_mode(void)
{
    if (code16_mode) return 16;
    if (code64_mode) return 64;
    if (code32_mode) return 32;
    return opt_64 ? 64 : 32;
}

static int x86_default_addr_size(void)
{
    int m = x86_mode();
    return m == 16 ? 16 : (m == 64 ? 64 : 32);
}

static int mem_addr_size(const struct operand *rm)
{
    if (rm == NULL || rm->kind != OP_MEM) return 0;
    if (rm->is_rip) return 64;
    if (rm->has_base || rm->has_index) {
        enum reg_sz b = rm->has_base ? rm->base_sz : RSZ_NONE;
        enum reg_sz i = rm->has_index ? rm->index_sz : RSZ_NONE;
        if (b == RSZ_64 || i == RSZ_64) return 64;
        if (b == RSZ_32 || i == RSZ_32) return 32;
        if (b == RSZ_16 || i == RSZ_16) return 16;
    }
    return x86_default_addr_size();
}

static int mem_needs_addr_prefix(const struct operand *rm)
{
    if (rm == NULL || rm->kind != OP_MEM) return 0;
    if (rm->is_rip) return 0;
    if (!rm->has_base && !rm->has_index) {
        /* Absolute addressing: 64-bit needs SIB only in 64-bit mode;
           default address size otherwise. */
        return 0;
    }
    return mem_addr_size(rm) != x86_default_addr_size();
}

/* Segment-override prefix (fs/gs/...) must be emitted for *every* memory
   encoder, including the SSE/VEX/EVEX and BMI* paths: GNU as emits it
   first, before the address-size and operand-size prefixes. */
static void emit_seg_prefix(const struct operand *rm)
{
    static const uint8_t seg_prefix[6] = { 0x26U, 0x2EU, 0x36U,
                                           0x3EU, 0x64U, 0x65U };
    if (rm != NULL && rm->kind == OP_MEM && rm->special == 1)
        emit_byte(seg_prefix[rm->special_num & 7]);
}

/* Canonical prefix group order shared by all memory encoders:
   [segment] [67 address size] [66 operand size] [REX].  GNU as emits
   the same order, so byte comparisons against it hold. */
static void emit_mem_prefixes(const struct operand *rm)
{
    emit_seg_prefix(rm);
    if (mem_needs_addr_prefix(rm)) emit_byte(0x67U);
}

static void emit_opsize_prefix(enum reg_sz sz)
{
    int m = x86_mode();
    if (m == 16) {
        if (sz == RSZ_32 || sz == RSZ_64) emit_byte(0x66U);
    } else {
        if (sz == RSZ_16) emit_byte(0x66U);
    }
}

static void emit_rex_if_needed(int w, int r, int x, int b, int force_rex)
{
    if (x86_mode() != 64) return;
    uint8_t rex = 0x40U;
    if (w) rex |= 0x08U;
    if (r & 8) rex |= 0x04U;
    if (x & 8) rex |= 0x02U;
    if (b & 8) rex |= 0x01U;
    if (rex != 0x40U || force_rex) {
        emit_byte(rex);
    }
}

/* EVEX compresses a disp8 by the tuple element size: the encoded byte is
   displacement / scale.  evex_emit() sets the scale (16 << vector length
   for the full-vector tuple forms it encodes) so emit_modrm_op() can pick
   the same disp8/disp32 GNU as picks.  0 means "not an EVEX operand". */
static int evex_disp_scale = 0;

static uint8_t sib_scale_bits(int scale)
{
    if (scale == 2) return 1U;
    if (scale == 4) return 2U;
    if (scale == 8) return 3U;
    return 0U;
}

static void emit_modrm_op(uint8_t reg_field, const struct operand *rm, int imm_follow)
{
    if (rm->kind == OP_REG) {
        emit_byte((uint8_t)(0xC0U | ((reg_field & 7U) << 3) | (rm->reg & 7U)));
        return;
    }
    if (rm->is_rip) {
        emit_byte((uint8_t)(0x05U | ((reg_field & 7U) << 3)));
        if (rm->expr.is_local_ref != 0) {
            /* Numeric local label reference from RIP-relative operand. */
            if (cur_pass == 2) {
                int tsec = 0;
                uint64_t toff = 0;
                if (!resolve_local_ref(&rm->expr, &tsec, &toff))
                    die_line("undefined numeric label");
                if (tsec == cur_sec) {
                    int64_t rel = (int64_t)toff -
                                  (int64_t)(secs[cur_sec].len + 4U + imm_follow) +
                                  rm->expr.num;
                    emit_le32((uint32_t)(int32_t)rel);
                } else {
                    int sidx = get_local_sym(tsec, toff);
                    int64_t addend = rm->expr.num - 4 - imm_follow;
                    add_reloc(sidx, opt_64 ? R_X86_64_PC32 : R_386_PC32, addend);
                    emit_le32(opt_64 ? 0U : (uint32_t)(int32_t)addend);
                }
            } else {
                emit_le32(0);
            }
        } else if (rm->expr.has_sym) {
            int sidx = find_or_add_sym(rm->expr.sym);
            if (rm->expr.reloc == 2) {
                /* sym@gotpcrel(%rip): the field holds
                   GOTslot(sym) + A - P with A = num-4-imm.  Cproc-Linux ld
                   materialises one GOT slot per (symbol, num) pair at
                   the tail of the RW segment holding S+num (num is
                   recoverable by ld only when imm_follow == 0, which
                   is the only form QBE/GAS emit for address loads). */
                if (!opt_64) die_line("@gotpcrel requires 64-bit");
                if (imm_follow != 0)
                    die_line("@gotpcrel with a trailing immediate is unsupported");
                if (rm->expr.has_sym2)
                    die_line("@gotpcrel on a symbol difference is unsupported");
                add_reloc(sidx, R_X86_64_GOTPCREL, rm->expr.num - 4);
                emit_le32(0);
            } else {
                int64_t addend = rm->expr.num - 4 - imm_follow;
                add_reloc(sidx, opt_64 ? R_X86_64_PC32 : R_386_PC32, addend);
                emit_le32(opt_64 ? 0U : (uint32_t)(int32_t)addend);
            }
        } else {
            if (rm->expr.reloc == 2) die_line("@gotpcrel without a symbol");
            emit_le32((uint32_t)(int32_t)rm->expr.num);
        }
        return;
    }
    if (rm->expr.reloc == 2) {
        die_line("@gotpcrel is only valid RIP-relative: sym@gotpcrel(%rip)");
    }
    if (!rm->has_base && !rm->has_index) {
        if (x86_mode() == 16) {
            /* 16-bit addressing: mod=00 r/m=110 disp16 */
            emit_byte((uint8_t)(((reg_field & 7U) << 3) | 6U));
            emit_data_expr(&rm->expr, 2);
        } else if (x86_mode() == 64) {
            emit_byte((uint8_t)(0x04U | ((reg_field & 7U) << 3)));
            emit_byte(0x25U);
            emit_expr32(&rm->expr, R_X86_64_32S);
        } else {
            emit_byte((uint8_t)(0x05U | ((reg_field & 7U) << 3)));
            emit_expr32(&rm->expr, R_386_32);
        }
        return;
    }

    int asz = (rm->has_base || rm->has_index) ? mem_addr_size(rm)
                                               : x86_default_addr_size();
    if (asz == 16 && x86_mode() != 64) {
        /* 16-bit addressing modes (16-bit code or 0x67 override):
           r/m 0=[bx+si] 1=[bx+di] 2=[bp+si] 3=[bp+di]
               4=[si] 5=[di] 6=[bp] 7=[bx]; displacements are 8/16-bit. */
        int r1 = -1, r2 = -1;
        if (rm->has_base) r1 = rm->base_reg;
        if (rm->has_index) {
            if (r2 < 0) r2 = r1;
            r1 = rm->index_reg;
        }
        if (r1 >= 8 || r2 >= 8) die_line("bad 16-bit address register");
        if (rm->has_base && rm->base_sz != RSZ_16)
            die_line("mixed address sizes in 16-bit addressing");
        if (rm->has_index && rm->index_sz != RSZ_16)
            die_line("mixed address sizes in 16-bit addressing");
        if (r1 >= 0 && r2 >= 0 && rm->scale != 1)
            die_line("scale not valid in 16-bit addressing");
        uint8_t rm_bits = 0;
        int bp_used = 0;
        if (r1 < 0 && r2 < 0) {
            die_line("missing 16-bit base/index register");
        } else if (r2 < 0) {
            switch (r1) {
            case 3: rm_bits = 7; break;             /* bx */
            case 5: rm_bits = 6; bp_used = 1; break;/* bp */
            case 6: rm_bits = 4; break;             /* si */
            case 7: rm_bits = 5; break;             /* di */
            case 4: /* sp cannot be used in 16-bit addressing */ break;
            default: break;
            }
            if (r1 == 3 || r1 == 5 || r1 == 6 || r1 == 7) {
                /* mapped above */
            } else die_line("bad 16-bit base register");
        } else {
            int a = r1, b = r2;
            if (a > b) { int t = a; a = b; b = t; }
            if (a == 3 && b == 6) rm_bits = 0;        /* bx+si */
            else if (a == 3 && b == 7) rm_bits = 1;   /* bx+di */
            else if (a == 5 && b == 6) { rm_bits = 2; bp_used = 1; }
            else if (a == 5 && b == 7) { rm_bits = 3; bp_used = 1; }
            else die_line("bad 16-bit base/index combination");
        }
        int has_sym = rm->expr.has_sym || rm->expr.has_sym2 ||
                      rm->expr.is_local_ref != 0 || rm->expr.is_local_ref2 != 0;
        uint8_t mod = 0;
        int disp_sz = 0;
        if (has_sym) {
            mod = 2; disp_sz = 2;
        } else if (rm->expr.num == 0 && (!bp_used || rm->has_index || rm->has_base)) {
            /* bp alone needs an explicit disp8=0; bp with index and no
               displacement also uses mod=00 (rm 2/3) which is valid. */
            if (bp_used && r2 < 0) { mod = 1; disp_sz = 1; }
            else { mod = 0; disp_sz = 0; }
        } else if (rm->expr.num >= -128 && rm->expr.num <= 127 &&
                   !bp_used) {
            mod = 1; disp_sz = 1;
        } else if (rm->expr.num >= -128 && rm->expr.num <= 127 && bp_used) {
            mod = 1; disp_sz = 1;
        } else {
            mod = 2; disp_sz = 2;
        }
        /* bp alone with zero displacement needs mod=01 disp8=0 */
        if (bp_used && r2 < 0 && mod == 0) { mod = 1; disp_sz = 1; }
        /* bp+index with zero displacement uses mod=00 rm=2/3, valid */
        emit_byte((uint8_t)((mod << 6) | ((reg_field & 7U) << 3) | rm_bits));
        if (disp_sz == 1) {
            emit_byte((uint8_t)(int8_t)rm->expr.num);
        } else if (disp_sz == 2) {
            if (has_sym) {
                emit_abs_field(&rm->expr, 2,
                               opt_64 ? R_X86_64_16 : R_386_16,
                               pc_reloc_type_for(2),
                               (int64_t)secs[cur_sec].len);
            } else {
                emit_le16((uint16_t)rm->expr.num);
            }
        }
        return;
    }

    int base  = rm->has_base ? rm->base_reg : 5;
    int index = rm->has_index ? rm->index_reg : 4;
    int need_sib = rm->has_index || ((base & 7) == 4) || !rm->has_base;

    int dscale = evex_disp_scale;
    uint8_t mod = 0;
    int disp_sz = 0;
    if (!rm->has_base) {
        mod = 0;
        disp_sz = 4;
    } else if (rm->expr.has_sym || rm->expr.has_sym2 ||
               rm->expr.is_local_ref || rm->expr.is_local_ref2) {
        mod = 2;
        disp_sz = 4;
    } else if (dscale > 0) {
        int64_t q = rm->expr.num / dscale;
        if (rm->expr.num == 0 && (base & 7) != 5) {
            mod = 0;
            disp_sz = 0;
        } else if (rm->expr.num % dscale == 0 && q >= -128 && q <= 127) {
            mod = 1;
            disp_sz = 1;
        } else {
            mod = 2;
            disp_sz = 4;
        }
    } else if (rm->expr.num < -128 || rm->expr.num > 127) {
        mod = 2;
        disp_sz = 4;
    } else if (rm->expr.num != 0 || (base & 7) == 5) {
        mod = 1;
        disp_sz = 1;
    } else {
        mod = 0;
        disp_sz = 0;
    }

    uint8_t rm_bits = need_sib ? 4U : (uint8_t)(base & 7);
    emit_byte((uint8_t)((mod << 6) | ((reg_field & 7U) << 3) | rm_bits));
    if (need_sib) {
        uint8_t ss = sib_scale_bits(rm->scale);
        emit_byte((uint8_t)((ss << 6) | ((index & 7U) << 3) | (base & 7U)));
    }
    if (disp_sz == 1) {
        emit_byte((uint8_t)(int8_t)(dscale > 0 ? rm->expr.num / dscale
                                              : rm->expr.num));
    } else if (disp_sz == 4) {
        emit_abs_field(&rm->expr, 4,
                       x86_mode() == 64 ? R_X86_64_32S : R_386_32,
                       pc_reloc_type_for(4), (int64_t)secs[cur_sec].len);
    }
}

static void emit_prefix_and_rex(enum reg_sz sz, int reg_r, const struct operand *rm, int byte_op)
{
    emit_mem_prefixes(rm);
    emit_opsize_prefix(sz);
    if (x86_mode() != 64) return;
    int w = (sz == RSZ_64);
    int r = reg_r;
    int x = (rm->kind == OP_MEM && rm->has_index) ? rm->index_reg : 0;
    int b = (rm->kind == OP_REG) ? rm->reg :
            (rm->kind == OP_MEM && rm->has_base && !rm->is_rip) ? rm->base_reg : 0;
    int force = 0;
    if (byte_op) {
        if (reg_r >= 4 && reg_r <= 7) force = 1;
        if (rm->kind == OP_REG && rm->reg >= 4 && rm->reg <= 7) force = 1;
    }
    emit_rex_if_needed(w, r, x, b, force);
}

static void emit_movx_prefix(enum reg_sz dsz, int dst_reg,
                             const struct operand *src)
{
    emit_mem_prefixes(src);
    emit_opsize_prefix(dsz);
    if (x86_mode() != 64) return;
    int w = (dsz == RSZ_64);
    int x = (src->kind == OP_MEM && src->has_index) ? src->index_reg : 0;
    int b = (src->kind == OP_REG) ? src->reg :
            (src->kind == OP_MEM && src->has_base && !src->is_rip)
                ? src->base_reg : 0;
    int force = 0;
    if (src->kind == OP_REG && src->reg_sz == RSZ_8 &&
        src->reg >= 4 && src->reg <= 7)
        force = 1;
    emit_rex_if_needed(w, dst_reg, x, b, force);
}

static enum reg_sz infer_sz(char suffix, const struct operand *a, const struct operand *b)
{
    if (suffix == 'b') return RSZ_8;
    if (suffix == 'w') return RSZ_16;
    if (suffix == 'l') return RSZ_32;
    if (suffix == 'q') return RSZ_64;
    if (a && a->kind == OP_REG) return a->reg_sz;
    if (b && b->kind == OP_REG) return b->reg_sz;
    int m = x86_mode();
    return m == 16 ? RSZ_16 : (m == 64 ? RSZ_64 : RSZ_32);
}

/* -------------------------------------------------------------------------
 * SSE/SSE2/SSSE3/SSE4.1, AVX/AVX2 (VEX), AVX-512VL (EVEX) and BMI2.
 *
 * Two groups of instructions live here:
 *
 *  1. The QBE amd64 backend's xmm set, emitted for ordinary C code:
 *     movaps/movups/movapd/movupd, movss/movsd, add/sub/mul/div{ss,sd},
 *     min/max{ss,sd}, xorps/xorpd, andps/andpd, orps/orpd, ucomiss/ucomisd,
 *     comiss/comisd, cvtss2sd, cvtsd2ss, cvtsi2{ss,sd},
 *     cvtt/cvt{ss,sd}2si{l,q} and movd/movq GP<->xmm moves.
 *
 *  2. The x86 kernel's SIMD primitives (arch/x86/crypto and lib/crypto
 *     `.S` files), which need the SSE2 packed-integer ALU, the
 *     SSSE3/SSE4.1 shuffles, the SHA extensions, AVX/AVX2 ymm forms
 *     (VEX), BMI2 rorx, and the AVX-512VL forms used by blake2s-core.S
 *     (EVEX: vprord/vprold, vpternlogd, vpermi2d).
 *
 * Operand order is AT&T (src, dst).  Legacy encodings put the destination
 * in the ModRM REG field for load-like forms.  VEX/EVEX three-operand
 * forms are written (src2, src1, dst): src1 travels in the (inverted)
 * vvvv field, src2 is the ModRM r/m operand, dst is ModRM REG -- except
 * for the shift/rotate group opcodes (VEX 0F 71/72/73, EVEX vprord/vprold
 * 0F 72), where ModRM REG is the opcode extension and the destination
 * travels in vvvv.  Prefixes: none = packed single, 66 = packed double /
 * integer SSE, F2 = double scalar, F3 = single scalar; the same values are
 * reused as the VEX/EVEX `pp` field.
 *
 * ymm registers (vec_l = 1) are only accepted by the VEX/EVEX paths: the
 * legacy paths reject them rather than silently dropping the upper half.
 * ------------------------------------------------------------------------- */

enum { VPFX_NONE = 0, VPFX_66 = 1, VPFX_F3 = 2, VPFX_F2 = 3 };
enum { VMAP_0F = 1, VMAP_0F38 = 2, VMAP_0F3A = 3 };

static int vec_pfx_byte(int pfx)
{
    if (pfx == VPFX_66) return 0x66;
    if (pfx == VPFX_F3) return 0xF3;
    if (pfx == VPFX_F2) return 0xF2;
    return 0;
}

static void emit_sse_rex(int w, int regf, const struct operand *rm)
{
    if (x86_mode() != 64) return;
    int x = (rm->kind == OP_MEM && rm->has_index) ? rm->index_reg : 0;
    int b = (rm->kind == OP_REG) ? rm->reg :
            (rm->kind == OP_MEM && rm->has_base && !rm->is_rip) ? rm->base_reg : 0;
    emit_rex_if_needed(w, regf, x, b, 0);
}

static void sse_check32(int id)
{
    if (x86_mode() != 64 && id > 7) die_line("xmm8..15 require 64-bit mode");
}

/* Legacy encoding: [seg] [67] [66/F2/F3] [REX] 0F [38|3A] opc ModRM [imm] */
static void sse_emit(int pfx, int map, uint8_t opc, int regf,
                     const struct operand *rm, int imm_follow)
{
    int pb = vec_pfx_byte(pfx);
    sse_check32(regf);
    if (rm->kind == OP_REG) sse_check32(rm->reg);
    emit_mem_prefixes(rm);
    if (pb != 0) emit_byte((uint8_t)pb);
    emit_sse_rex(0, regf, rm);
    emit_byte(0x0FU);
    if (map == VMAP_0F38) emit_byte(0x38U);
    else if (map == VMAP_0F3A) emit_byte(0x3AU);
    emit_byte(opc);
    emit_modrm_op((uint8_t)regf, rm, imm_follow);
}

static void sse_ld(int prefix, int w, uint8_t opc, const struct operand *src, int regf)
{
    sse_check32(regf);
    if (src->kind == OP_REG) sse_check32(src->reg);
    emit_mem_prefixes(src);
    if (prefix != 0) emit_byte((uint8_t)prefix);
    emit_sse_rex(w, regf, src);
    emit_byte(0x0FU);
    emit_byte(opc);
    emit_modrm_op((uint8_t)regf, src, 0);
}

/* VEX encoding: [seg] [67] C5/C4 <prefix> opc ModRM [imm].
   map is VMAP_*; pfx is the VPFX_* value used as the pp field; l is the
   vector length (0 = 128/ xmm, 1 = 256/ ymm); vvvv is the src1 register
   (0xF when the form reserves vvvv). */
static void vex_emit(int pfx, int map, int w, int l, int vvvv, int regf,
                     const struct operand *rm, uint8_t opc, int imm_follow)
{
    sse_check32(regf);
    if (rm->kind == OP_REG) sse_check32(rm->reg);
    int r = (regf >> 3) & 1;
    int x = (rm->kind == OP_MEM && rm->has_index) ? (rm->index_reg >> 3) & 1 : 0;
    int b = (rm->kind == OP_REG) ? (rm->reg >> 3) & 1 :
            (rm->kind == OP_MEM && rm->has_base && !rm->is_rip)
                ? (rm->base_reg >> 3) & 1 : 0;
    emit_mem_prefixes(rm);
    if (map == VMAP_0F && !x && !b && !w) {
        emit_byte(0xC5U);
        emit_byte((uint8_t)(((r ^ 1) << 7) | ((~vvvv & 0xF) << 3) |
                            (l << 2) | pfx));
    } else {
        emit_byte(0xC4U);
        emit_byte((uint8_t)(((r ^ 1) << 7) | ((x ^ 1) << 6) |
                            ((b ^ 1) << 5) | map));
        emit_byte((uint8_t)((w << 7) | ((~vvvv & 0xF) << 3) |
                            (l << 2) | pfx));
    }
    emit_byte(opc);
    emit_modrm_op((uint8_t)regf, rm, imm_follow);
}

/* EVEX encoding: 62 P0 P1 P2 opc ModRM [imm].  Memory operands use the
   disp8 scaling of the full-vector tuple (see evex_disp_scale). */
static void evex_emit(int pfx, int map, int w, int l, int vvvv, int regf,
                      const struct operand *rm, uint8_t opc, int imm_follow)
{
    sse_check32(regf);
    if (rm->kind == OP_REG) sse_check32(rm->reg);
    if (rm->kind == OP_MEM && rm->has_index && rm->index_reg > 15)
        die_line("EVEX index register out of range");
    int r = (regf >> 3) & 1, rp = (regf >> 4) & 1;
    int x = (rm->kind == OP_MEM && rm->has_index) ? (rm->index_reg >> 3) & 1 :
            (rm->kind == OP_REG) ? (rm->reg >> 4) & 1 : 0;
    int b = (rm->kind == OP_REG) ? (rm->reg >> 3) & 1 :
            (rm->kind == OP_MEM && rm->has_base && !rm->is_rip)
                ? (rm->base_reg >> 3) & 1 : 0;
    emit_mem_prefixes(rm);
    emit_byte(0x62U);
    emit_byte((uint8_t)(((r ^ 1) << 7) | ((x ^ 1) << 6) | ((b ^ 1) << 5) |
                        ((rp ^ 1) << 4) | map));
    emit_byte((uint8_t)((w << 7) | ((~vvvv & 0xF) << 3) | 0x04U | pfx));
    emit_byte((uint8_t)(((l & 3) << 5) | (((~vvvv >> 4) & 1) << 3)));
    emit_byte(opc);
    if (rm->kind == OP_MEM) evex_disp_scale = 16 << (l & 3);
    emit_modrm_op((uint8_t)regf, rm, imm_follow);
    evex_disp_scale = 0;
}

/* Instruction table entry.  aux is the store opcode for VF_MOV and the
   ModRM /ext for the VF_SHF group forms; imm marks a trailing imm8. */
struct vec_op {
    const char *mn;
    uint8_t pfx;
    uint8_t map;
    uint8_t opc;
    uint8_t aux;
    uint8_t form;
    uint8_t imm;
    uint8_t evex;
    uint8_t wq;     /* VEX/EVEX.W: 1 = 64-bit element form (W1) */
};

enum {
    VF_MOV = 1,  /* (rm, reg) load / (reg, mem) store */
    VF_LD,       /* (rm, reg) */
    VF_LDI,      /* (imm, rm, reg) */
    VF_NDS,      /* (rm, vvvv, reg) [+imm first] */
    VF_SHF,      /* (imm, rm, dst) with dst in vvvv, ModRM /= aux */
    VF_EXTV,     /* (imm, ymm src, xmm/mem dst) */
    VF_RORX,     /* (imm, rm, GP reg) */
    VF_ZERO,     /* no operands */
    VF_VD        /* vmovd/vmovq GP/mem <-> vector */
};

struct shift_op {
    const char *mn;
    uint8_t grp;   /* 0F 71/72/73 group opcode */
    uint8_t ext;   /* ModRM /ext of the immediate form */
    uint8_t opc;   /* opcode of the variable-count form (0 = none) */
    uint8_t w;     /* VEX/EVEX.W (1 for the 64-bit element shifts) */
};

static const struct shift_op vec_shifts[] = {
    {"psllw", 0x71, 6, 0xF1, 0}, {"pslld", 0x72, 6, 0xF2, 0},
    {"psllq", 0x73, 6, 0xF3, 1}, {"psrlw", 0x71, 2, 0xD1, 0},
    {"psrld", 0x72, 2, 0xD2, 0}, {"psrlq", 0x73, 2, 0xD3, 1},
    {"psraw", 0x71, 4, 0xE1, 0}, {"psrad", 0x72, 4, 0xE2, 0},
    {"pslldq", 0x73, 7, 0, 0},   {"psrldq", 0x73, 3, 0, 0},
    {NULL, 0, 0, 0, 0}
};

/* Legacy-encoded packed integer / SSSE3 / SHA instructions. */
static const struct vec_op legacy_ops[] = {
    {"movdqa", VPFX_66, VMAP_0F, 0x6F, 0x7F, VF_MOV, 0, 0},
    {"movdqu", VPFX_F3, VMAP_0F, 0x6F, 0x7F, VF_MOV, 0, 0},
    {"paddb", VPFX_66, VMAP_0F, 0xFC, 0, VF_LD, 0, 0},
    {"paddw", VPFX_66, VMAP_0F, 0xFD, 0, VF_LD, 0, 0},
    {"paddd", VPFX_66, VMAP_0F, 0xFE, 0, VF_LD, 0, 0},
    {"paddq", VPFX_66, VMAP_0F, 0xD4, 0, VF_LD, 0, 0},
    {"psubb", VPFX_66, VMAP_0F, 0xF8, 0, VF_LD, 0, 0},
    {"psubw", VPFX_66, VMAP_0F, 0xF9, 0, VF_LD, 0, 0},
    {"psubd", VPFX_66, VMAP_0F, 0xFA, 0, VF_LD, 0, 0},
    {"psubq", VPFX_66, VMAP_0F, 0xFB, 0, VF_LD, 0, 0},
    {"pand", VPFX_66, VMAP_0F, 0xDB, 0, VF_LD, 0, 0},
    {"pandn", VPFX_66, VMAP_0F, 0xDF, 0, VF_LD, 0, 0},
    {"por", VPFX_66, VMAP_0F, 0xEB, 0, VF_LD, 0, 0},
    {"pxor", VPFX_66, VMAP_0F, 0xEF, 0, VF_LD, 0, 0},
    {"punpcklbw", VPFX_66, VMAP_0F, 0x60, 0, VF_LD, 0, 0},
    {"punpcklwd", VPFX_66, VMAP_0F, 0x61, 0, VF_LD, 0, 0},
    {"punpckldq", VPFX_66, VMAP_0F, 0x62, 0, VF_LD, 0, 0},
    {"punpcklqdq", VPFX_66, VMAP_0F, 0x6C, 0, VF_LD, 0, 0},
    {"punpckhbw", VPFX_66, VMAP_0F, 0x68, 0, VF_LD, 0, 0},
    {"punpckhwd", VPFX_66, VMAP_0F, 0x69, 0, VF_LD, 0, 0},
    {"punpckhdq", VPFX_66, VMAP_0F, 0x6A, 0, VF_LD, 0, 0},
    {"punpckhqdq", VPFX_66, VMAP_0F, 0x6D, 0, VF_LD, 0, 0},
    {"pcmpeqb", VPFX_66, VMAP_0F, 0x74, 0, VF_LD, 0, 0},
    {"pcmpeqw", VPFX_66, VMAP_0F, 0x75, 0, VF_LD, 0, 0},
    {"pcmpeqd", VPFX_66, VMAP_0F, 0x76, 0, VF_LD, 0, 0},
    {"pcmpgtb", VPFX_66, VMAP_0F, 0x64, 0, VF_LD, 0, 0},
    {"pcmpgtw", VPFX_66, VMAP_0F, 0x65, 0, VF_LD, 0, 0},
    {"pcmpgtd", VPFX_66, VMAP_0F, 0x66, 0, VF_LD, 0, 0},
    {"pavgb", VPFX_66, VMAP_0F, 0xE0, 0, VF_LD, 0, 0},
    {"pavgw", VPFX_66, VMAP_0F, 0xE3, 0, VF_LD, 0, 0},
    {"pmullw", VPFX_66, VMAP_0F, 0xD5, 0, VF_LD, 0, 0},
    {"pmuludq", VPFX_66, VMAP_0F, 0xF4, 0, VF_LD, 0, 0},
    {"pminub", VPFX_66, VMAP_0F, 0xDA, 0, VF_LD, 0, 0},
    {"pmaxub", VPFX_66, VMAP_0F, 0xDE, 0, VF_LD, 0, 0},
    {"psadbw", VPFX_66, VMAP_0F, 0xF6, 0, VF_LD, 0, 0},
    {"pshufb", VPFX_66, VMAP_0F38, 0x00, 0, VF_LD, 0, 0},
    {"palignr", VPFX_66, VMAP_0F3A, 0x0F, 0, VF_LDI, 0, 0},
    {"pshufd", VPFX_66, VMAP_0F, 0x70, 0, VF_LDI, 0, 0},
    {"pshufhw", VPFX_F3, VMAP_0F, 0x70, 0, VF_LDI, 0, 0},
    {"pshuflw", VPFX_F2, VMAP_0F, 0x70, 0, VF_LDI, 0, 0},
    /* SHA extensions (Intel encoding has no mandatory prefix). */
    {"sha256rnds2", VPFX_NONE, VMAP_0F38, 0xCB, 0, VF_LD, 0, 0},
    {"sha256msg1", VPFX_NONE, VMAP_0F38, 0xCC, 0, VF_LD, 0, 0},
    {"sha256msg2", VPFX_NONE, VMAP_0F38, 0xCD, 0, VF_LD, 0, 0},
    {NULL, 0, 0, 0, 0, 0, 0, 0}
};

/* VEX/EVEX instructions (AVX, AVX2, BMI2, AVX-512VL). */
static const struct vec_op avx_ops[] = {
    {"vmovdqa", VPFX_66, VMAP_0F, 0x6F, 0x7F, VF_MOV, 0, 0},
    {"vmovdqu", VPFX_F3, VMAP_0F, 0x6F, 0x7F, VF_MOV, 0, 0},
    {"vmovaps", VPFX_NONE, VMAP_0F, 0x28, 0x29, VF_MOV, 0, 0},
    {"vmovups", VPFX_NONE, VMAP_0F, 0x10, 0x11, VF_MOV, 0, 0},
    {"vpaddb", VPFX_66, VMAP_0F, 0xFC, 0, VF_NDS, 0, 0},
    {"vpaddw", VPFX_66, VMAP_0F, 0xFD, 0, VF_NDS, 0, 0},
    {"vpaddd", VPFX_66, VMAP_0F, 0xFE, 0, VF_NDS, 0, 0},
    {"vpaddq", VPFX_66, VMAP_0F, 0xD4, 0, VF_NDS, 0, 0},
    {"vpsubb", VPFX_66, VMAP_0F, 0xF8, 0, VF_NDS, 0, 0},
    {"vpsubw", VPFX_66, VMAP_0F, 0xF9, 0, VF_NDS, 0, 0},
    {"vpsubd", VPFX_66, VMAP_0F, 0xFA, 0, VF_NDS, 0, 0},
    {"vpsubq", VPFX_66, VMAP_0F, 0xFB, 0, VF_NDS, 0, 0},
    {"vpand", VPFX_66, VMAP_0F, 0xDB, 0, VF_NDS, 0, 0},
    {"vpandn", VPFX_66, VMAP_0F, 0xDF, 0, VF_NDS, 0, 0},
    {"vpor", VPFX_66, VMAP_0F, 0xEB, 0, VF_NDS, 0, 0},
    {"vpxor", VPFX_66, VMAP_0F, 0xEF, 0, VF_NDS, 0, 0},
    {"vpunpckldq", VPFX_66, VMAP_0F, 0x62, 0, VF_NDS, 0, 0},
    {"vpunpcklqdq", VPFX_66, VMAP_0F, 0x6C, 0, VF_NDS, 0, 0},
    {"vpunpckhdq", VPFX_66, VMAP_0F, 0x6A, 0, VF_NDS, 0, 0},
    {"vpunpckhqdq", VPFX_66, VMAP_0F, 0x6D, 0, VF_NDS, 0, 0},
    {"vpshufb", VPFX_66, VMAP_0F38, 0x00, 0, VF_NDS, 0, 0},
    /* AVX2 variable-count shifts: 0F38 45/46/47, W0 = dword, W1 = qword
       elements.  Both source operands must have the same vector length:
       a ymm destination with an xmm count is not encodable. */
    {"vpsrlvd", VPFX_66, VMAP_0F38, 0x45, 0, VF_NDS, 0, 0, 0},
    {"vpsrlvq", VPFX_66, VMAP_0F38, 0x45, 0, VF_NDS, 0, 0, 1},
    {"vpsravd", VPFX_66, VMAP_0F38, 0x46, 0, VF_NDS, 0, 0, 0},
    {"vpsllvd", VPFX_66, VMAP_0F38, 0x47, 0, VF_NDS, 0, 0, 0},
    {"vpsllvq", VPFX_66, VMAP_0F38, 0x47, 0, VF_NDS, 0, 0, 1},
    {"vpshufd", VPFX_66, VMAP_0F, 0x70, 0, VF_LDI, 0, 0},
    {"vpshufhw", VPFX_F3, VMAP_0F, 0x70, 0, VF_LDI, 0, 0},
    {"vpshuflw", VPFX_F2, VMAP_0F, 0x70, 0, VF_LDI, 0, 0},
    {"vpalignr", VPFX_66, VMAP_0F3A, 0x0F, 0, VF_NDS, 1, 0},
    {"vperm2i128", VPFX_66, VMAP_0F3A, 0x46, 0, VF_NDS, 1, 0},
    {"vperm2f128", VPFX_66, VMAP_0F3A, 0x06, 0, VF_NDS, 1, 0},
    {"vextracti128", VPFX_66, VMAP_0F3A, 0x39, 0, VF_EXTV, 1, 0},
    {"vextractf128", VPFX_66, VMAP_0F3A, 0x19, 0, VF_EXTV, 1, 0},
    {"vpmovzxbd", VPFX_66, VMAP_0F38, 0x31, 0, VF_LD, 0, 0},
    {"vpmovzxbw", VPFX_66, VMAP_0F38, 0x30, 0, VF_LD, 0, 0},
    {"vzeroupper", VPFX_NONE, VMAP_0F, 0x77, 0, VF_ZERO, 0, 0},
    {"rorx", VPFX_F2, VMAP_0F3A, 0xF0, 0, VF_RORX, 1, 0},
    /* AVX-512VL (EVEX-only) forms used by lib/crypto/x86/blake2s-core.S. */
    {"vprord", VPFX_66, VMAP_0F, 0x72, 0, VF_SHF, 1, 1},
    {"vprold", VPFX_66, VMAP_0F, 0x72, 1, VF_SHF, 1, 1},
    {"vpternlogd", VPFX_66, VMAP_0F3A, 0x25, 0, VF_NDS, 1, 1},
    {"vpermi2d", VPFX_66, VMAP_0F38, 0x76, 0, VF_NDS, 0, 1},
    {NULL, 0, 0, 0, 0, 0, 0, 0}
};

static const struct vec_op *vec_find(const struct vec_op *tab, const char *mn)
{
    for (int i = 0; tab[i].mn != NULL; i++)
        if (strcmp(tab[i].mn, mn) == 0) return &tab[i];
    return NULL;
}

static const struct shift_op *vec_shift_find(const char *mn)
{
    for (int i = 0; vec_shifts[i].mn != NULL; i++)
        if (strcmp(vec_shifts[i].mn, mn) == 0) return &vec_shifts[i];
    return NULL;
}

static int vec_reg(const struct operand *op)
{
    return op->kind == OP_REG && op->is_xmm;
}

static int vec_ymm(const struct operand *op)
{
    return vec_reg(op) && op->vec_l;
}

/* imm8 fields (shift counts, shuffle selectors) hold 0..255: GNU as
   rejects anything else instead of truncating it. */
static void imm8_check(const char *mn, const struct operand *op)
{
    if (op->expr.has_sym || op->expr.has_sym2 || op->expr.is_local_ref != 0 ||
        op->expr.is_local_ref2 != 0)
        die_linef("%s immediate must be a constant", mn);
    if (op->expr.num < 0 || op->expr.num > 255)
        die_linef("%s immediate %lld out of range for an 8-bit field", mn,
                  (long long)op->expr.num);
}

/* Requires that a vector register/memory source is not a GP register. */
static int vec_src_ok(const char *mn, const struct operand *op)
{
    if (op->kind == OP_REG && !op->is_xmm)
        die_linef("%s source must be a vector register or memory", mn);
    if (op->kind == OP_IMM)
        die_linef("%s immediate source is not encodable", mn);
    return 1;
}

static void vec_same_l(const char *mn, int l, const struct operand *a,
                       const struct operand *b)
{
    if (vec_reg(a) && a->vec_l != l)
        die_linef("%s operands mix xmm and ymm sizes", mn);
    if (vec_reg(b) && b->vec_l != l)
        die_linef("%s operands mix xmm and ymm sizes", mn);
}

static int handle_vec(const char *mn, const struct operand *op, int nop)
{
    const struct vec_op *e;
    const struct shift_op *sh;
    /* rorx is a BMI2 instruction with a VEX encoding but no `v` prefix. */
    int is_vex = mn[0] == 'v' || strcmp(mn, "rorx") == 0;

    if (is_vex) {
        if (strcmp(mn, "vmovd") == 0 || strcmp(mn, "vmovq") == 0) {
            int is_q = mn[4] == 'q';
            if (nop != 2)
                die_linef("bad %s operand count", mn);
            if (vec_reg(&op[1]) && op[0].kind != OP_IMM) {
                /* GP/mem -> vector: VEX.128.66.0F.W? 6E (register source)
                   or VEX.128.F3.0F.WIG 7E (vmovq memory source).  Widths
                   follow GNU as: vmovq wants a 64-bit GP register, vmovd
                   promotes a 64-bit register to W=1. */
                if (op[0].kind != OP_REG && op[0].kind != OP_MEM)
                    die_linef("%s source must be a GP register or memory", mn);
                if (op[0].kind == OP_REG && op[0].reg_sz == RSZ_64)
                    vex_emit(VPFX_66, VMAP_0F, 1, 0, 0, op[1].reg,
                             &op[0], 0x6E, 0);
                else if (is_q) {
                    if (op[0].kind == OP_MEM)
                        vex_emit(VPFX_F3, VMAP_0F, 0, 0, 0, op[1].reg,
                                 &op[0], 0x7E, 0);
                    else
                        die_linef("vmovq with a 32-bit GP source (use vmovd)");
                } else {
                    vex_emit(VPFX_66, VMAP_0F, 0, 0, 0, op[1].reg,
                             &op[0], 0x6E, 0);
                }
                return 1;
            }
            if (vec_reg(&op[0]) && (op[1].kind == OP_REG || op[1].kind == OP_MEM)) {
                if (op[1].kind == OP_REG && op[1].is_xmm)
                    die_linef("bad %s destination", mn);
                if (op[1].kind == OP_REG && op[1].reg_sz == RSZ_64)
                    vex_emit(VPFX_66, VMAP_0F, 1, 0, 0, op[0].reg,
                             &op[1], 0x7E, 0);
                else if (is_q && op[1].kind == OP_MEM)
                    vex_emit(VPFX_66, VMAP_0F, 0, 0, 0, op[0].reg,
                             &op[1], 0xD6, 0);
                else if (is_q)
                    die_linef("vmovq with a 32-bit GP destination (use vmovd)");
                else
                    vex_emit(VPFX_66, VMAP_0F, 0, 0, 0, op[0].reg,
                             &op[1], 0x7E, 0);
                return 1;
            }
            die_linef("unsupported %s operands", mn);
        }
        e = vec_find(avx_ops, mn);
        if (e == NULL) {
            sh = vec_shift_find(mn + 1);
            if (sh == NULL) return 0;
            if (nop != 3)
                die_linef("bad %s operand count", mn);
            if (!vec_reg(&op[2]))
                die_linef("%s destination must be a vector register", mn);
            if (vec_reg(&op[1]) && op[1].vec_l != op[2].vec_l)
                die_linef("%s operands mix xmm and ymm sizes", mn);
            if (op[0].kind == OP_IMM) {
                /* vpsrld $n, src, dst: ModRM /= ext, vvvv = dst.  GNU as
                   encodes a memory source through EVEX (62 ...), never
                   through the VEX.128.66.0F 72 /6 memory form; match it
                   so the bytes are identical.  EVEX uses W1 for the
                   64-bit element shifts, while their VEX forms are WIG
                   and GNU as keeps W=0 to preserve the two-byte VEX. */
                imm8_check(mn, &op[0]);
                if (op[1].kind == OP_MEM)
                    evex_emit(VPFX_66, VMAP_0F, sh->w, op[2].vec_l, op[2].reg,
                              sh->ext, &op[1], sh->grp, 1);
                else
                    vex_emit(VPFX_66, VMAP_0F, 0, op[2].vec_l, op[2].reg,
                             sh->ext, &op[1], sh->grp, 1);
                emit_byte((uint8_t)op[0].expr.num);
                return 1;
            }
            if (sh->opc == 0)
                die_linef("%s needs an immediate count", mn);
            if (!vec_reg(&op[1]))
                die_linef("%s source must be a vector register", mn);
            /* The variable-count form takes the count in an xmm register
               (or memory) even when it shifts ymm data; the VEX form is
               WIG, so W stays 0. */
            if (vec_reg(&op[0]) && op[0].vec_l)
                die_linef("%s count must be an xmm register or memory", mn);
            vec_src_ok(mn, &op[0]);
            vex_emit(VPFX_66, VMAP_0F, 0, op[2].vec_l, op[1].reg,
                     op[2].reg, &op[0], sh->opc, 0);
            return 1;
        }
        switch (e->form) {
        case VF_ZERO:
            if (nop != 0) die_linef("bad %s operand count", mn);
            emit_byte(0xC5U); emit_byte(0xF8U); emit_byte(0x77U);
            return 1;
        case VF_MOV: {
            if (nop != 2) die_linef("bad %s operand count", mn);
            if (vec_reg(&op[1])) {
                vec_src_ok(mn, &op[0]);
                if (vec_reg(&op[0]) && op[0].vec_l != op[1].vec_l)
                    die_linef("%s operands mix xmm and ymm sizes", mn);
                /* A reg-reg move has two encodings; prefer the one whose
                   R/X/B bits keep the VEX prefix at two bytes (GAS does
                   the same, so the bytes match GNU as). */
                if (vec_reg(&op[0]) && op[0].reg >= 8 && op[1].reg < 8) {
                    vex_emit(e->pfx, e->map, 0, op[0].vec_l, 0, op[0].reg,
                             &op[1], e->aux, 0);
                    return 1;
                }
                vex_emit(e->pfx, e->map, 0, op[1].vec_l, 0, op[1].reg,
                         &op[0], e->opc, 0);
                return 1;
            }
            if (vec_reg(&op[0]) && op[1].kind == OP_MEM) {
                vex_emit(e->pfx, e->map, 0, op[0].vec_l, 0, op[0].reg,
                         &op[1], e->aux, 0);
                return 1;
            }
            die_linef("unsupported %s operands", mn);
        }
        case VF_LD:
            if (nop != 2 || !vec_reg(&op[1]))
                die_linef("%s destination must be a vector register", mn);
            vec_src_ok(mn, &op[0]);
            vex_emit(e->pfx, e->map, e->wq, op[1].vec_l, 0, op[1].reg,
                     &op[0], e->opc, 0);
            return 1;
        case VF_LDI:
            if (nop != 3 || op[0].kind != OP_IMM || !vec_reg(&op[2]))
                die_linef("bad %s operands", mn);
            vec_src_ok(mn, &op[1]);
            imm8_check(mn, &op[0]);
            vex_emit(e->pfx, e->map, 0, op[2].vec_l, 0, op[2].reg,
                     &op[1], e->opc, 1);
            emit_byte((uint8_t)op[0].expr.num);
            return 1;
        case VF_NDS: {
            int b = e->imm ? 1 : 0;
            if (nop != 3 + b) die_linef("bad %s operand count", mn);
            if (b && op[0].kind != OP_IMM)
                die_linef("%s needs an immediate operand", mn);
            if (!vec_reg(&op[b + 2]))
                die_linef("%s destination must be a vector register", mn);
            if (!vec_reg(&op[b + 1]))
                die_linef("%s src1 must be a vector register", mn);
            vec_src_ok(mn, &op[b]);
            vec_same_l(mn, op[b + 2].vec_l, &op[b + 1], &op[b]);
            if (e->evex)
                evex_emit(e->pfx, e->map, e->wq, op[b + 2].vec_l,
                          op[b + 1].reg, op[b + 2].reg, &op[b], e->opc, b);
            else
                vex_emit(e->pfx, e->map, e->wq, op[b + 2].vec_l,
                         op[b + 1].reg, op[b + 2].reg, &op[b], e->opc, b);
            if (b) emit_byte((uint8_t)op[0].expr.num);
            return 1;
        }
        case VF_SHF:
            if (nop != 3 || op[0].kind != OP_IMM || !vec_reg(&op[2]))
                die_linef("bad %s operands", mn);
            vec_src_ok(mn, &op[1]);
            imm8_check(mn, &op[0]);
            if (vec_reg(&op[1]) && op[1].vec_l != op[2].vec_l)
                die_linef("%s operands mix xmm and ymm sizes", mn);
            evex_emit(e->pfx, e->map, 0, op[2].vec_l, op[2].reg, e->aux,
                      &op[1], e->opc, 1);
            emit_byte((uint8_t)op[0].expr.num);
            return 1;
        case VF_EXTV:
            if (nop != 3 || op[0].kind != OP_IMM)
                die_linef("bad %s operands", mn);
            if (!vec_ymm(&op[1]))
                die_linef("%s source must be a ymm register", mn);
            imm8_check(mn, &op[0]);
            if (op[2].kind == OP_REG && (!op[2].is_xmm || op[2].vec_l))
                die_linef("%s destination must be an xmm register or memory", mn);
            vex_emit(e->pfx, e->map, 0, 1, 0, op[1].reg, &op[2],
                     e->opc, 1);
            emit_byte((uint8_t)op[0].expr.num);
            return 1;
        case VF_RORX:
            if (nop != 3 || op[0].kind != OP_IMM)
                die_linef("bad %s operands", mn);
            if (op[2].kind != OP_REG || op[2].is_xmm)
                die_linef("%s destination must be a GP register", mn);
            if (op[1].kind == OP_REG && op[1].is_xmm)
                die_linef("%s source must be a GP register or memory", mn);
            if (op[2].reg_sz != RSZ_32 && op[2].reg_sz != RSZ_64)
                die_linef("%s destination must be a 32- or 64-bit register", mn);
            if (op[1].kind == OP_REG && op[1].reg_sz != op[2].reg_sz)
                die_linef("%s source and destination sizes differ", mn);
            imm8_check(mn, &op[0]);
            vex_emit(e->pfx, e->map, op[2].reg_sz == RSZ_64 ? 1 : 0, 0,
                     0, op[2].reg, &op[1], e->opc, 1);
            emit_byte((uint8_t)op[0].expr.num);
            return 1;
        }
        die_linef("unsupported %s operands", mn);
    }

    /* Legacy-encoded forms (no VEX prefix). */
    /* sha256rnds2 also accepts GNU as' 3-operand form whose first operand
       must be the implied %xmm0; the encoding is the 2-operand one. */
    if (strcmp(mn, "sha256rnds2") == 0 && nop == 3) {
        if (!vec_reg(&op[0]) || op[0].reg != 0 || op[0].vec_l)
            die_line("sha256rnds2 requires %xmm0 as its first operand");
        if (!vec_reg(&op[2]))
            die_line("sha256rnds2 destination must be an xmm register");
        vec_src_ok(mn, &op[1]);
        if (vec_ymm(&op[1]) || vec_ymm(&op[2]))
            die_line("ymm operand needs a VEX instruction");
        sse_emit(VPFX_NONE, VMAP_0F38, 0xCB, op[2].reg, &op[1], 0);
        return 1;
    }
    sh = vec_shift_find(mn);
    if (sh != NULL) {
        if (nop != 2)
            die_linef("bad %s operand count", mn);
        if (!vec_reg(&op[1]))
            die_linef("%s destination must be an xmm register", mn);
        if (vec_ymm(&op[1]) || vec_ymm(&op[0]))
            die_line("ymm operand needs a VEX instruction");
        if (op[0].kind == OP_IMM) {
            imm8_check(mn, &op[0]);
            sse_emit(VPFX_66, VMAP_0F, sh->grp, sh->ext, &op[1], 1);
            emit_byte((uint8_t)op[0].expr.num);
            return 1;
        }
        if (sh->opc == 0)
            die_linef("%s needs an immediate count", mn);
        vec_src_ok(mn, &op[0]);
        sse_emit(VPFX_66, VMAP_0F, sh->opc, op[1].reg, &op[0], 0);
        return 1;
    }
    e = vec_find(legacy_ops, mn);
    if (e == NULL) return 0;
    if (vec_ymm(&op[0]) || vec_ymm(&op[1]) ||
        (nop > 2 && vec_ymm(&op[2])))
        die_line("ymm operand needs a VEX instruction");
    switch (e->form) {
    case VF_MOV:
        if (nop != 2) die_linef("bad %s operand count", mn);
        if (vec_reg(&op[1])) {
            vec_src_ok(mn, &op[0]);
            sse_emit(e->pfx, e->map, e->opc, op[1].reg, &op[0], 0);
            return 1;
        }
        if (vec_reg(&op[0]) && op[1].kind == OP_MEM) {
            sse_emit(e->pfx, e->map, e->aux, op[0].reg, &op[1], 0);
            return 1;
        }
        die_linef("unsupported %s operands", mn);
    case VF_LD:
        if (nop != 2 || !vec_reg(&op[1]))
            die_linef("%s destination must be an xmm register", mn);
        vec_src_ok(mn, &op[0]);
        sse_emit(e->pfx, e->map, e->opc, op[1].reg, &op[0], 0);
        return 1;
    case VF_LDI:
        if (nop != 3 || op[0].kind != OP_IMM || !vec_reg(&op[2]))
            die_linef("bad %s operands", mn);
        vec_src_ok(mn, &op[1]);
        imm8_check(mn, &op[0]);
        sse_emit(e->pfx, e->map, e->opc, op[2].reg, &op[1], 1);
        emit_byte((uint8_t)op[0].expr.num);
        return 1;
    }
    die_linef("unsupported %s operands", mn);
    return 0;
}

static int handle_sse(const char *mn, const struct operand *op, int nop)
{
    int any_xmm = 0;
    for (int i = 0; i < nop; i++) {
        if (op[i].is_xmm) any_xmm = 1;
        if (op[i].kind == OP_REG && op[i].is_xmm) sse_check32(op[i].reg);
    }

    /* Table-driven packed integer / SSSE3 / SSE4.1 / SHA / AVX / AVX-512
       and shift families.  Checked before the xmm test because rorx is a
       GP instruction carried in the VEX table. */
    if (handle_vec(mn, op, nop)) return 1;
    if (!any_xmm) return 0;

    /* movd/movq GP <-> xmm.  Widths are checked, not guessed: a 64-bit
       GP source promotes movd to movq (GNU as does the same), while movq
       with a 32-bit GP register/destination is an error. */
    if (strcmp(mn, "movd") == 0 || strcmp(mn, "movq") == 0) {
        int is_q = mn[3] == 'q';
        if (nop != 2 || (op[1].kind != OP_REG && op[1].kind != OP_MEM) ||
            op[0].kind == OP_IMM) {
            die_line("unsupported movd/movq SSE operand combination");
        }
        if (op[1].is_xmm && !op[0].is_xmm) {
            if (op[0].kind == OP_REG && op[0].reg_sz == RSZ_64) {
                /* movd/movq %rax, %xmm: 66 REX.W 0F 6E */
                sse_ld(0x66, 1, 0x6EU, &op[0], op[1].reg);
                return 1;
            }
            if (is_q) {
                if (op[0].kind == OP_MEM) {
                    /* movq m64, %xmm: F3 0F 7E (GNU as' choice) */
                    sse_ld(0xF3, 0, 0x7EU, &op[0], op[1].reg);
                    return 1;
                }
                die_line("movq with a 32-bit GP source (use movd)");
            }
            /* movd r32/m32, %xmm: 66 0F 6E */
            sse_ld(0x66, 0, 0x6EU, &op[0], op[1].reg);
            return 1;
        }
        if (op[0].is_xmm && !op[1].is_xmm) {
            /* xmm -> GP/mem.  0F 7E keeps the xmm in the REG field; a
               64-bit memory store uses the 0F D6 form (W=0), matching
               GNU as. */
            if (op[1].kind == OP_REG && op[1].reg_sz == RSZ_64) {
                sse_ld(0x66, 1, 0x7EU, &op[1], op[0].reg);
                return 1;
            }
            if (is_q) {
                if (op[1].kind == OP_MEM) {
                    sse_ld(0x66, 0, 0xD6U, &op[1], op[0].reg);
                    return 1;
                }
                die_line("movq with a 32-bit GP destination (use movd)");
            }
            sse_ld(0x66, 0, 0x7EU, &op[1], op[0].reg);
            return 1;
        }
        die_line("unsupported movd/movq SSE operand combination");
    }

    if (nop != 2) die_line("unsupported SSE operand count");

    /* Packed/scalar moves: load (dst xmm reg) vs store (src xmm reg). */
    {
        static const struct { const char *n; int pfx; uint8_t ld; uint8_t st; } mv[] = {
            {"movss", 0xF3, 0x10, 0x11}, {"movsd", 0xF2, 0x10, 0x11},
            {"movaps", 0, 0x28, 0x29},  {"movups", 0, 0x10, 0x11},
            {"movapd", 0x66, 0x28, 0x29},{"movupd", 0x66, 0x10, 0x11},
            {NULL, 0, 0, 0}
        };
        for (int i = 0; mv[i].n != NULL; i++) {
            if (strcmp(mn, mv[i].n) != 0) continue;
            if (vec_ymm(&op[0]) || vec_ymm(&op[1]))
                die_line("ymm operand needs a VEX instruction");
            if (op[1].kind == OP_REG && op[1].is_xmm) {
                if (op[0].kind == OP_REG && !op[0].is_xmm)
                    die_line("SSE move source is a GP register");
                sse_ld(mv[i].pfx, 0, mv[i].ld, &op[0], op[1].reg);
            } else if (op[0].kind == OP_REG && op[0].is_xmm && op[1].kind == OP_MEM) {
                sse_ld(mv[i].pfx, 0, mv[i].st, &op[1], op[0].reg);
            } else {
                die_line("unsupported SSE move operand combination");
            }
            return 1;
        }
    }

    /* Scalar FP arithmetic and logical ops (load-like). */
    {
        static const struct { const char *n; int pfx; uint8_t opc; } ldops[] = {
            {"addss",0xF3,0x58},{"addsd",0xF2,0x58},
            {"subss",0xF3,0x5C},{"subsd",0xF2,0x5C},
            {"mulss",0xF3,0x59},{"mulsd",0xF2,0x59},
            {"divss",0xF3,0x5E},{"divsd",0xF2,0x5E},
            {"minss",0xF3,0x5D},{"minsd",0xF2,0x5D},
            {"maxss",0xF3,0x5F},{"maxsd",0xF2,0x5F},
            {"xorps",0,0x57},{"xorpd",0x66,0x57},
            {"andps",0,0x54},{"andpd",0x66,0x54},
            {"orps",0,0x56},{"orpd",0x66,0x56},
            {"ucomiss",0,0x2E},{"ucomisd",0x66,0x2E},
            {"comiss",0,0x2F},{"comisd",0x66,0x2F},
            {"cvtss2sd",0xF3,0x5A},{"cvtsd2ss",0xF2,0x5A},
            {NULL, 0, 0}
        };
        for (int i = 0; ldops[i].n != NULL; i++) {
            if (strcmp(mn, ldops[i].n) != 0) continue;
            if (op[1].kind != OP_REG || !op[1].is_xmm)
                die_line("SSE arithmetic destination must be an xmm register");
            if (op[0].kind == OP_REG && !op[0].is_xmm)
                die_line("SSE arithmetic source is a GP register");
            if (op[0].kind == OP_IMM)
                die_line("SSE arithmetic immediate source unsupported");
            if (vec_ymm(&op[0]) || vec_ymm(&op[1]))
                die_line("ymm operand needs a VEX instruction");
            sse_ld(ldops[i].pfx, 0, ldops[i].opc, &op[0], op[1].reg);
            return 1;
        }
    }

    /* cvtsi2{ss,sd}: GP reg/mem (rm) -> xmm (reg field).  Size from the
       GP source register (QBE emits register sources only). */
    if (strcmp(mn, "cvtsi2sd") == 0 || strcmp(mn, "cvtsi2ss") == 0) {
        int pfx = mn[7] == 'd' ? 0xF2 : 0xF3;
        if (op[1].kind != OP_REG || !op[1].is_xmm || op[0].is_xmm)
            die_line("cvtsi2s* destination must be an xmm register");
        if (op[0].kind == OP_MEM)
            die_line("cvtsi2s* memory source needs a size suffix (unsupported; register source expected)");
        if (op[0].kind != OP_REG)
            die_line("cvtsi2s* source must be a GP register");
        sse_ld(pfx, op[0].reg_sz == RSZ_64, 0x2AU, &op[0], op[1].reg);
        return 1;
    }

    /* cvtt/cvt{ss,sd}2si{l,q}: xmm/mem (rm) -> GP (reg field).
       cvtt* is 0F 2C (truncate), cvt* is 0F 2D (round-to-nearest). */
    {
        static const struct { const char *n; int pfx; int w; uint8_t opc; } cvt2si[] = {
            {"cvttsd2sil",0xF2,0,0x2C},{"cvttsd2siq",0xF2,1,0x2C},
            {"cvttss2sil",0xF3,0,0x2C},{"cvttss2siq",0xF3,1,0x2C},
            {"cvtsd2sil",0xF2,0,0x2D},{"cvtsd2siq",0xF2,1,0x2D},
            {"cvtss2sil",0xF3,0,0x2D},{"cvtss2siq",0xF3,1,0x2D},
            {NULL, 0, 0, 0}
        };
        for (int i = 0; cvt2si[i].n != NULL; i++) {
            if (strcmp(mn, cvt2si[i].n) != 0) continue;
            if (op[1].kind != OP_REG || op[1].is_xmm)
                die_line("cvt*2si destination must be a GP register");
            if (op[0].kind == OP_REG && !op[0].is_xmm)
                die_line("cvt*2si source must be an xmm register or memory");
            sse_ld(cvt2si[i].pfx, cvt2si[i].w, cvt2si[i].opc, &op[0], op[1].reg);
            return 1;
        }
    }

    fprintf(stderr, "as:%d: unsupported SSE instruction '%s'\n", cur_line, mn);
    exit(1);
}

static void emit_reloc_field(int sz, int64_t addend);
static int get_local_sym(int tsec, uint64_t toff);

static void emit_rel16_target_ex(const struct operand *op, int is_call)
{
    if (op->expr.reloc == 2) die_line("@gotpcrel is not a branch/call target");
    if (op->expr.is_local_ref != 0 || op->expr.is_local_ref2 != 0) {
        int tsec = 0; uint64_t toff = 0;
        if (cur_pass == 2) {
            int ok;
            if (op->expr.is_local_ref != 0) ok = resolve_local_ref(&op->expr, &tsec, &toff);
            else {
                struct expr_val tmp = op->expr;
                tmp.is_local_ref = op->expr.is_local_ref2;
                tmp.local_num = op->expr.local_num2;
                ok = resolve_local_ref(&tmp, &tsec, &toff);
            }
            if (!ok) die_line("undefined local label");
            if (tsec == cur_sec) {
                int64_t rel = (int64_t)toff + op->expr.num -
                              (int64_t)(secs[cur_sec].len + 2U);
                emit_le16((uint16_t)(int16_t)rel);
            } else {
                int sidx = get_local_sym(tsec, toff);
                int64_t addend = op->expr.num - 2;
                add_reloc(sidx, opt_64 ? R_X86_64_PC16 : R_386_PC16, addend);
                emit_reloc_field(2, addend);
            }
        } else emit_le16(0);
        return;
    }
    if (op->expr.has_sym) {
        int sidx = find_or_add_sym(op->expr.sym);
        if (cur_pass == 2 && syms[sidx].sec == cur_sec &&
            (!is_call || syms[sidx].bind == STB_LOCAL)) {
            int64_t rel = (int64_t)syms[sidx].val + op->expr.num -
                          (int64_t)(secs[cur_sec].len + 2U);
            emit_le16((uint16_t)(int16_t)rel);
        } else {
            int64_t addend = op->expr.num - 2;
            add_reloc(sidx, opt_64 ? R_X86_64_PC16 : R_386_PC16, addend);
            emit_reloc_field(2, addend);
        }
        return;
    }
    emit_le16((uint16_t)(int16_t)op->expr.num);
}

static void emit_rel16_target(const struct operand *op)
{
    emit_rel16_target_ex(op, 0);
}

static void emit_rel16_call_target(const struct operand *op)
{
    emit_rel16_target_ex(op, 1);
}

static void emit_rel32_target_ex(const struct operand *op, int is_call)
{
    if (op->expr.reloc == 2) die_line("@gotpcrel is not a branch/call target");
    if (op->expr.is_local_ref != 0 || op->expr.is_local_ref2 != 0) {
        int tsec = 0;
        uint64_t toff = 0;
        if (cur_pass == 2) {
            int ok;
            if (op->expr.is_local_ref != 0) {
                ok = resolve_local_ref(&op->expr, &tsec, &toff);
            } else {
                struct expr_val tmp = op->expr;
                tmp.is_local_ref = op->expr.is_local_ref2;
                tmp.local_num = op->expr.local_num2;
                ok = resolve_local_ref(&tmp, &tsec, &toff);
            }
            if (!ok) die_line("undefined local label");
            if (tsec == cur_sec) {
                int64_t rel = (int64_t)toff + op->expr.num -
                              (int64_t)(secs[cur_sec].len + 4U);
                emit_le32((uint32_t)(int32_t)rel);
            } else {
                char sname[64];
                snprintf(sname, sizeof(sname), ".Lloc_%d_%llu",
                         tsec, (unsigned long long)toff);
                int sidx = find_or_add_sym(sname);
                syms[sidx].sec = tsec;
                syms[sidx].val = toff;
                syms[sidx].bind = STB_LOCAL;
                int64_t addend = op->expr.num - 4;
                add_reloc(sidx, opt_64 ? R_X86_64_PC32 : R_386_PC32, addend);
                emit_le32(opt_64 ? 0U : (uint32_t)(int32_t)addend);
            }
        } else {
            emit_le32(0);
        }
        return;
    }
    if (op->expr.has_sym) {
        int sidx = find_or_add_sym(op->expr.sym);
        if (cur_pass == 2 && syms[sidx].sec == cur_sec &&
            (!is_call || syms[sidx].bind == STB_LOCAL)) {
            int64_t rel = (int64_t)syms[sidx].val + op->expr.num -
                          (int64_t)(secs[cur_sec].len + 4U);
            emit_le32((uint32_t)(int32_t)rel);
        } else {
            add_reloc(sidx, opt_64 ? R_X86_64_PLT32 : R_386_PC32,
                      opt_64 ? (op->expr.num - 4) : (op->expr.num - 4));
            emit_le32(opt_64 ? 0U : (uint32_t)(int32_t)(op->expr.num - 4));
        }
        return;
    }
    emit_le32((uint32_t)(int32_t)op->expr.num);
}

static void emit_rel32_target(const struct operand *op)
{
    emit_rel32_target_ex(op, 0);
}

static void emit_rel32_call_target(const struct operand *op)
{
    emit_rel32_target_ex(op, 1);
}

static void snapshot_prev_layout(void)
{
    if (nsym > cap_prev_nsym) {
        cap_prev_nsym = cap_prev_nsym ? cap_prev_nsym * 2U : 64U;
        while (cap_prev_nsym < nsym) cap_prev_nsym *= 2U;
        prev_sym_val = (uint64_t *)realloc(prev_sym_val,
                                          cap_prev_nsym * sizeof(uint64_t));
        prev_sym_sec = (int *)realloc(prev_sym_sec,
                                      cap_prev_nsym * sizeof(int));
        if (prev_sym_val == NULL || prev_sym_sec == NULL)
            die_line("out of memory");
    }
    for (size_t i = 0; i < nsym; i++) {
        prev_sym_val[i] = syms[i].val;
        prev_sym_sec[i] = syms[i].sec;
    }
    prev_nsym = nsym;
    if (nllbl > cap_prev_llbl) {
        cap_prev_llbl = cap_prev_llbl ? cap_prev_llbl * 2U : 64U;
        while (cap_prev_llbl < nllbl) cap_prev_llbl *= 2U;
        prev_llbls = (struct local_lbl *)realloc(
            prev_llbls, cap_prev_llbl * sizeof(struct local_lbl));
        if (prev_llbls == NULL) die_line("out of memory");
    }
    if (nllbl > 0U)
        memcpy(prev_llbls, llbls, nllbl * sizeof(struct local_lbl));
    prev_nllbl = nllbl;
}

static int resolve_local_ref_prev(const struct expr_val *ev, int *out_sec,
                                  uint64_t *out_off)
{
    if (ev->is_local_ref > 0) {
        for (size_t i = llbl_seq; i < prev_nllbl; i++) {
            if (prev_llbls[i].num == ev->local_num) {
                *out_sec = prev_llbls[i].sec;
                *out_off = prev_llbls[i].off;
                return 1;
            }
        }
    } else if (ev->is_local_ref < 0) {
        for (size_t i = llbl_seq; i > 0U; i--) {
            if (prev_llbls[i - 1U].num == ev->local_num) {
                *out_sec = prev_llbls[i - 1U].sec;
                *out_off = prev_llbls[i - 1U].off;
                return 1;
            }
        }
    }
    return 0;
}

static int branch_target_prev(const struct expr_val *ev, int *out_sec,
                              int64_t *target_off)
{
    if (ev->has_sym2 || ev->is_local_ref2 != 0) return 0;
    if (ev->is_local_ref != 0) {
        if (ev->has_sym) return 0;
        int tsec = 0;
        uint64_t toff = 0;
        if (!resolve_local_ref_prev(ev, &tsec, &toff)) return 0;
        *out_sec = tsec;
        *target_off = (int64_t)toff + ev->num;
        return 1;
    }
    if (ev->has_sym) {
        for (size_t i = 0; i < prev_nsym; i++) {
            /* syms and prev arrays share indices; compare live name */
            if (i < nsym && strcmp(syms[i].name, ev->sym) == 0) {
                *out_sec = prev_sym_sec[i];
                *target_off = (int64_t)prev_sym_val[i] + ev->num;
                return 1;
            }
        }
    }
    return 0;
}

static void branch_site_ensure(size_t idx)
{
    if (idx >= branch_sites_cap) {
        size_t nc = branch_sites_cap ? branch_sites_cap * 2U : 256U;
        while (nc <= idx) nc *= 2U;
        branch_sites = (struct branch_site *)realloc(
            branch_sites, nc * sizeof(struct branch_site));
        if (branch_sites == NULL) die_line("out of memory");
        memset(branch_sites + branch_sites_cap, 0,
               (nc - branch_sites_cap) * sizeof(struct branch_site));
        branch_sites_cap = nc;
    }
    if (idx >= branch_sites_n) {
        for (size_t k = branch_sites_n; k <= idx; k++) {
            branch_sites[k].was_short = 0;
            branch_sites[k].prev_off = 0;
            branch_sites[k].prev_sec = 0;
        }
        branch_sites_n = idx + 1U;
    }
}

static int try_short_branch(const struct expr_val *ev, int *disp_out,
                            int long_short_delta)
{
    size_t site = branch_site_cur++;
    branch_site_ensure(site);
    /* Keep all branches long (rel32).  The pass-2 shrink heuristic could
     * leave a short branch with an out-of-range displacement when later
     * shrink decisions move the target (observed in 7.4 synaptics.o). */
    (void)ev; (void)disp_out; (void)long_short_delta;
    branch_sites[site].was_short = 0;
    branch_sites[site].prev_off = (uint64_t)secs[cur_sec].len;
    branch_sites[site].prev_sec = cur_sec;
    return 0;
    int64_t P_cur = (int64_t)secs[cur_sec].len;
    if (cur_pass != 2) {
        /* Pass 1 defines the initial all-long layout. */
        branch_sites[site].was_short = 0;
        branch_sites[site].prev_off = (uint64_t)P_cur;
        branch_sites[site].prev_sec = cur_sec;
        return 0;
    }
    uint64_t P_prev_u = branch_sites[site].prev_off;
    int prev_sec = branch_sites[site].prev_sec;
    int prev_short = branch_sites[site].was_short;
    /* Record this site's current position for the next layout iteration. */
    branch_sites[site].prev_off = (uint64_t)P_cur;
    branch_sites[site].prev_sec = cur_sec;

    int tsec = -1;
    int64_t target_prev = 0;
    if (!branch_target_prev(ev, &tsec, &target_prev) ||
        tsec != cur_sec || prev_sec != cur_sec) {
        branch_sites[site].was_short = 0;
        return 0;
    }
    int64_t P_prev = (int64_t)P_prev_u;
    if (prev_short) {
        /* Shrinking is monotonic: once short, keep it short.  Emit a
           displacement for the previous layout; convergence guarantees
           the final iteration sees the stable layout. */
        *disp_out = (int)(target_prev - (P_prev + 2));
        return 1;
    }
    int64_t adj = target_prev;
    if (target_prev > P_prev) adj -= long_short_delta;
    int64_t disp = adj - (P_prev + 2);
    if (disp < -128 || disp > 127) {
        branch_sites[site].was_short = 0;
        return 0;
    }
    branch_sites[site].was_short = 1;
    *disp_out = (int)disp;
    return 1;
}

/* A 64-bit operand whose immediate is encoded in an imm32 field only
   holds values that fit a sign-extended 32-bit constant; GNU as rejects
   wider constants instead of truncating them (movq to a register is the
   exception: it has the movabs imm64 form). */
static int simm32_out_of_range(enum reg_sz sz, const struct expr_val *e)
{
    if (sz != RSZ_64) return 0;
    if (e->has_sym || e->has_sym2 || e->is_local_ref != 0 ||
        e->is_local_ref2 != 0)
        return 0;
    return e->num < -0x80000000LL || e->num > 0x7FFFFFFFLL;
}

static void simm32_check(const char *what, enum reg_sz sz,
                         const struct expr_val *e)
{
    if (simm32_out_of_range(sz, e))
        die_linef("%s immediate does not fit in a sign-extended 32-bit field",
                  what);
}

static void encode_alu(uint8_t op_base, uint8_t reg_ext, enum reg_sz sz,
                       const struct operand *src, const struct operand *dst)
{
    int byte_op = (sz == RSZ_8);
    if (src->kind == OP_IMM) {
        int64_t cval = 0;
        int is_const = try_resolve_abs_const(&src->expr, &cval);
        simm32_check("ALU", sz, &src->expr);
        if (is_const) {
            if (byte_op) cval = (int64_t)(int8_t)(uint8_t)cval;
            else if (sz == RSZ_16) cval = (int64_t)(int16_t)(uint16_t)cval;
            else if (sz == RSZ_32) cval = (int64_t)(int32_t)(uint32_t)cval;
        }
        int imm_sz = byte_op ? 1 : (sz == RSZ_16 ? 2 : 4);
        int use_imm8 = 0;
        if (is_const && !byte_op && cval >= -128 && cval <= 127) use_imm8 = 1;
        if (byte_op) {
            /* byte immediate always imm8 */
        } else if (use_imm8) {
            emit_prefix_and_rex(sz, 0, dst, byte_op);
            emit_byte(0x83U);
            emit_modrm_op(reg_ext, dst, 1);
            emit_byte((uint8_t)(int8_t)cval);
            return;
        }
        emit_prefix_and_rex(sz, 0, dst, byte_op);
        if (dst->kind == OP_REG && !dst->is_xmm && !dst->special && dst->reg == 0) {
            emit_byte((uint8_t)(op_base + (byte_op ? 4U : 5U)));
        } else {
            emit_byte(byte_op ? 0x80U : 0x81U);
            emit_modrm_op(reg_ext, dst, imm_sz);
        }
        if (is_const) {
            emit_val_bytes(imm_sz, (uint64_t)cval);
        } else {
            uint32_t abs_t = opt_64 ? (imm_sz == 1 ? R_X86_64_8 :
                                       imm_sz == 2 ? R_X86_64_16 : R_X86_64_32S)
                                    : (imm_sz == 1 ? R_386_8 :
                                       imm_sz == 2 ? R_386_16 : R_386_32);
            emit_abs_field(&src->expr, imm_sz, abs_t,
                           pc_reloc_type_for(imm_sz),
                           (int64_t)secs[cur_sec].len);
        }
        return;
    }
    if (src->kind == OP_REG) {
        emit_prefix_and_rex(sz, src->reg, dst, byte_op);
        emit_byte((uint8_t)(op_base + (byte_op ? 0U : 1U)));
        emit_modrm_op((uint8_t)src->reg, dst, 0);
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_MEM) {
        emit_prefix_and_rex(sz, dst->reg, src, byte_op);
        emit_byte((uint8_t)(op_base + (byte_op ? 2U : 3U)));
        emit_modrm_op((uint8_t)dst->reg, src, 0);
        return;
    }
    die_line("unsupported ALU operand combination");
}

static void encode_mov(enum reg_sz sz, const struct operand *src, const struct operand *dst)
{
    int byte_op = (sz == RSZ_8);
    /* Accumulator <-> absolute memory uses the short A0..A3 moffs form
       in 16/32-bit modes (GAS does this; kernel boot code relies on it). */
    if (x86_mode() != 64) {
        const struct operand *mem = NULL;
        const struct operand *acc = NULL;
        int store = 0;
        if (src->kind == OP_REG && dst->kind == OP_MEM && !dst->has_base &&
            !dst->has_index && !dst->is_rip && src->reg == 0) {
            mem = dst; acc = src; store = 1;
        } else if (dst->kind == OP_REG && src->kind == OP_MEM && !src->has_base &&
                   !src->has_index && !src->is_rip && dst->reg == 0) {
            mem = src; acc = dst; store = 0;
        }
        if (mem != NULL && !acc->is_xmm) {
            int m = x86_mode();
            emit_seg_prefix(mem);
            emit_opsize_prefix(sz);
            uint8_t opc;
            if (byte_op) opc = store ? 0xA2U : 0xA0U;
            else if (sz == RSZ_16) opc = store ? 0xA3U : 0xA1U;
            else opc = store ? 0xA3U : 0xA1U;
            emit_byte(opc);
            int asz = (m == 16) ? 2 : 4;
            emit_data_expr(&mem->expr, asz);
            return;
        }
    }
    if (src->special == 2 && dst->kind == OP_REG) {
        /* mov dst, crN : 0F 20 /r, ModRM reg = CR number, rm = GPR */
        if (x86_mode() == 64) {
            emit_rex_if_needed(0, src->special_num, 0, dst->reg, 0);
        }
        emit_byte(0x0FU);
        emit_byte(0x20U);
        emit_byte((uint8_t)(0xC0U | ((src->special_num & 7) << 3) |
                            (uint8_t)(dst->reg & 7)));
        return;
    }
    if (dst->special == 2 && src->kind == OP_REG) {
        /* mov crN, src : 0F 22 /r, ModRM reg = CR number, rm = GPR */
        if (x86_mode() == 64) {
            emit_rex_if_needed(0, dst->special_num, 0, src->reg, 0);
        }
        emit_byte(0x0FU);
        emit_byte(0x22U);
        emit_byte((uint8_t)(0xC0U | ((dst->special_num & 7) << 3) |
                            (uint8_t)(src->reg & 7)));
        return;
    }
    if (src->special == 4 && dst->kind == OP_REG) {
        /* mov dst, dbN : 0F 21 /r, ModeRM reg = DR, rm = GPR */
        if (x86_mode() == 64) emit_rex_if_needed(0, 0, 0, dst->reg, 0);
        emit_byte(0x0FU); emit_byte(0x21U);
        emit_byte((uint8_t)(0xC0U | ((src->special_num & 7) << 3) |
                            (dst->reg & 7)));
        return;
    }
    if (dst->special == 4 && src->kind == OP_REG) {
        /* mov dbN, src : 0F 23 /r */
        if (x86_mode() == 64) emit_rex_if_needed(0, 0, 0, src->reg, 0);
        emit_byte(0x0FU); emit_byte(0x23U);
        emit_byte((uint8_t)(0xC0U | ((dst->special_num & 7) << 3) |
                            (src->reg & 7)));
        return;
    }
    if (src->special == 5 && dst->kind == OP_REG) {
        if (x86_mode() == 64) emit_rex_if_needed(0, 0, 0, dst->reg, 0);
        emit_byte(0x0FU); emit_byte(0x24U);
        emit_byte((uint8_t)(0xC0U | ((src->special_num & 7) << 3) |
                            (dst->reg & 7)));
        return;
    }
    if (dst->special == 5 && src->kind == OP_REG) {
        if (x86_mode() == 64) emit_rex_if_needed(0, 0, 0, src->reg, 0);
        emit_byte(0x0FU); emit_byte(0x26U);
        emit_byte((uint8_t)(0xC0U | ((dst->special_num & 7) << 3) |
                            (src->reg & 7)));
        return;
    }
    if (dst->special == 3 && src->kind == OP_REG) {
        /* mov src, segreg */
        emit_opsize_prefix(sz);
        if (x86_mode() == 64 && (src->reg & 8)) emit_byte(0x41U); /* REX.B */
        emit_byte(0x8EU);
        emit_byte((uint8_t)(0xC0U | ((dst->special_num & 7) << 3) |
                            (uint8_t)(src->reg & 7)));
        return;
    }
    if (src->special == 3 && dst->kind == OP_REG) {
        /* mov segreg, dst */
        emit_opsize_prefix(sz);
        if (opt_64 && (dst->reg & 8)) emit_byte(0x41U); /* REX.B */
        emit_byte(0x8CU);
        emit_byte((uint8_t)(0xC0U | ((src->special_num & 7) << 3) |
                            (uint8_t)(dst->reg & 7)));
        return;
    }
    if (src->kind == OP_IMM && dst->kind == OP_REG) {
        if (sz == RSZ_64 && !src->expr.has_sym &&
            (src->expr.num < -0x80000000LL || src->expr.num > 0x7FFFFFFFLL)) {
            emit_rex_if_needed(1, 0, 0, dst->reg, 0);
            emit_byte((uint8_t)(0xB8U + (dst->reg & 7)));
            emit_le64((uint64_t)src->expr.num);
            return;
        }
        if (sz == RSZ_64 && src->expr.has_sym) {
            emit_rex_if_needed(1, 0, 0, dst->reg, 0);
            emit_byte(0xC7U);
            emit_modrm_op(0, dst, 4);
            emit_expr32(&src->expr, R_X86_64_32S);
            return;
        }
        if (sz == RSZ_32 && opt_64 && src->expr.has_sym) {
            emit_rex_if_needed(0, 0, 0, dst->reg, 0);
            emit_byte((uint8_t)(0xB8U + (dst->reg & 7)));
            emit_expr32(&src->expr, R_X86_64_32);
            return;
        }
        if (sz == RSZ_64) {
            emit_rex_if_needed(1, 0, 0, dst->reg, 0);
            emit_byte(0xC7U);
            emit_modrm_op(0, dst, 4);
            emit_le32((uint32_t)(int32_t)src->expr.num);
            return;
        }
        emit_prefix_and_rex(sz, 0, dst, byte_op);
        emit_byte((uint8_t)((byte_op ? 0xB0U : 0xB8U) + (dst->reg & 7)));
        if (byte_op) {
            if (src->expr.has_sym || src->expr.has_sym2 ||
                src->expr.is_local_ref != 0 || src->expr.is_local_ref2 != 0) {
                emit_abs_field(&src->expr, 1,
                               opt_64 ? R_X86_64_8 : R_386_8,
                               pc_reloc_type_for(1),
                               (int64_t)secs[cur_sec].len);
            } else {
                emit_byte((uint8_t)src->expr.num);
            }
        } else if (sz == RSZ_16) {
            emit_abs_field(&src->expr, 2,
                           opt_64 ? R_X86_64_16 : R_386_16,
                           pc_reloc_type_for(2),
                           (int64_t)secs[cur_sec].len);
        } else if (src->expr.has_sym || src->expr.has_sym2 ||
                   src->expr.is_local_ref != 0 || src->expr.is_local_ref2 != 0) {
            emit_expr32(&src->expr, opt_64 ? R_X86_64_32 : R_386_32);
        } else {
            emit_le32((uint32_t)src->expr.num);
        }
        return;
    }
    if (dst->special == 1 && src->kind == OP_IMM) {
        simm32_check("mov", sz, &src->expr);
        emit_seg_prefix(dst);
        if (opt_64 && sz == RSZ_64) emit_rex_if_needed(1, 0, 0, 0, 0);
        emit_byte(byte_op ? 0xC6U : 0xC7U);
        emit_byte(0x04U);
        emit_byte(0x25U);
        emit_le32((uint32_t)(int32_t)dst->expr.num);
        if (byte_op) {
            emit_abs_field(&src->expr, 1,
                           opt_64 ? R_X86_64_8 : R_386_8,
                           pc_reloc_type_for(1),
                           (int64_t)secs[cur_sec].len);
        } else if (sz == RSZ_16) {
            emit_abs_field(&src->expr, 2,
                           opt_64 ? R_X86_64_16 : R_386_16,
                           pc_reloc_type_for(2),
                           (int64_t)secs[cur_sec].len);
        } else {
            emit_abs_field(&src->expr, 4,
                           opt_64 ? R_X86_64_32S : R_386_32,
                           pc_reloc_type_for(4),
                           (int64_t)secs[cur_sec].len);
        }
        return;
    }
    if (src->kind == OP_IMM && dst->kind == OP_MEM) {
        int imm_sz = byte_op ? 1 : (sz == RSZ_16 ? 2 : 4);
        simm32_check("mov", sz, &src->expr);
        emit_prefix_and_rex(sz, 0, dst, byte_op);
        emit_byte(byte_op ? 0xC6U : 0xC7U);
        emit_modrm_op(0, dst, imm_sz);
        if (byte_op) {
            emit_abs_field(&src->expr, 1,
                           opt_64 ? R_X86_64_8 : R_386_8,
                           pc_reloc_type_for(1),
                           (int64_t)secs[cur_sec].len);
        } else if (sz == RSZ_16) {
            emit_abs_field(&src->expr, 2,
                           opt_64 ? R_X86_64_16 : R_386_16,
                           pc_reloc_type_for(2),
                           (int64_t)secs[cur_sec].len);
        } else {
            emit_abs_field(&src->expr, 4,
                           opt_64 ? R_X86_64_32S : R_386_32,
                           pc_reloc_type_for(4),
                           (int64_t)secs[cur_sec].len);
        }
        return;
    }
    if (src->kind == OP_REG) {
        emit_prefix_and_rex(sz, src->reg, dst, byte_op);
        emit_byte(byte_op ? 0x88U : 0x89U);
        emit_modrm_op((uint8_t)src->reg, dst, 0);
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_MEM) {
        emit_prefix_and_rex(sz, dst->reg, src, byte_op);
        emit_byte(byte_op ? 0x8AU : 0x8BU);
        emit_modrm_op((uint8_t)dst->reg, src, 0);
        return;
    }
    die_line("unsupported mov operand combination");
}

static int jcc_code(const char *mn)
{
    if (strcmp(mn, "je") == 0 || strcmp(mn, "jz") == 0) return 0x84;
    if (strcmp(mn, "jne") == 0 || strcmp(mn, "jnz") == 0) return 0x85;
    if (strcmp(mn, "jl") == 0 || strcmp(mn, "jnge") == 0) return 0x8C;
    if (strcmp(mn, "jle") == 0 || strcmp(mn, "jng") == 0) return 0x8E;
    if (strcmp(mn, "jg") == 0 || strcmp(mn, "jnle") == 0) return 0x8F;
    if (strcmp(mn, "jge") == 0 || strcmp(mn, "jnl") == 0) return 0x8D;
    if (strcmp(mn, "jb") == 0 || strcmp(mn, "jc") == 0 || strcmp(mn, "jnae") == 0) return 0x82;
    if (strcmp(mn, "jbe") == 0 || strcmp(mn, "jna") == 0) return 0x86;
    if (strcmp(mn, "ja") == 0 || strcmp(mn, "jnbe") == 0) return 0x87;
    if (strcmp(mn, "jae") == 0 || strcmp(mn, "jnc") == 0 || strcmp(mn, "jnb") == 0) return 0x83;
    if (strcmp(mn, "js") == 0) return 0x88;
    if (strcmp(mn, "jns") == 0) return 0x89;
    return -1;
}

static int setcc_code(const char *mn)
{
    if (strcmp(mn, "sete") == 0 || strcmp(mn, "setz") == 0) return 0x94;
    if (strcmp(mn, "setne") == 0 || strcmp(mn, "setnz") == 0) return 0x95;
    if (strcmp(mn, "setl") == 0) return 0x9C;
    if (strcmp(mn, "setle") == 0) return 0x9E;
    if (strcmp(mn, "setg") == 0) return 0x9F;
    if (strcmp(mn, "setge") == 0) return 0x9D;
    if (strcmp(mn, "setb") == 0 || strcmp(mn, "setc") == 0) return 0x92;
    if (strcmp(mn, "setbe") == 0) return 0x96;
    if (strcmp(mn, "seta") == 0) return 0x97;
    if (strcmp(mn, "setae") == 0 || strcmp(mn, "setnc") == 0) return 0x93;
    if (strcmp(mn, "setp") == 0) return 0x9A;
    if (strcmp(mn, "setnp") == 0) return 0x9B;
    if (strcmp(mn, "sets") == 0) return 0x98;
    if (strcmp(mn, "setns") == 0) return 0x99;
    if (strcmp(mn, "seto") == 0) return 0x90;
    if (strcmp(mn, "setno") == 0) return 0x91;
    return -1;
}

/* cmovcc condition code (0x40+cc is the 0F 4x opcode): QBE emits
 * cmovz/cmovnz/cmovl/... for integer selects and FP comparisons. */
static int cmovcc_code(const char *mn, char *out_suf)
{
    static const struct { const char *suf; int cc; } tab[] = {
        {"o",0},{"no",1},{"b",2},{"c",2},{"nae",2},{"ae",3},{"nb",3},
        {"nc",3},{"z",4},{"e",4},{"nz",5},{"ne",5},{"be",6},{"na",6},
        {"a",7},{"nbe",7},{"s",8},{"ns",9},{"p",10},{"np",11},
        {"pe",10},{"po",11},{"l",12},{"nge",12},{"ge",13},{"nl",13},
        {"le",14},{"ng",14},{"g",15},{"nle",15},{NULL,0}
    };
    if (strncmp(mn, "cmov", 4) != 0) return -1;
    const char *suf = mn + 4;
    /* optional size suffix after the condition: cmovzl/cmovzq/... */
    for (int i = 0; tab[i].suf != NULL; i++) {
        size_t sl = strlen(tab[i].suf);
        if (strncmp(suf, tab[i].suf, sl) == 0 &&
            (suf[sl] == '\0' || suf[sl] == 'b' || suf[sl] == 'w' ||
             suf[sl] == 'l' || suf[sl] == 'q') &&
            (suf[sl] == '\0' || suf[sl + 1] == '\0')) {
            if (out_suf != NULL) *out_suf = suf[sl];
            return tab[i].cc;
        }
    }
    return -1;
}

static void split_ops(char *argstr, char **out_ops, int maxops, int *out_n)
{
    int n = 0;
    char *p = skip_ws(argstr);
    while (*p != '\0' && n < maxops) {
        out_ops[n++] = p;
        int paren = 0;
        int in_sq = 0;
        int in_dq = 0;
        while (*p != '\0') {
            if (*p == '"' && !in_sq) in_dq = !in_dq;
            else if (*p == '\\' && in_dq && p[1] != '\0') p++;
            else if (*p == '\'' && !in_dq) in_sq = !in_sq;
            else if (!in_sq && !in_dq) {
                if (*p == '(') paren++;
                else if (*p == ')' && paren > 0) paren--;
                else if (*p == ',' && paren == 0) {
                    *p++ = '\0';
                    break;
                }
            }
            p++;
        }
        p = skip_ws(p);
    }
    *out_n = n;
}

static void strip_comment(char *line)
{
    int in_dq = 0;
    int in_sq = 0;
    for (char *p = line; *p != '\0'; p++) {
        if (*p == '"' && !in_sq) {
            in_dq = !in_dq;
        } else if (*p == '\\' && (in_dq || in_sq) && p[1] != '\0') {
            p++;
        } else if (*p == '\'' && !in_dq) {
            in_sq = !in_sq;
        } else if (!in_dq && !in_sq) {
            if (*p == '#' || (p[0] == '/' && p[1] == '/')) {
                *p = '\0';
                return;
            }
        }
    }
}

static void parse_string_bytes(const char *p, int nul_term)
{
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') { p++; continue; }
        if (*p != '"') break;
        p++;
        while (*p != '\0' && *p != '"') {
            uint8_t c = (uint8_t)*p++;
            if (c == '\\' && *p != '\0') {
                uint8_t e = (uint8_t)*p++;
                if (e == 'n') c = '\n';
                else if (e == 't') c = '\t';
                else if (e == 'r') c = '\r';
                else if (e == 'b') c = '\b';
                else if (e == 'f') c = '\f';
                else if (e == 'x') {
                    unsigned int v = 0;
                    for (int k = 0; k < 2 && isxdigit((unsigned char)*p); k++) {
                        uint8_t h = (uint8_t)*p++;
                        v = (v << 4) | (unsigned int)(isdigit(h) ? (h - '0')
                                                      : (tolower(h) - 'a' + 10));
                    }
                    c = (uint8_t)v;
                } else if (e >= '0' && e <= '7') {
                    unsigned int v = (unsigned int)(e - '0');
                    for (int k = 0; k < 2 && *p >= '0' && *p <= '7'; k++) {
                        v = (v << 3) | (unsigned int)(*p++ - '0');
                    }
                    c = (uint8_t)v;
                } else {
                    c = e;
                }
            }
            emit_byte(c);
        }
        if (*p == '"') p++;
        if (nul_term) emit_byte(0);
    }
}

static int rv_size_sym_idx(const char *name)
{
    for (size_t i = 0; i < nsym; i++) {
        if (strcmp(syms[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static int text_is_register(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '%') {
        const char *p = s;
        int id = 0, rip = 0, xmm = 0;
        enum reg_sz sz = RSZ_NONE;
        if (!parse_reg_tok(&p, &id, &sz, &rip, &xmm, NULL)) return 0;
        while (*p == ' ' || *p == '\t') p++;
        return *p == '\0';
    }
    size_t l = strlen(s);
    while (l > 0U && (s[l-1] == ' ' || s[l-1] == '\t')) l--;
    for (size_t i = 0; i < nequates; i++) {
        if (equates[i].is_reg && strlen(equates[i].name) == l &&
            strncmp(equates[i].name, s, l) == 0) return 1;
    }
    return 0;
}

static void do_set_directive(const char *name, const char *rhs)
{
    while (*rhs == ' ' || *rhs == '\t') rhs++;
    char *rc = xstrdup(rhs);
    char *tr = rc;
    while (*tr == ' ' || *tr == '\t') tr++;
    /* strip trailing # comment (outside quotes, simple) */
    {
        int dq = 0, sq = 0;
        for (char *q = tr; *q; q++) {
            if (*q == '"' && !sq) dq = !dq;
            else if (*q == '\'' && !dq) sq = !sq;
            else if (*q == '#' && !dq && !sq) { *q = '\0'; break; }
        }
    }
    size_t tl = strlen(tr);
    while (tl > 0U && (tr[tl-1] == ' ' || tr[tl-1] == '\t' ||
                       tr[tl-1] == '\r')) tr[--tl] = '\0';
    memmove(rc, tr, tl + 1U);
    if (text_is_register(rc)) {
        equate_set_reg(name, rc);
        free(rc);
        return;
    }
    const char *p = rc;
    struct expr_val ev;
    memset(&ev, 0, sizeof(ev));
    if (parse_expr(&p, &ev)) {
        int64_t val = 0;
        int ok = 0;
        if (!ev.has_sym && !ev.has_sym2 && !ev.is_local_ref && !ev.is_local_ref2) {
            val = ev.num;
            ok = 1;
        } else if (ev.has_sym2 && expr_try_resolve_diff(&ev, &val)) {
            ok = 1;
        } else if (ev.has_sym && !ev.has_sym2 && !ev.is_local_ref &&
                   strcmp(ev.sym, ".") == 0) {
            val = (int64_t)secs[cur_sec].len + ev.num;
            ok = 1;
        }
        if (!ok && ev.is_local_ref != 0 && !ev.has_sym && !ev.has_sym2 &&
            !ev.is_local_ref2 && cur_pass == 2) {
            int tsec = 0; uint64_t toff = 0;
            if (resolve_local_ref(&ev, &tsec, &toff) && tsec == cur_sec) {
                val = (int64_t)toff + ev.num;
                ok = 1;
            }
        }
        if (ok) {
            equate_set_num(name, val);
            free(rc);
            return;
        }
        /* Symbolic alias: .set name, sym[+off].
           If the target is defined, define name as a real symbol with the
           target's section/value/size/type (binding stays as explicitly
           set by .globl/.weak on name).  If the target is still undefined,
           record a transparent alias that expression parsing substitutes,
           matching GAS. */
        if (ev.has_sym && !ev.has_sym2 && ev.is_local_ref == 0 &&
            ev.is_local_ref2 == 0 && ev.reloc == 0) {
            char tgt[sizeof(ev.sym)];
            strncpy(tgt, ev.sym, sizeof(tgt) - 1U);
            tgt[sizeof(tgt) - 1U] = '\0';
            int64_t off = ev.num;
            for (int guard = 0; guard < 16; guard++) {
                int ti = -1;
                for (size_t si = 0; si < nsym; si++) {
                    if (strcmp(syms[si].name, tgt) == 0) {
                        ti = (int)si;
                        break;
                    }
                }
                if (ti < 0 || syms[ti].alias_to < 0) {
                    if (ti < 0) ti = find_or_add_sym(tgt);
                    break;
                }
                int nxt = syms[ti].alias_to;
                if (nxt < 0 || nxt >= (int)nsym) {
                    if (ti < 0) ti = find_or_add_sym(tgt);
                    break;
                }
                off += syms[ti].alias_add;
                strncpy(tgt, syms[nxt].name, sizeof(tgt) - 1U);
                tgt[sizeof(tgt) - 1U] = '\0';
            }
            int tidx = -1;
            for (size_t si = 0; si < nsym; si++) {
                if (strcmp(syms[si].name, tgt) == 0) {
                    tidx = (int)si;
                    break;
                }
            }
            if (tidx < 0) tidx = find_or_add_sym(tgt);
            int aidx = find_or_add_sym(name);
            int defined = (syms[tidx].sec >= 0 || syms[tidx].sec == -3 ||
                           syms[tidx].sec == -2);
            if (defined) {
                uint8_t keep_bind = syms[aidx].bind;
                syms[aidx].sec = syms[tidx].sec;
                syms[aidx].val = syms[tidx].val + (uint64_t)off;
                syms[aidx].size = syms[tidx].size;
                syms[aidx].type = syms[tidx].type;
                syms[aidx].type_set = syms[tidx].type_set;
                syms[aidx].bind = keep_bind;
                syms[aidx].alias_to = -1;
                syms[aidx].alias_add = 0;
            } else {
                syms[aidx].sec = -1;
                syms[aidx].val = 0;
                syms[aidx].size = 0;
                syms[aidx].alias_to = tidx;
                syms[aidx].alias_add = off;
            }
            struct equate *eq = equate_find(name);
            if (eq != NULL && !eq->is_reg) eq->disabled = 1;
            free(rc);
            return;
        }
        /* Expressions with operators over unresolved labels (rare):
           keep as numeric zero for compatibility with .size helpers. */
        equate_set_num(name, 0);
    } else {
        /* Expressions with operators over unresolved labels (rare):
           keep 0 so .size references remain valid. */
        equate_set_num(name, 0);
    }
    free(rc);
}

static int lookup_sym_sec_val(const char *name, int *sec, int64_t *val)
{
    if (strcmp(name, ".") == 0) {
        *sec = cur_sec;
        *val = (int64_t)secs[cur_sec].len;
        return 1;
    }
    for (size_t i = 0; i < nsym; i++) {
        if (strcmp(syms[i].name, name) == 0) {
            if (syms[i].sec >= 0 || syms[i].sec == -3) {
                *sec = syms[i].sec;
                *val = (int64_t)syms[i].val;
                return 1;
            }
            return 0;
        }
    }
    return 0;
}

static uint32_t abs_reloc_type_for(int sz)
{
    if (opt_64) {
        if (sz == 1) return R_X86_64_8;
        if (sz == 2) return R_X86_64_16;
        if (sz == 4) return R_X86_64_32;
        if (sz == 8) return R_X86_64_64;
    } else {
        if (sz == 1) return R_386_8;
        if (sz == 2) return R_386_16;
        if (sz == 4) return R_386_32;
    }
    return 0;
}

static uint32_t pc_reloc_type_for(int sz)
{
    if (opt_64) {
        if (sz == 1) return R_X86_64_PC8;
        if (sz == 2) return R_X86_64_PC16;
        if (sz == 4) return R_X86_64_PC32;
        if (sz == 8) return R_X86_64_PC64;
    } else {
        if (sz == 1) return R_386_PC8;
        if (sz == 2) return R_386_PC16;
        if (sz == 4) return R_386_PC32;
    }
    return 0;
}

static void emit_val_bytes(int sz, uint64_t v)
{
    for (int i = 0; i < sz; i++) emit_byte((uint8_t)((v >> (8 * i)) & 0xFFU));
}

/* In REL objects the addend is stored in the relocated field; in RELA
   objects GNU as leaves the field zero. */
static void emit_reloc_field(int sz, int64_t addend)
{
    if (opt_64) {
        for (int i = 0; i < sz; i++) emit_byte(0);
    } else {
        emit_val_bytes(sz, (uint64_t)addend);
    }
}

static int get_local_sym(int tsec, uint64_t toff)
{
    char sname[64];
    snprintf(sname, sizeof(sname), ".Lloc_%d_%llu", tsec,
             (unsigned long long)toff);
    int sidx = find_or_add_sym(sname);
    syms[sidx].sec = tsec;
    syms[sidx].val = toff;
    syms[sidx].bind = STB_LOCAL;
    return sidx;
}

static int resolve_local_dir(const struct expr_val *ev, int *tsec, uint64_t *toff)
{
    struct expr_val tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (ev->is_local_ref != 0) {
        tmp.is_local_ref = ev->is_local_ref;
        tmp.local_num = ev->local_num;
    } else if (ev->is_local_ref2 != 0) {
        tmp.is_local_ref = ev->is_local_ref2;
        tmp.local_num = ev->local_num2;
    } else return 0;
    return resolve_local_ref(&tmp, tsec, toff);
}

static void emit_data_expr(const struct expr_val *ev, int sz)
{
    if (sz <= 0) die_line("bad data directive size");
    uint32_t abs_t = abs_reloc_type_for(sz);
    uint32_t pc_t = pc_reloc_type_for(sz);
    if (ev->reloc == 2) die_line("@gotpcrel in a data directive is unsupported");
    emit_abs_field(ev, sz, abs_t, pc_t, (int64_t)secs[cur_sec].len);
}

static void switch_section(int ns)
{
    if (ns < 0 || ns >= nsecs) return;
    if (ns != cur_sec) prev_sec = cur_sec;
    cur_sec = ns;
    secs[ns].used = 1;
}

static int parse_section_flags_type(struct sec_buf *sb, char *rest)
{
    int had_type = 0;
    char *s = skip_ws(rest);
    if (*s == ',') s++;
    s = skip_ws(s);
    if (*s == '"') {
        s++;
        while (*s != '\0' && *s != '"') {
            char c = *s++;
            if (c == 'a') sb->sh_flags |= SHF_ALLOC;
            else if (c == 'w') sb->sh_flags |= SHF_WRITE;
            else if (c == 'x') sb->sh_flags |= SHF_EXECINSTR;
            else if (c == 'M') sb->sh_flags |= SHF_MERGE;
            else if (c == 'S') sb->sh_flags |= SHF_STRINGS;
        }
        if (*s == '"') s++;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == ',') s++;
        s = skip_ws(s);
    }
    if (*s == '@' || *s == '%') s++;
    if (isalpha((unsigned char)*s)) {
        char tbuf[32]; size_t ti = 0;
        while ((isalnum((unsigned char)*s) || *s == '_') && ti + 1U < sizeof(tbuf))
            tbuf[ti++] = (char)tolower((unsigned char)*s++);
        tbuf[ti] = '\0';
        had_type = 1;
        if (strcmp(tbuf, "nobits") == 0) sb->sh_type = SHT_NOBITS;
        else if (strcmp(tbuf, "note") == 0) sb->sh_type = SHT_NOTE;
        else if (strcmp(tbuf, "progbits") == 0) sb->sh_type = SHT_PROGBITS;
        else if (strcmp(tbuf, "init_array") == 0) sb->sh_type = 14;
        else if (strcmp(tbuf, "fini_array") == 0) sb->sh_type = 15;
        else if (strcmp(tbuf, "preinit_array") == 0) sb->sh_type = 16;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == ',') s++;
        s = skip_ws(s);
    }
    if (isdigit((unsigned char)*s)) {
        char *e = NULL;
        unsigned long v = strtoul(s, &e, 0);
        if (e != s) { sb->entsize = v; if (!sb->sh_align) sb->sh_align = 1; }
    }
    return had_type;
}

static int parse_section_spec(struct sec_buf *sb, char *rest, int set_attrs)
{
    char *s = skip_ws(rest);
    char namebuf[256];
    const char *nm = s;
    if (*s == '"') {
        s++;
        size_t ni = 0;
        while (*s != '\0' && *s != '"') {
            if (*s == '\\' && s[1] != '\0') s++;
            if (ni + 1U < sizeof(namebuf)) namebuf[ni++] = *s;
            s++;
        }
        namebuf[ni] = '\0';
        if (*s == '"') s++;
        nm = namebuf;
        rest = s;
    } else {
        size_t ni = 0;
        while (*s != '\0' && *s != ',' && *s != ' ' && *s != '\t' &&
               ni + 1U < sizeof(namebuf)) namebuf[ni++] = *s++;
        namebuf[ni] = '\0';
        nm = namebuf;
        rest = s;
    }
    int idx = sec_get_or_add(nm);
    if (set_attrs) {
        struct sec_buf *sb2 = &secs[idx];
        parse_section_flags_type(sb2, rest);
        /* GAS treats .bss / .bss.* declared without an explicit type as
           SHT_NOBITS (kernel .section ".bss..page_aligned", "aw"). */
        if (strncmp(nm, ".bss", 4) == 0 && (nm[4] == '\0' || nm[4] == '.') &&
            sb2->sh_type == SHT_PROGBITS)
            sb2->sh_type = SHT_NOBITS;
    }
    if (sb) *sb = secs[idx];
    return idx;
}

static void handle_directive(const char *dir, char *rest)
{
    if (strcmp(dir, ".text") == 0) {
        switch_section(SEC_TEXT);
    } else if (strcmp(dir, ".rodata") == 0) {
        switch_section(SEC_RODATA);
    } else if (strcmp(dir, ".data") == 0) {
        switch_section(SEC_DATA);
    } else if (strcmp(dir, ".bss") == 0) {
        switch_section(SEC_BSS);
    } else if (strcmp(dir, ".section") == 0 || strcmp(dir, ".pushsection") == 0) {
        int idx = parse_section_spec(NULL, rest, 1);
        if (strcmp(dir, ".pushsection") == 0) {
            if (sec_stack_sp >= 64) die_line(".pushsection stack overflow");
            sec_stack[sec_stack_sp++] = cur_sec;
        }
        switch_section(idx);
    } else if (strcmp(dir, ".popsection") == 0) {
        if (sec_stack_sp <= 0) die_line(".popsection without .pushsection");
        int ns = sec_stack[--sec_stack_sp];
        if (ns != cur_sec) prev_sec = cur_sec;
        cur_sec = ns;
        secs[ns].used = 1;
    } else if (strcmp(dir, ".previous") == 0) {
        int t = cur_sec;
        cur_sec = prev_sec;
        prev_sec = t;
        secs[cur_sec].used = 1;
    } else if (strcmp(dir, ".code16") == 0 || strcmp(dir, ".code16gcc") == 0) {
        code16_mode = 1;
        code16gcc_mode = (strcmp(dir, ".code16gcc") == 0);
        code32_mode = 0; code64_mode = 0;
    } else if (strcmp(dir, ".code32") == 0) {
        code16_mode = 0; code16gcc_mode = 0; code32_mode = 1; code64_mode = 0;
    } else if (strcmp(dir, ".code64") == 0) {
        code16_mode = 0; code16gcc_mode = 0; code32_mode = 0; code64_mode = 1;
    } else if (strcmp(dir, ".globl") == 0 || strcmp(dir, ".global") == 0 ||
               strcmp(dir, ".weak") == 0) {
        char *s = skip_ws(rest);
        char namebuf[128];
        if (*s == '"') {
            /* QBE quotes .globl targets whose names start with '.'. */
            s++;
            size_t ni = 0;
            while (*s != '\0' && *s != '"' && ni + 1U < sizeof(namebuf)) {
                char c = *s++;
                if (c == '\\' && *s != '\0') c = *s++;
                namebuf[ni++] = c;
            }
            namebuf[ni] = '\0';
            s = namebuf;
        } else {
            char *end = s;
            while (isalnum((unsigned char)*end) || *end == '_' || *end == '.') end++;
            *end = '\0';
        }
        int idx = find_or_add_sym(s);
        syms[idx].bind = (strcmp(dir, ".weak") == 0) ? STB_WEAK : STB_GLOBAL;
    } else if (strcmp(dir, ".hidden") == 0 || strcmp(dir, ".protected") == 0 ||
               strcmp(dir, ".internal") == 0) {
        /* Visibility (STV_* in st_other): Cproc-Linux ld is a static,
           fixed-base linker that never consults st_other, and every
           link is intra-image, so hidden/protected/internal have no
           observable effect here.  Accept and ignore (QBE itself only
           emits these for asm()/attribute-hidden symbols). */
        return;
    } else if (strcmp(dir, ".type") == 0) {
        char *p = skip_ws(rest);
        char namebuf[128];
        size_t ni = 0;
        while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t' &&
               ni + 1U < sizeof(namebuf)) namebuf[ni++] = *p++;
        namebuf[ni] = '\0';
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '@' || *p == '%' || *p == '$') p++;
        char tbuf[32]; size_t ti = 0;
        while ((isalnum((unsigned char)*p) || *p == '_') && ti + 1U < sizeof(tbuf))
            tbuf[ti++] = (char)tolower((unsigned char)*p++);
        tbuf[ti] = '\0';
        int tval = -1;
        if (strcmp(tbuf, "function") == 0 || strcmp(tbuf, "func") == 0 ||
            strcmp(tbuf, "stt_func") == 0) tval = STT_FUNC;
        else if (strcmp(tbuf, "object") == 0 || strcmp(tbuf, "stt_object") == 0)
            tval = STT_OBJECT;
        else if (strcmp(tbuf, "notype") == 0 || strcmp(tbuf, "stt_notype") == 0)
            tval = STT_NOTYPE;
        else if (strcmp(tbuf, "common") == 0 || strcmp(tbuf, "stt_common") == 0)
            tval = STT_OBJECT;
        if (tval >= 0) {
            int idx = find_or_add_sym(namebuf);
            syms[idx].type = (uint8_t)tval;
            syms[idx].type_set = 1;
        }
    } else if (strcmp(dir, ".size") == 0) {
        char *p = skip_ws(rest);
        char namebuf[128];
        size_t ni = 0;
        while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t' &&
               ni + 1U < sizeof(namebuf)) namebuf[ni++] = *p++;
        namebuf[ni] = '\0';
        while (*p == ' ' || *p == '\t') p++;
        if (*p != ',') die_line("bad .size directive");
        p++;
        struct expr_val ev;
        const char *ep = p;
        int64_t val = 0;
        if (parse_expr(&ep, &ev) && ev.reloc == 0) {
            int ok = try_resolve_abs_const(&ev, &val);
            if (!ok) {
                /* evaluate against current section offsets for dot/label
                   differences even if pass-1 ordering hid a label */
                int64_t cv = 0;
                if (ev.has_sym && ev.has_sym2 &&
                    expr_try_resolve_diff(&ev, &cv)) { val = cv; ok = 1; }
            }
            if (ok) {
                int idx = find_or_add_sym(namebuf);
                syms[idx].size = (uint64_t)val;
            }
        }
    } else if (strcmp(dir, ".local") == 0 || strcmp(dir, ".extern") == 0 ||
               strcmp(dir, ".type") == 0 || strcmp(dir, ".size") == 0 ||
               strcmp(dir, ".file") == 0 || strcmp(dir, ".ident") == 0) {
        return;
    } else if (strcmp(dir, ".fill") == 0) {
        const char *p = rest;
        int64_t rep = 0, fsz = 1, fval = 0;
        const char *ep = NULL;
        if (!dir_eval_expr(p, &ep, &rep)) die_line("bad .fill repeat count");
        p = ep;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') {
            if (!dir_eval_expr(p + 1, &ep, &fsz)) die_line("bad .fill size");
            p = ep;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') {
                if (!dir_eval_expr(p + 1, &ep, &fval)) die_line("bad .fill value");
            }
        }
        if (rep < 0) die_line("negative .fill repeat count");
        if (fsz < 0 || fsz > 16) die_line("bad .fill size");
        if (rep > 40000000LL) die_line(".fill count too large");
        for (int64_t i = 0; i < rep; i++) {
            uint64_t v = (uint64_t)fval;
            for (int64_t b = 0; b < fsz; b++)
                emit_byte((uint8_t)((v >> (8 * b)) & 0xFFU));
        }
    } else if (strcmp(dir, ".align") == 0 || strcmp(dir, ".balign") == 0 ||
               strcmp(dir, ".p2align") == 0) {
        const char *p = skip_ws(rest);
        int64_t av = 0;
        const char *ep = NULL;
        if (!dir_eval_expr(p, &ep, &av)) die_line("bad alignment expression");
        uint32_t al;
        if (strcmp(dir, ".p2align") == 0) {
            if (av < 0 || av > 24) die_line(".p2align exponent too large");
            al = 1U << (uint32_t)av;
        } else if (opt_riscv && strcmp(dir, ".align") == 0) {
            if (av <= 0 || av > 24) die_line("RISC-V .align exponent too large");
            al = 1U << (uint32_t)av;
        } else {
            if (av <= 0) al = 1U;
            else if (av > (1LL << 28)) die_line("alignment too large");
            else al = (uint32_t)av;
        }
        int has_fill = 0;
        uint8_t fill = 0;
        p = ep;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') {
            int64_t fv = 0;
            if (!dir_eval_expr(p + 1, NULL, &fv)) die_line("bad alignment fill");
            has_fill = 1;
            fill = (uint8_t)fv;
        }
        emit_align_fill(al, has_fill, fill);
    } else if (strcmp(dir, ".byte") == 0 || strcmp(dir, ".word") == 0 ||
               strcmp(dir, ".short") == 0 || strcmp(dir, ".long") == 0 ||
               strcmp(dir, ".int") == 0 || strcmp(dir, ".4byte") == 0 ||
               strcmp(dir, ".quad") == 0 || strcmp(dir, ".octa") == 0) {
        int sz;
        if (strcmp(dir, ".byte") == 0) sz = 1;
        else if (strcmp(dir, ".short") == 0) sz = 2;
        else if (strcmp(dir, ".word") == 0) sz = opt_riscv ? 4 : 2;
        else if (strcmp(dir, ".quad") == 0) sz = 8;
        else if (strcmp(dir, ".octa") == 0) sz = 16;
        else sz = 4;
        if (strcmp(dir, ".octa") == 0) {
            const char *p = skip_ws(rest);
            /* GAS allows comma-separated 128-bit values on one line, as in
               the kernel's `\t.octa mask, mask` shuffle constants. */
            for (;;) {
                if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
                    const char *q = p + 2;
                    uint64_t lo = 0, hi = 0;
                    int nd = 0;
                    while (isxdigit((unsigned char)*q)) {
                        unsigned d;
                        char c = *q++;
                        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
                        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
                        else d = (unsigned)(c - 'A' + 10);
                        uint64_t nh = (hi << 4) | (lo >> 60);
                        lo = (lo << 4) | d;
                        hi = nh;
                        if (++nd > 32) die_line(".octa literal too large");
                    }
                    emit_le64(lo);
                    emit_le64(hi);
                    p = q;
                } else {
                    struct expr_val ev;
                    const char *p2 = p;
                    if (!parse_expr(&p2, &ev)) die_line("bad .octa value");
                    p = p2;
                    emit_le64((uint64_t)ev.num);
                    emit_le64(ev.num < 0 ? ~0ULL : 0ULL);
                }
                while (*p == ' ' || *p == '\t') p++;
                if (*p != ',') break;
                p++;
                while (*p == ' ' || *p == '\t') p++;
            }
            return;
        }
        const char *p = rest;
        while (*p != '\0') {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '\0') break;
            struct expr_val ev;
            if (!parse_expr(&p, &ev)) die_line("bad data directive expression");
            if (ev.reloc == 2) die_line("@gotpcrel in a data directive is unsupported");
            emit_data_expr(&ev, sz);
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
            else break;
        }
    } else if (strcmp(dir, ".ascii") == 0) {
        parse_string_bytes(skip_ws(rest), 0);
    } else if (strcmp(dir, ".asciz") == 0 || strcmp(dir, ".string") == 0) {
        parse_string_bytes(skip_ws(rest), 1);
    } else if (strcmp(dir, ".zero") == 0 || strcmp(dir, ".skip") == 0 ||
               strcmp(dir, ".space") == 0) {
        const char *p = skip_ws(rest);
        int64_t n = 0;
        const char *ep = NULL;
        if (!dir_eval_expr(p, &ep, &n)) die_line("bad .skip/.zero count");
        uint8_t fill = 0;
        p = ep;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') {
            int64_t fv = 0;
            if (!dir_eval_expr(p + 1, &ep, &fv)) die_line("bad .skip/.zero fill");
            fill = (uint8_t)fv;
        }
        if (n < 0) die_line("negative .skip/.zero count");
        if (n > 200000000LL) die_line(".skip count too large");
        for (int64_t i = 0; i < n; i++) emit_byte(fill);
    } else if (strcmp(dir, ".org") == 0) {
        const char *p = skip_ws(rest);
        int64_t target = 0;
        const char *ep = NULL;
        if (!dir_eval_expr(p, &ep, &target)) die_line("bad .org expression");
        if (target < 0) die_line("negative .org target");
        uint8_t fill = 0;
        while (*ep == ' ' || *ep == '\t') ep++;
        if (*ep == ',') {
            int64_t fv = 0;
            if (!dir_eval_expr(ep + 1, NULL, &fv)) die_line("bad .org fill");
            fill = (uint8_t)fv;
        }
        while ((int64_t)secs[cur_sec].len < target) emit_byte(fill);
        if ((int64_t)secs[cur_sec].len > target)
            die_line(".org moves backwards");
    } else if (strcmp(dir, ".set") == 0 || strcmp(dir, ".equ") == 0) {
        char *s = skip_ws(rest);
        char *comma = strchr(s, ',');
        if (comma == NULL) die_line("bad .set");
        *comma = '\0';
        char *nm = s;
        size_t nl = strlen(nm);
        while (nl > 0U && (nm[nl - 1U] == ' ' || nm[nl - 1U] == '\t')) {
            nm[--nl] = '\0';
        }
        do_set_directive(nm, comma + 1);
    } else if (strcmp(dir, ".error") == 0 || strcmp(dir, ".fail") == 0) {
        fprintf(stderr, "as:%d: .error %s\n", cur_line, skip_ws(rest));
        exit(1);
    } else if (strcmp(dir, ".incbin") == 0) {
        char *s = skip_ws(rest);
        if (*s != '"') die_line("bad .incbin");
        s++;
        char *endq = strchr(s, '"');
        if (endq == NULL) die_line("bad .incbin");
        *endq = '\0';
        int fd = open(s, O_RDONLY);
        if (fd < 0) die_line("cannot open .incbin file");
        uint8_t buf[512];
        ssize_t nr;
        while ((nr = read(fd, buf, sizeof(buf))) > 0) {
            for (ssize_t bi = 0; bi < nr; bi++) emit_byte(buf[bi]);
        }
        close(fd);
    } else if (strcmp(dir, ".comm") == 0 || strcmp(dir, ".lcomm") == 0) {
        char *s = skip_ws(rest);
        char *comma = strchr(s, ',');
        if (comma == NULL) die_line("bad .comm");
        *comma++ = '\0';
        uint64_t sz = (uint64_t)strtoul(skip_ws(comma), NULL, 0);
        int idx = find_or_add_sym(s);
        if (strcmp(dir, ".comm") == 0) {
            syms[idx].bind = STB_GLOBAL;
            syms[idx].sec  = -2;
            syms[idx].val  = 8;
            syms[idx].size = sz;
        } else {
            int saved = cur_sec;
            cur_sec = SEC_BSS;
            emit_align(4);
            syms[idx].sec  = SEC_BSS;
            syms[idx].val  = secs[SEC_BSS].len;
            syms[idx].size = sz;
            syms[idx].type = STT_OBJECT;
            secs[SEC_BSS].len += (size_t)sz;
            cur_sec = saved;
        }
    }
}

/* -------------------------------------------------------------------------
 * RISC-V 64 backend (opt-in -mriscv, Stages S1/S2/S4).
 *
 * Scope: the QBE kern-pipe subset (55 mnemonics, no compressed forms),
 * the hand-written .S set (CSR/AMO/FP moves), and the QBE rv64 FP
 * optab set (arith/compare/convert, Stage S4).  Encodings match riscv64-unknown-elf-as
 * -mno-relax byte-for-byte on that corpus:
 *   - explicit %pcrel_hi/%pcrel_lo pairs (QBE medany) -> PCREL_HI20 /
 *     PCREL_LO12_I relocs against the named symbol / anchor label;
 *   - `call sym` -> auipc ra + R_RISCV_CALL_PLT, jalr ra,ra,0 (GAS
 *     -mno-relax form; a synthesised PCREL pair would also link but
 *     would NOT match GNU object relocs, which this stage requires);
 *   - load  `ld rd, sym[+off]` -> auipc rd,%pcrel_hi(sym) +
 *     ld rd,0(rd) with PCREL_LO12_I against a synthesised anchor;
 *   - store `sd rs, sym[+off], rt` -> auipc rt,%pcrel_hi(sym) +
 *     sd rs,0(rt) with PCREL_LO12_S against a synthesised anchor;
 *   - `la rd, sym` -> auipc/addi %pcrel pair (synthesised anchor);
 *   - branches/jumps to named symbols -> BRANCH/JAL reloc (imm 0),
 *     even same-section (GAS does this for non-.L symbols); targets
 *     that are .L* labels or numeric locals in this section resolve
 *     internally with no reloc (GAS discards .L labels);
 *   - `li` expansion replicates GAS load_const chunking exactly
 *     (verified against GNU as for all distinct kern-pipe constants
 *     plus randomised int64 values);
 *   - R-type mnemonics with an immediate third operand take their
 *     I-type form (add->addi, xor->xori, and->andi, or->ori, slt->slti,
 *     sltu->sltiu, sll/srl/sra(+w) shifts, addw->addiw), as GAS does;
 *     `sub rd,rs,imm` and M-extension immediates are GAS errors and
 *     die here too.
 * Compressed instructions are never emitted (all forms are 4 bytes),
 * so sizes are pass-independent except `li`, whose length is a pure
 * function of the constant.
 * ------------------------------------------------------------------------- */

enum rv_op_kind {
    RVK_NONE = 0, RVK_REG, RVK_FPREG, RVK_IMM, RVK_MEM, RVK_SYM,
    RVK_PHI, RVK_PLO, RVK_HI, RVK_LO
};

struct rv_op {
    int              kind;
    int              reg;     /* GP/FP register id */
    int              memreg;  /* base GP reg for RVK_MEM, -1 if none */
    struct expr_val  expr;    /* imm / sym+addend / disp / pair target */
};

static int rv_gp_reg(const char *s)
{
    static const char *const names[32] = {
        "zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
        "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
        "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
        "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"
    };
    if (s[0] == 'x' && s[1] != '\0') {
        char *e = NULL;
        long v = strtol(s + 1, &e, 10);
        if (e != s + 1 && *e == '\0' && v >= 0 && v < 32 && s[1] != '0')
            return (int)v;
        if (e != s + 1 && *e == '\0' && v == 0 && strcmp(s, "x0") == 0)
            return 0;
        return -1;
    }
    if (strcmp(s, "fp") == 0) return 8;
    for (int i = 0; i < 32; i++) {
        if (strcmp(s, names[i]) == 0) return i;
    }
    return -1;
}

static int rv_fp_reg(const char *s)
{
    /* ABI numbering: ft0..7=f0..7, fs0..1=f8..9, fa0..7=f10..17,
     * fs2..11=f18..27, ft8..11=f28..31. */
    if (s[0] != 'f' || s[1] == '\0') return -1;
    if (s[1] >= '0' && s[1] <= '9') {
        /* Numeric FP register names f0..f31. */
        char *e0 = NULL;
        long w = strtol(s + 1, &e0, 10);
        if (e0 != s + 1 && *e0 == '\0' && w >= 0 && w < 32) return (int)w;
        return -1;
    }
    char *e = NULL;
    long v = strtol(s + 2, &e, 10);
    if (e == s + 2 || *e != '\0' || v < 0) return -1;
    if (s[1] == 't') {
        if (v < 8) return (int)v;
        if (v < 12) return 28 + (int)v - 8;
    } else if (s[1] == 'a') {
        if (v < 8) return 10 + (int)v;
    } else if (s[1] == 's') {
        if (v < 2) return 8 + (int)v;
        if (v < 12) return 18 + (int)v - 2;
    }
    return -1;
}

static void rv_trim(char *s, char **out)
{
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    size_t l = strlen(p);
    while (l > 0U && (p[l - 1U] == ' ' || p[l - 1U] == '\t')) p[--l] = '\0';
    *out = p;
}

static void rv_parse_op(const char *str, struct rv_op *op)
{
    memset(op, 0, sizeof(*op));
    op->memreg = -1;
    char buf[512];
    size_t vl = strlen(str);
    if (vl >= sizeof(buf)) die_line("RISC-V operand too long");
    memcpy(buf, str, vl + 1U);
    char *s = buf;
    rv_trim(s, &s);
    if (*s == '\0') { op->kind = RVK_NONE; return; }

    static const struct { const char *pre; int kind; } prefs[] = {
        { "%pcrel_hi(", RVK_PHI }, { "%pcrel_lo(", RVK_PLO },
        { "%hi(", RVK_HI }, { "%lo(", RVK_LO }, { NULL, 0 }
    };
    for (int i = 0; prefs[i].pre != NULL; i++) {
        size_t pl = strlen(prefs[i].pre);
        if (strncmp(s, prefs[i].pre, pl) == 0) {
            const char *p = s + pl;
            if (!parse_expr(&p, &op->expr))
                die_line("bad RISC-V pcrel/hi/lo operand");
            while (*p == ' ' || *p == '\t') p++;
            if (*p != ')') die_line("expected ')' in RISC-V pcrel operand");
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '\0') die_line("trailing junk in RISC-V pcrel operand");
            if (!op->expr.has_sym)
                die_line("RISC-V %pcrel/%hi/%lo operand needs a symbol");
            op->kind = prefs[i].kind;
            return;
        }
    }
    if (strncmp(s, "%tprel", 6) == 0 || strncmp(s, "%got", 4) == 0)
        die_line("RISC-V TLS/GOT operand unsupported (no TLS in Cproc-Linux)");

    int gr = rv_gp_reg(s);
    if (gr >= 0) { op->kind = RVK_REG; op->reg = gr; return; }
    int fr = rv_fp_reg(s);
    if (fr >= 0) { op->kind = RVK_FPREG; op->reg = fr; return; }

    char *lp = strchr(s, '(');
    if (lp != NULL) {
        /* Memory operand: disp(reg).  Disp may be empty (= 0), a
         * numeric expression, or (rarely) a symbol expression.
         * A parenthesised immediate such as `(0x2A << 8)` or
         * `(1 << 11)` also contains '(', but the parenthesised text
         * is not a register: only treat this as a memory operand
         * when the text inside the (final) parens is a GP register,
         * otherwise fall through to expression parsing. */
        char *rp = strrchr(lp, ')');
        if (rp == NULL) die_line("bad RISC-V memory operand");
        int is_mem = 0;
        {
            char savec = *rp;
            *rp = '\0';
            char *chk = lp + 1;
            rv_trim(chk, &chk);
            if (rv_gp_reg(chk) >= 0) is_mem = 1;
            *rp = savec;
        }
        if (!is_mem) goto rv_expr_operand;
        for (char *q = rp + 1; *q != '\0'; q++) {
            if (*q != ' ' && *q != '\t')
                die_line("trailing junk in RISC-V memory operand");
        }
        *rp = '\0';
        char *regpart = lp + 1;
        rv_trim(regpart, &regpart);
        if (*lp == '\0' || lp == s) {
            op->expr.num = 0;
        } else {
            *lp = '\0';
            char *dpart = s;
            rv_trim(dpart, &dpart);
            if (*dpart != '\0') {
                const char *p = dpart;
                if (!parse_expr(&p, &op->expr))
                    die_line("bad RISC-V memory displacement");
                while (*p == ' ' || *p == '\t') p++;
                if (*p != '\0')
                    die_line("trailing junk in RISC-V displacement");
            }
        }
        int mr = rv_gp_reg(regpart);
        if (mr < 0) die_line("bad RISC-V base register");
        op->memreg = mr;
        op->kind = RVK_MEM;
        return;
    }

rv_expr_operand:
    {
        const char *p = s;
        if (!parse_expr(&p, &op->expr)) die_line("bad RISC-V operand");
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '\0') die_line("trailing junk in RISC-V operand");
        op->kind = (op->expr.has_sym || op->expr.has_sym2 ||
                    op->expr.is_local_ref != 0) ? RVK_SYM : RVK_IMM;
    }
}

static void rv_need_reg(const struct rv_op *op, const char *what)
{
    if (op->kind != RVK_REG) die_line(what);
}

static int64_t rv_imm12(const struct rv_op *op)
{
    if (op->kind != RVK_IMM && op->kind != RVK_SYM && op->kind != RVK_MEM)
        die_line("bad RISC-V immediate operand");
    if (op->expr.has_sym || op->expr.has_sym2 || op->expr.is_local_ref)
        die_line("symbolic RISC-V immediate unsupported here");
    if (op->expr.num < -2048 || op->expr.num > 2047)
        die_line("RISC-V imm12 out of range");
    return op->expr.num;
}

static uint32_t rv_enc_r(uint32_t f7, int rs2, int rs1, uint32_t f3,
                         int rd, uint32_t opc)
{
    return (f7 << 25) | ((uint32_t)rs2 << 20) | ((uint32_t)rs1 << 15) |
           (f3 << 12) | ((uint32_t)rd << 7) | opc;
}

static uint32_t rv_enc_i(int64_t imm12, int rs1, uint32_t f3, int rd,
                         uint32_t opc)
{
    return (((uint32_t)imm12 & 0xFFFU) << 20) | ((uint32_t)rs1 << 15) |
           (f3 << 12) | ((uint32_t)rd << 7) | opc;
}

static uint32_t rv_enc_s(int64_t imm, int rs2, int rs1, uint32_t f3,
                         uint32_t opc)
{
    uint32_t u = (uint32_t)imm & 0xFFFU;
    return (((u >> 5) & 0x7FU) << 25) | ((uint32_t)rs2 << 20) |
           ((uint32_t)rs1 << 15) | (f3 << 12) | ((u & 0x1FU) << 7) | opc;
}

static uint32_t rv_enc_b(int64_t off, int rs2, int rs1, uint32_t f3)
{
    uint32_t u = (uint32_t)off;
    return (((u >> 12) & 1U) << 31) | (((u >> 5) & 0x3FU) << 25) |
           ((uint32_t)rs2 << 20) | ((uint32_t)rs1 << 15) |
           (f3 << 12) | (((u >> 1) & 0xFU) << 8) |
           (((u >> 11) & 1U) << 7) | 0x63U;
}

static uint32_t rv_enc_j(int64_t off, int rd)
{
    uint32_t u = (uint32_t)off;
    return (((u >> 20) & 1U) << 31) | (((u >> 1) & 0x3FFU) << 21) |
           (((u >> 11) & 1U) << 20) | (((u >> 12) & 0xFFU) << 12) |
           ((uint32_t)rd << 7) | 0x6FU;
}

static void rv_check_branch_range(int64_t off, int is_jal)
{
    if (is_jal) {
        if (off < -1048576 || off > 1048574)
            die_line("RISC-V jal target out of ±1MiB range");
    } else {
        if (off < -4096 || off > 4094)
            die_line("RISC-V branch target out of ±4KiB range");
    }
    if ((off & 1) != 0) die_line("RISC-V branch target misaligned");
}

static int rv_find_sym(const char *name)
{
    for (size_t i = 0; i < nsym; i++) {
        if (strcmp(syms[i].name, name) == 0) return (int)i;
    }
    return -1;
}

/* Resolve a PC-relative branch/jump target expression.  Must be called
 * BEFORE emitting the instruction word (add_reloc stamps the current
 * section length, i.e. the instruction offset).  Returns the encoded
 * displacement (0 when a reloc was emitted). */
static int64_t rv_pc_rel_target(const struct expr_val *ev, int is_jal,
                                uint64_t pc)
{
    uint32_t rtype = is_jal ? R_RISCV_JAL_ZX : R_RISCV_BRANCH_ZX;
    if (ev->has_sym2) die_line("RISC-V branch to a symbol difference unsupported");
    if (ev->is_local_ref != 0 && !ev->has_sym) {
        if (cur_pass != 2) return 0;
        int tsec = 0;
        uint64_t toff = 0;
        if (!resolve_local_ref(ev, &tsec, &toff))
            die_line("undefined numeric label");
        if (tsec != cur_sec)
            die_line("numeric label in another section (RISC-V)");
        int64_t off = (int64_t)toff + ev->num - (int64_t)pc;
        rv_check_branch_range(off, is_jal);
        return off;
    }
    if (ev->has_sym) {
        const char *name = ev->sym;
        int is_dotl = (name[0] == '.' && name[1] == 'L');
        if (is_dotl) {
            if (cur_pass != 2) return 0;
            int idx = rv_find_sym(name);
            if (idx < 0 || syms[idx].sec < 0)
                die_line("undefined local label (RISC-V branch)");
            if (syms[idx].sec == cur_sec) {
                int64_t off = (int64_t)syms[idx].val + ev->num -
                              (int64_t)pc;
                rv_check_branch_range(off, is_jal);
                return off;
            }
            add_reloc(idx, rtype, ev->num);
            /* GAS still fills the imm field with S+A-P (using the
             * known in-file value, 0 for undef) under the reloc;
             * the linker overwrites it.  Mirror that. */
            return (int64_t)syms[idx].val + ev->num - (int64_t)pc;
        }
        int idx = find_or_add_sym(name);
        if (cur_pass == 2) add_reloc(idx, rtype, ev->num);
        return (int64_t)syms[idx].val + ev->num - (int64_t)pc;
    }
    {
        int64_t off = ev->num - (int64_t)pc;
        if (cur_pass == 2) rv_check_branch_range(off, is_jal);
        return off;
    }
}

/* Synthesised PC-relative anchor label at the current offset (the
 * auipc a load/store/la sequence is about to emit).  Name encodes
 * section+offset so pass 2 creation is deterministic and unique. */
static int rv_synth_anchor(void)
{
    char name[64];
    /* Counter is reset per pass (reset_secs_for_pass) so names are
     * stable across layout iterations; the value is restamped. */
    snprintf(name, sizeof(name), ".Lrvla%d_%d", cur_sec,
             ++rv_anchor_counter);
    int idx = find_or_add_sym(name);
    syms[idx].sec  = cur_sec;
    syms[idx].val  = secs[cur_sec].len;
    syms[idx].bind = STB_LOCAL;
    syms[idx].type = STT_NOTYPE;
    return idx;
}

/* --- li expansion (GAS load_const chunking, verified empirically) --- */

static int64_t rv_floor_div4096(int64_t x)
{
    if (x >= 0) return x / 4096;
    return -(((-x) + 4095) / 4096);
}

static int64_t rv_asr64(int64_t x, int k)
{
    if (k <= 0) return x;
    if (x >= 0) return x >> k;
    {
        uint64_t m = (uint64_t)(-(x + 1)) + 1U; /* -x, no overflow */
        uint64_t q = (m + ((1ULL << k) - 1U)) >> k;
        return -(int64_t)q;
    }
}

static void rv_emit_lui_addiw(int rd, int64_t v)
{
    /* v fits in signed 32 bits: lui+addiw, omitting a zero part. */
    int64_t hi = rv_floor_div4096(v + 2048);
    int64_t lo = v - hi * 4096;
    uint32_t hi20 = (uint32_t)hi & 0xFFFFFU;
    if (hi20 != 0U)
        emit_le32((hi20 << 12) | ((uint32_t)rd << 7) | 0x37U);
    if (lo != 0 || hi20 == 0U)
        emit_le32(rv_enc_i(lo, rd, 0, rd, 0x1BU));
}

static void rv_emit_li(int rd, int64_t v)
{
    if (v >= -2048 && v <= 2047) {
        emit_le32(rv_enc_i(v, 0, 0, rd, 0x13U));
        return;
    }
    if (v >= -2147483648LL && v <= 2147483647LL) {
        rv_emit_lui_addiw(rd, v);
        return;
    }
    /* 64-bit constant: peel signed chunks off the low end.  Each chunk
     * starts 12 bits wide and extends while the next bit equals the
     * chunk sign bit (bit 11), so the chunk value always fits an
     * addi imm12.  The remainder (int64 wraparound, arithmetic shift)
     * is the next higher chunk; emission is most-significant first.
     * A zero chunk emits its slli but no addi (GAS does the same). */
    struct { int64_t chunk; int k; } chunks[8];
    int nch = 0;
    int64_t rem = v;
    while (rem < -2147483648LL || rem > 2147483647LL) {
        uint64_t u = (uint64_t)rem;
        int sign = (int)((u >> 11) & 1U);
        int k = 12;
        while (k < 63 && (int)((u >> k) & 1U) == sign) k++;
        uint64_t low = u & ((k >= 64) ? ~0ULL : (((1ULL << k) - 1ULL)));
        int64_t chunk;
        if (((low >> (k - 1)) & 1ULL) != 0ULL) {
            uint64_t se = low | (~0ULL << k);
            chunk = (int64_t)se;
        } else {
            chunk = (int64_t)low;
        }
        if (nch >= 8) die_line("internal: li chunk overflow");
        chunks[nch].chunk = chunk;
        chunks[nch].k = k;
        nch++;
        rem = rv_asr64((int64_t)(u - (uint64_t)chunk), k);
    }
    if (rem >= -2048 && rem <= 2047) {
        emit_le32(rv_enc_i(rem, 0, 0, rd, 0x1BU)); /* addiw rd,zero,rem */
    } else {
        rv_emit_lui_addiw(rd, rem);
    }
    for (int i = nch - 1; i >= 0; i--) {
        emit_le32(rv_enc_i(chunks[i].k, rd, 1, rd, 0x13U)); /* slli */
        if (chunks[i].chunk != 0)
            emit_le32(rv_enc_i(chunks[i].chunk, rd, 0, rd, 0x13U));
    }
}

/* --- pseudo helpers --- */

/* Same-section PC-relative delta for la/load/store pseudos: GAS
 * resolves the auipc pair internally (no reloc, prefilled imms) only
 * for .L targets defined in the current section (`la t6, .Lci_fault`
 * in copy.S -- verified).  Named targets, even defined in this
 * section (`la t0, riscv_trap_entry_kernel` in isr.S, `la t0,
 * m_trap_entry` in boot.S -- verified), keep the PCREL_HI20/LO12
 * reloc pair against a synthesised anchor. */
static int rv_same_sec_delta(const struct expr_val *ev, int64_t *delta)
{
    if (cur_pass != 2 || !ev->has_sym || ev->has_sym2 ||
        ev->is_local_ref != 0) return 0;
    if (!(ev->sym[0] == '.' && ev->sym[1] == 'L')) return 0;
    int idx = rv_find_sym(ev->sym);
    if (idx < 0 || syms[idx].sec != cur_sec) return 0;
    *delta = (int64_t)syms[idx].val + ev->num - (int64_t)secs[cur_sec].len;
    return 1;
}

static void rv_hi_lo(int64_t delta, int64_t *hi, int64_t *lo)
{
    *hi = rv_floor_div4096(delta + 2048);
    *lo = delta - *hi * 4096;
}

static void rv_emit_pcrel_pair_auipc(int rd, const struct expr_val *ev,
                                     uint32_t hi_type)
{
    /* auipc rd, imm with a HI20-family reloc (caller emits the lo insn
     * and its reloc).  add_reloc must precede the emit. */
    int sidx = find_or_add_sym(ev->sym);
    if (cur_pass == 2) add_reloc(sidx, hi_type, ev->num);
    emit_le32(((uint32_t)rd << 7) | 0x17U);
}

static void rv_emit_jal(int rd, const struct rv_op *target);

static int *rv_expand_slot(int line)
{
    if (line <= 0) return NULL;
    if ((size_t)line >= rv_expand_cap) {
        size_t nc = rv_expand_cap ? rv_expand_cap * 2U : 1024U;
        while (nc <= (size_t)line) nc *= 2U;
        rv_expand_tab = (int *)realloc(rv_expand_tab,
                                       nc * sizeof(int));
        if (rv_expand_tab == NULL) die_line("out of memory");
        memset(rv_expand_tab + rv_expand_cap, 0,
               (nc - rv_expand_cap) * sizeof(int));
        rv_expand_cap = nc;
    }
    return &rv_expand_tab[line];
}

static void rv_emit_branch(int f3, int rs1, int rs2,
                           const struct rv_op *target)
{
    if (target->kind != RVK_SYM && target->kind != RVK_IMM)
        die_line("bad RISC-V branch target");
    uint64_t pc = secs[cur_sec].len;
    /* Long-branch expansion (GAS, verified against
     * riscv64-unknown-elf-as -mno-relax): a conditional branch becomes
     * inverted-branch-over-jal (2 insns) when
     *   - a local (numeric or .L) target is out of ±4KiB, or
     *   - a named target is undefined, defined in another section, or
     *     defined in this section but out of ±4KiB.
     * A named same-section in-range target keeps the single-instruction
     * BRANCH reloc form (GAS-verified; also the S1 kern-pipe form).
     * Decisions are per source line and iterated to a fixed point by
     * main (pass 2 repeats while rv_layout_changed); pass 1 always
     * emits the short form. */
    int expand = 0;
    if (cur_pass == 2) {
        int *slot = rv_expand_slot(cur_line);
        int known = 0;
        int want = 0;
        const struct expr_val *ev = &target->expr;
        if (ev->is_local_ref != 0 && !ev->has_sym) {
            int tsec = 0;
            uint64_t toff = 0;
            if (resolve_local_ref(ev, &tsec, &toff) && tsec == cur_sec) {
                int64_t dist = (int64_t)toff + ev->num - (int64_t)pc;
                want = (dist < -4096 || dist > 4094) ? 1 : 0;
                known = 1;
            }
        } else if (ev->has_sym && ev->sym[0] == '.' && ev->sym[1] == 'L' &&
                   !ev->has_sym2) {
            int idx = rv_find_sym(ev->sym);
            if (idx >= 0 && syms[idx].sec == cur_sec) {
                int64_t dist = (int64_t)syms[idx].val + ev->num - (int64_t)pc;
                want = (dist < -4096 || dist > 4094) ? 1 : 0;
                known = 1;
            } else if (idx >= 0 && syms[idx].sec >= 0) {
                want = 1;              /* .L defined in another section */
                known = 1;
            }
        } else if (ev->has_sym && !ev->has_sym2) {
            int idx = find_or_add_sym(ev->sym);
            if (syms[idx].sec == cur_sec) {
                int64_t dist = (int64_t)syms[idx].val + ev->num - (int64_t)pc;
                want = (dist < -4096 || dist > 4094) ? 1 : 0;
            } else {
                want = 1;              /* undefined or cross-section */
            }
            known = 1;
        }
        if (known && slot != NULL) {
            if (*slot != want) {
                *slot = want;
                rv_layout_changed = 1;
            }
            expand = *slot;
        } else if (slot != NULL) {
            expand = *slot;
        }
    }
    if (expand) {
        emit_le32(rv_enc_b(8, rs2, rs1, (uint32_t)(f3 ^ 1)));
        rv_emit_jal(0, target);
        return;
    }
    {
        int64_t off = rv_pc_rel_target(&target->expr, 0, pc);
        emit_le32(rv_enc_b(off, rs2, rs1, (uint32_t)f3));
    }
}

static void rv_emit_jal(int rd, const struct rv_op *target)
{
    if (target->kind != RVK_SYM && target->kind != RVK_IMM)
        die_line("bad RISC-V jal target");
    uint64_t pc = secs[cur_sec].len;
    int64_t off = rv_pc_rel_target(&target->expr, 1, pc);
    emit_le32(rv_enc_j(off, rd));
}

/* --- CSR / fence / AMO / FP-move (Stage S2, hand-written .S) --- */

/* CSR number from a name operand or a numeric operand.  Name table
 * verified name-by-name against riscv64-unknown-elf-as encodings;
 * pmpcfgN/pmpaddrN are the sequential ranges 0x3A0+n / 0x3B0+n. */
static int rv_csr_num(const struct rv_op *op)
{
    if (op->kind == RVK_IMM && !op->expr.has_sym && !op->expr.has_sym2 &&
        op->expr.is_local_ref == 0) {
        if (op->expr.num < 0 || op->expr.num > 0xFFF)
            die_line("RISC-V CSR number out of range");
        return (int)op->expr.num;
    }
    if (op->kind != RVK_SYM || !op->expr.has_sym || op->expr.has_sym2)
        die_line("bad RISC-V CSR operand");
    const char *s = op->expr.sym;
    static const struct { const char *n; int v; } tab[] = {
        { "ustatus", 0x000 }, { "fflags", 0x001 }, { "frm", 0x002 },
        { "fcsr", 0x003 }, { "cycle", 0xC00 }, { "time", 0xC01 },
        { "instret", 0xC02 }, { "sstatus", 0x100 }, { "sedeleg", 0x102 },
        { "sideleg", 0x103 }, { "sie", 0x104 }, { "stvec", 0x105 },
        { "scounteren", 0x106 }, { "senvcfg", 0x10A }, { "sscratch", 0x140 },
        { "sepc", 0x141 }, { "scause", 0x142 }, { "stval", 0x143 },
        { "sip", 0x144 }, { "stimecmp", 0x14D }, { "satp", 0x180 },
        { "scontext", 0x5A8 }, { "mstatus", 0x300 }, { "misa", 0x301 },
        { "medeleg", 0x302 }, { "mideleg", 0x303 }, { "mie", 0x304 },
        { "mtvec", 0x305 }, { "mcounteren", 0x306 }, { "menvcfg", 0x30A },
        { "mstatush", 0x310 }, { "mscratch", 0x340 }, { "mepc", 0x341 },
        { "mcause", 0x342 }, { "mtval", 0x343 }, { "mip", 0x344 },
        { "mtinst", 0x34A }, { "mtval2", 0x34B }, { "mvendorid", 0xF11 },
        { "marchid", 0xF12 }, { "mimpid", 0xF13 }, { "mhartid", 0xF14 },
        { NULL, 0 }
    };
    for (int i = 0; tab[i].n != NULL; i++) {
        if (strcmp(s, tab[i].n) == 0) return tab[i].v;
    }
    if (strncmp(s, "pmpcfg", 6) == 0 && s[6] != '\0') {
        char *e = NULL;
        long v = strtol(s + 6, &e, 10);
        if (e != s + 6 && *e == '\0' && v >= 0 && v < 16) return 0x3A0 + (int)v;
    }
    if (strncmp(s, "pmpaddr", 7) == 0 && s[7] != '\0') {
        char *e = NULL;
        long v = strtol(s + 7, &e, 10);
        if (e != s + 7 && *e == '\0' && v >= 0 && v < 64) return 0x3B0 + (int)v;
    }
    fprintf(stderr, "as:%d: unknown RISC-V CSR name '%s'\n", cur_line, s);
    exit(1);
}

static int64_t rv_csr_uimm5(const struct rv_op *op)
{
    if (op->kind != RVK_IMM || op->expr.has_sym || op->expr.has_sym2 ||
        op->expr.is_local_ref)
        die_line("RISC-V CSR immediate must be a numeric uimm5");
    if (op->expr.num < 0 || op->expr.num > 31)
        die_line("RISC-V CSR uimm5 out of range");
    return op->expr.num;
}

static uint32_t rv_enc_csr(int64_t imm12, int rs1, uint32_t f3, int rd)
{
    return rv_enc_i(imm12, rs1, f3, rd, 0x73U);
}

/* fence pred/succ token ("iorw" letters) -> 4-bit mask:
 * i=8, o=4, r=2, w=1 (GAS encoding, verified). */
static int rv_fence_mask(const struct rv_op *op)
{
    if (op->kind != RVK_SYM || !op->expr.has_sym || op->expr.has_sym2)
        die_line("bad fence operand (expected iorw-style letters)");
    int m = 0;
    for (const char *p = op->expr.sym; *p != '\0'; p++) {
        if (*p == 'i') m |= 8;
        else if (*p == 'o') m |= 4;
        else if (*p == 'r') m |= 2;
        else if (*p == 'w') m |= 1;
        else die_line("bad fence operand letter");
    }
    return m;
}

/* FP rounding-mode operand: numeric 0..7, or GAS names
 * rne=0 rtz=1 rdn=2 rup=3 rmm=4 dyn=7 (QBE emits ", rtz" on
 * float->int converts and nothing -- dyn -- elsewhere). */
static int rv_fp_rm(const struct rv_op *op)
{
    if (op->kind == RVK_IMM && !op->expr.has_sym && !op->expr.has_sym2 &&
        op->expr.is_local_ref == 0) {
        if (op->expr.num < 0 || op->expr.num > 7)
            die_line("RISC-V FP rounding mode out of range");
        return (int)op->expr.num;
    }
    if (op->kind == RVK_SYM && op->expr.has_sym && !op->expr.has_sym2) {
        static const struct { const char *n; int v; } tab[] = {
            { "rne", 0 }, { "rtz", 1 }, { "rdn", 2 },
            { "rup", 3 }, { "rmm", 4 }, { "dyn", 7 }, { NULL, 0 }
        };
        for (int i = 0; tab[i].n != NULL; i++)
            if (strcmp(op->expr.sym, tab[i].n) == 0) return tab[i].v;
    }
    die_line("bad RISC-V FP rounding-mode operand");
    return 7;
}

/* fcvt operand token: FP formats s/d (is_fp=1, ret = fmt 0/1) or
 * integer types w/wu/l/lu (is_fp=0, ret = type 0..3); -1 if invalid. */
static int rv_fp_class(const char *s, size_t len, int *is_fp)
{
    if (len == 1U && s[0] == 's') { *is_fp = 1; return 0; }
    if (len == 1U && s[0] == 'd') { *is_fp = 1; return 1; }
    if (len == 1U && s[0] == 'w') { *is_fp = 0; return 0; }
    if (len == 1U && s[0] == 'l') { *is_fp = 0; return 2; }
    if (len == 2U && s[0] == 'w' && s[1] == 'u') { *is_fp = 0; return 1; }
    if (len == 2U && s[0] == 'l' && s[1] == 'u') { *is_fp = 0; return 3; }
    return -1;
}

static void assemble_insn_rv(const char *mn_raw, char *rest)
{
    char mn[32];
    size_t ml = strlen(mn_raw);
    if (ml >= sizeof(mn)) die_line("mnemonic too long");
    for (size_t i = 0; i <= ml; i++)
        mn[i] = (char)tolower((unsigned char)mn_raw[i]);

    char *ops_s[4] = { NULL, NULL, NULL, NULL };
    int nop = 0;
    /* 4 slots: FP arith/converts take an optional rounding-mode
     * operand (rd, rs1, rs2, rm).  x86 keeps the historical 3. */
    split_ops(rest, ops_s, 4, &nop);
    struct rv_op op[4];
    for (int i = 0; i < nop; i++) rv_parse_op(ops_s[i], &op[i]);

    /* Zero-operand system/nop forms (trivial shared opcodes). */
    if (nop == 0) {
        if (strcmp(mn, "nop") == 0) {
            emit_le32(0x00000013U); return;
        }
        if (strcmp(mn, "ret") == 0) {
            emit_le32(rv_enc_i(0, 1, 0, 0, 0x67U)); return;
        }
        if (strcmp(mn, "ecall") == 0)  { emit_le32(0x00000073U); return; }
        if (strcmp(mn, "ebreak") == 0) { emit_le32(0x00100073U); return; }
        if (strcmp(mn, "fence.i") == 0) { emit_le32(0x0000100FU); return; }
        if (strcmp(mn, "fence") == 0) { emit_le32(0x0FF0000FU); return; }
        if (strcmp(mn, "sfence.vma") == 0) { emit_le32(0x12000073U); return; }
        if (strcmp(mn, "mret") == 0)   { emit_le32(0x30200073U); return; }
        if (strcmp(mn, "sret") == 0)   { emit_le32(0x10200073U); return; }
        if (strcmp(mn, "wfi") == 0)    { emit_le32(0x10500073U); return; }
        die_line("unsupported RISC-V zero-operand instruction");
    }

    /* mv / li / la / call */
    if (strcmp(mn, "mv") == 0 && nop == 2) {
        rv_need_reg(&op[0], "mv destination must be a register");
        if (op[1].kind == RVK_REG) {
            emit_le32(rv_enc_i(0, op[1].reg, 0, op[0].reg, 0x13U));
            return;
        }
        if (op[1].kind == RVK_IMM && !op[1].expr.has_sym) {
            rv_emit_li(op[0].reg, op[1].expr.num);
            return;
        }
        die_line("bad mv operands");
    }
    if (strcmp(mn, "li") == 0 && nop == 2) {
        rv_need_reg(&op[0], "li destination must be a register");
        if (op[1].kind != RVK_IMM || op[1].expr.has_sym ||
            op[1].expr.has_sym2 || op[1].expr.is_local_ref)
            die_line("li needs a numeric constant (RISC-V)");
        rv_emit_li(op[0].reg, op[1].expr.num);
        return;
    }
    if (strcmp(mn, "la") == 0 && nop == 2) {
        rv_need_reg(&op[0], "la destination must be a register");
        if (op[1].kind != RVK_SYM || !op[1].expr.has_sym)
            die_line("la needs a symbol operand");
        {
            int64_t delta = 0;
            if (rv_same_sec_delta(&op[1].expr, &delta)) {
                int64_t hi = 0, lo = 0;
                rv_hi_lo(delta, &hi, &lo);
                emit_le32((((uint32_t)hi & 0xFFFFFU) << 12) |
                          ((uint32_t)op[0].reg << 7) | 0x17U);
                emit_le32(rv_enc_i(lo, op[0].reg, 0, op[0].reg, 0x13U));
                return;
            }
        }
        int anchor = (cur_pass == 2) ? rv_synth_anchor() : -1;
        rv_emit_pcrel_pair_auipc(op[0].reg, &op[1].expr,
                                 R_RISCV_PCREL_HI20_ZX);
        if (cur_pass == 2) add_reloc(anchor, R_RISCV_PCREL_LO12_I_ZX, 0);
        emit_le32(rv_enc_i(0, op[0].reg, 0, op[0].reg, 0x13U));
        return;
    }
    if (strcmp(mn, "call") == 0 && nop == 1) {
        if (op[0].kind != RVK_SYM || !op[0].expr.has_sym ||
            op[0].expr.has_sym2)
            die_line("call needs a plain symbol operand (RISC-V)");
        int sidx = find_or_add_sym(op[0].expr.sym);
        if (cur_pass == 2)
            add_reloc(sidx, R_RISCV_CALL_PLT_ZX, op[0].expr.num);
        emit_le32(((uint32_t)1U << 7) | 0x17U);                    /* auipc ra */
        emit_le32(rv_enc_i(0, 1, 0, 1, 0x67U));                    /* jalr ra,ra */
        return;
    }

    /* j / jal / jr */
    if (strcmp(mn, "j") == 0 && nop == 1) { rv_emit_jal(0, &op[0]); return; }
    if (strcmp(mn, "jal") == 0 && nop == 1) { rv_emit_jal(1, &op[0]); return; }
    if (strcmp(mn, "jal") == 0 && nop == 2) {
        rv_need_reg(&op[0], "jal destination must be a register");
        rv_emit_jal(op[0].reg, &op[1]); return;
    }
    if (strcmp(mn, "jr") == 0 && nop == 1) {
        rv_need_reg(&op[0], "jr source must be a register");
        emit_le32(rv_enc_i(0, op[0].reg, 0, 0, 0x67U)); return;
    }

    /* jalr forms */
    if (strcmp(mn, "jalr") == 0) {
        if (nop == 1 && op[0].kind == RVK_REG) {
            emit_le32(rv_enc_i(0, op[0].reg, 0, 1, 0x67U)); return;
        }
        if (nop == 2 && op[0].kind == RVK_REG && op[1].kind == RVK_REG) {
            emit_le32(rv_enc_i(0, op[1].reg, 0, op[0].reg, 0x67U)); return;
        }
        if (nop == 2 && op[0].kind == RVK_REG && op[1].kind == RVK_MEM) {
            emit_le32(rv_enc_i(rv_imm12(&op[1]), op[1].memreg, 0,
                               op[0].reg, 0x67U));
            return;
        }
        if (nop == 3 && op[0].kind == RVK_REG && op[1].kind == RVK_REG) {
            if (op[2].kind == RVK_PLO) {
                int sidx = find_or_add_sym(op[2].expr.sym);
                if (cur_pass == 2)
                    add_reloc(sidx, R_RISCV_PCREL_LO12_I_ZX, op[2].expr.num);
                emit_le32(rv_enc_i(0, op[1].reg, 0, op[0].reg, 0x67U));
                return;
            }
            emit_le32(rv_enc_i(rv_imm12(&op[2]), op[1].reg, 0,
                               op[0].reg, 0x67U));
            return;
        }
        die_line("bad jalr operands");
    }

    /* Two-register pseudos: seqz/snez/neg/not/sext and zext forms */
    if ((strcmp(mn, "seqz") == 0 || strcmp(mn, "snez") == 0 ||
         strcmp(mn, "neg") == 0 || strcmp(mn, "negw") == 0 ||
         strcmp(mn, "not") == 0 || strcmp(mn, "sext.b") == 0 ||
         strcmp(mn, "sext.h") == 0 || strcmp(mn, "sext.w") == 0 ||
         strcmp(mn, "zext.b") == 0 || strcmp(mn, "zext.h") == 0 ||
         strcmp(mn, "zext.w") == 0) && nop == 2) {
        rv_need_reg(&op[0], "pseudo destination must be a register");
        rv_need_reg(&op[1], "pseudo source must be a register");
        int rd = op[0].reg, rs = op[1].reg;
        if (strcmp(mn, "seqz") == 0) {          /* sltiu rd,rs,1 */
            emit_le32(rv_enc_i(1, rs, 3, rd, 0x13U));
        } else if (strcmp(mn, "snez") == 0) {   /* sltu rd,zero,rs */
            emit_le32(rv_enc_r(0, rs, 0, 3, rd, 0x33U));
        } else if (strcmp(mn, "neg") == 0) {    /* sub rd,zero,rs */
            emit_le32(rv_enc_r(0x20, rs, 0, 0, rd, 0x33U));
        } else if (strcmp(mn, "negw") == 0) {   /* subw rd,zero,rs */
            emit_le32(rv_enc_r(0x20, rs, 0, 0, rd, 0x3BU));
        } else if (strcmp(mn, "not") == 0) {    /* xori rd,rs,-1 */
            emit_le32(rv_enc_i(-1, rs, 4, rd, 0x13U));
        } else if (strcmp(mn, "sext.w") == 0) { /* addiw rd,rs,0 */
            emit_le32(rv_enc_i(0, rs, 0, rd, 0x1BU));
        } else if (strcmp(mn, "sext.b") == 0) {
            emit_le32(rv_enc_i(56, rs, 1, rd, 0x13U));           /* slli 56 */
            emit_le32(rv_enc_i(0x400 | 56, rd, 5, rd, 0x13U));   /* srai 56 */
        } else if (strcmp(mn, "sext.h") == 0) {
            emit_le32(rv_enc_i(0x000 | 48, rs, 1, rd, 0x13U)); /* slli 48 */
            emit_le32(rv_enc_i(0x400 | 48, rd, 5, rd, 0x13U)); /* srai 48 */
        } else if (strcmp(mn, "zext.b") == 0) { /* andi rd,rs,255 */
            emit_le32(rv_enc_i(255, rs, 7, rd, 0x13U));
        } else if (strcmp(mn, "zext.h") == 0) {
            emit_le32(rv_enc_i(48, rs, 1, rd, 0x13U));         /* slli 48 */
            emit_le32(rv_enc_i(48, rd, 5, rd, 0x13U));         /* srli 48 */
        } else { /* zext.w */
            emit_le32(rv_enc_i(32, rs, 1, rd, 0x13U));         /* slli 32 */
            emit_le32(rv_enc_i(32, rd, 5, rd, 0x13U));         /* srli 32 */
        }
        return;
    }

    /* Branch pseudos against zero */
    if ((strcmp(mn, "beqz") == 0 || strcmp(mn, "bnez") == 0 ||
         strcmp(mn, "blez") == 0 || strcmp(mn, "bgez") == 0 ||
         strcmp(mn, "bltz") == 0 || strcmp(mn, "bgtz") == 0) && nop == 2) {
        rv_need_reg(&op[0], "branch source must be a register");
        if (strcmp(mn, "beqz") == 0)      rv_emit_branch(0, op[0].reg, 0, &op[1]);
        else if (strcmp(mn, "bnez") == 0) rv_emit_branch(1, op[0].reg, 0, &op[1]);
        else if (strcmp(mn, "blez") == 0) rv_emit_branch(5, 0, op[0].reg, &op[1]);
        else if (strcmp(mn, "bgez") == 0) rv_emit_branch(5, op[0].reg, 0, &op[1]);
        else if (strcmp(mn, "bltz") == 0) rv_emit_branch(4, op[0].reg, 0, &op[1]);
        else                              rv_emit_branch(4, 0, op[0].reg, &op[1]);
        return;
    }

    /* Explicit conditional branches */
    {
        static const struct { const char *n; uint32_t f3; } brs[] = {
            { "beq", 0 }, { "bne", 1 }, { "blt", 4 }, { "bge", 5 },
            { "bltu", 6 }, { "bgeu", 7 }, { NULL, 0 }
        };
        for (int i = 0; brs[i].n != NULL; i++) {
            if (strcmp(mn, brs[i].n) == 0 && nop == 3) {
                rv_need_reg(&op[0], "branch source must be a register");
                rv_need_reg(&op[1], "branch source must be a register");
                rv_emit_branch((int)brs[i].f3, op[0].reg, op[1].reg, &op[2]);
                return;
            }
        }
    }

    /* lui / auipc */
    if ((strcmp(mn, "lui") == 0 || strcmp(mn, "auipc") == 0) && nop == 2) {
        rv_need_reg(&op[0], "lui/auipc destination must be a register");
        uint32_t opc = (mn[0] == 'l') ? 0x37U : 0x17U;
        if (op[1].kind == RVK_PHI || op[1].kind == RVK_HI) {
            if (opc != 0x17U && op[1].kind == RVK_PHI)
                die_line("%pcrel_hi only valid with auipc");
            if (opc == 0x17U && op[1].kind == RVK_HI)
                die_line("%hi only valid with lui");
            int sidx = find_or_add_sym(op[1].expr.sym);
            uint32_t rt = (opc == 0x17U) ? R_RISCV_PCREL_HI20_ZX
                                         : R_RISCV_HI20_ZX;
            if (cur_pass == 2) add_reloc(sidx, rt, op[1].expr.num);
            emit_le32(((uint32_t)op[0].reg << 7) | opc);
            return;
        }
        if (op[1].kind != RVK_IMM || op[1].expr.has_sym)
            die_line("lui/auipc need an immediate or %pcrel_hi/%hi");
        emit_le32((((uint32_t)op[1].expr.num & 0xFFFFFU) << 12) |
                  ((uint32_t)op[0].reg << 7) | opc);
        return;
    }

    /* Loads: ld/lw/lh/lb/lhu/lbu/lwu (GP) and fld/flw (FP, mem only) */
    {
        static const struct { const char *n; uint32_t f3; uint32_t opc; int fp; } lds[] = {
            { "lb", 0, 0x03, 0 }, { "lh", 1, 0x03, 0 }, { "lw", 2, 0x03, 0 },
            { "ld", 3, 0x03, 0 }, { "lbu", 4, 0x03, 0 }, { "lhu", 5, 0x03, 0 },
            { "lwu", 6, 0x03, 0 }, { "flw", 2, 0x07, 1 }, { "fld", 3, 0x07, 1 },
            { NULL, 0, 0, 0 }
        };
        for (int i = 0; lds[i].n != NULL; i++) {
            if (strcmp(mn, lds[i].n) != 0 || (nop != 2 && nop != 3)) continue;
            if (lds[i].fp) {
                if (op[0].kind != RVK_FPREG)
                    die_line("FP load destination must be an FP register");
            } else {
                rv_need_reg(&op[0], "load destination must be a register");
            }
            if (op[1].kind == RVK_MEM) {
                if (op[1].expr.has_sym || op[1].expr.has_sym2 ||
                    op[1].expr.is_local_ref)
                    die_line("symbolic load displacement unsupported");
                emit_le32(rv_enc_i(rv_imm12(&op[1]), op[1].memreg, lds[i].f3,
                                   op[0].reg, lds[i].opc));
                return;
            }
            if (lds[i].fp && nop == 3 && op[1].kind == RVK_SYM &&
                op[1].expr.has_sym &&
                !op[1].expr.has_sym2 && op[1].expr.is_local_ref == 0 &&
                op[2].kind == RVK_REG) {
                /* GAS pseudo (QBE FP constant-pool loads, stage S4;
                 * GP loads have no 3-operand form in GAS):
                 * `fld rd, sym, rt` -> auipc rt,%pcrel_hi(sym);
                 * fld rd,0(rt) with PCREL_LO12_I against a
                 * synthesised anchor (GP loads take the same form). */
                int64_t delta = 0;
                if (rv_same_sec_delta(&op[1].expr, &delta)) {
                    int64_t hi = 0, lo = 0;
                    rv_hi_lo(delta, &hi, &lo);
                    emit_le32((((uint32_t)hi & 0xFFFFFU) << 12) |
                              ((uint32_t)op[2].reg << 7) | 0x17U);
                    emit_le32(rv_enc_i(lo, op[2].reg, lds[i].f3, op[0].reg,
                                       lds[i].opc));
                    return;
                }
                int anchor = (cur_pass == 2) ? rv_synth_anchor() : -1;
                rv_emit_pcrel_pair_auipc(op[2].reg, &op[1].expr,
                                         R_RISCV_PCREL_HI20_ZX);
                if (cur_pass == 2)
                    add_reloc(anchor, R_RISCV_PCREL_LO12_I_ZX, 0);
                emit_le32(rv_enc_i(0, op[2].reg, lds[i].f3, op[0].reg,
                                    lds[i].opc));
                return;
            }
            if (!lds[i].fp && op[1].kind == RVK_SYM && op[1].expr.has_sym &&
                !op[1].expr.has_sym2 && op[1].expr.is_local_ref == 0) {
                /* GAS pseudo: auipc rd,%pcrel_hi(sym); ld rd,0(rd) */
                int64_t delta = 0;
                if (rv_same_sec_delta(&op[1].expr, &delta)) {
                    int64_t hi = 0, lo = 0;
                    rv_hi_lo(delta, &hi, &lo);
                    emit_le32((((uint32_t)hi & 0xFFFFFU) << 12) |
                              ((uint32_t)op[0].reg << 7) | 0x17U);
                    emit_le32(rv_enc_i(lo, op[0].reg, lds[i].f3, op[0].reg,
                                       lds[i].opc));
                    return;
                }
                int anchor = (cur_pass == 2) ? rv_synth_anchor() : -1;
                rv_emit_pcrel_pair_auipc(op[0].reg, &op[1].expr,
                                         R_RISCV_PCREL_HI20_ZX);
                if (cur_pass == 2)
                    add_reloc(anchor, R_RISCV_PCREL_LO12_I_ZX, 0);
                emit_le32(rv_enc_i(0, op[0].reg, lds[i].f3, op[0].reg,
                                   lds[i].opc));
                return;
            }
            die_line("bad load operands");
        }
    }

    /* Stores: sb/sh/sw/sd (GP) and fsw/fsd (FP, mem only) */
    {
        static const struct { const char *n; uint32_t f3; uint32_t opc; int fp; } sts[] = {
            { "sb", 0, 0x23, 0 }, { "sh", 1, 0x23, 0 }, { "sw", 2, 0x23, 0 },
            { "sd", 3, 0x23, 0 }, { "fsw", 2, 0x27, 1 }, { "fsd", 3, 0x27, 1 },
            { NULL, 0, 0, 0 }
        };
        for (int i = 0; sts[i].n != NULL; i++) {
            if (strcmp(mn, sts[i].n) != 0) continue;
            if (sts[i].fp) {
                if (op[0].kind != RVK_FPREG)
                    die_line("FP store source must be an FP register");
                if (nop == 2 && op[1].kind == RVK_MEM) {
                    if (op[1].expr.has_sym || op[1].expr.has_sym2 ||
                        op[1].expr.is_local_ref)
                        die_line("symbolic FP store displacement unsupported");
                    emit_le32(rv_enc_s(rv_imm12(&op[1]), op[0].reg,
                                       op[1].memreg, sts[i].f3, sts[i].opc));
                    return;
                }
                if (nop == 3 && op[1].kind == RVK_SYM && op[1].expr.has_sym &&
                    !op[1].expr.has_sym2 && op[1].expr.is_local_ref == 0 &&
                    op[2].kind == RVK_REG) {
                    /* GAS pseudo, mirrors the GP store below:
                     * auipc rt,%pcrel_hi(sym); st rs,0(rt) with
                     * PCREL_LO12_S against the synthesised anchor. */
                    int64_t delta = 0;
                    if (rv_same_sec_delta(&op[1].expr, &delta)) {
                        int64_t hi = 0, lo = 0;
                        rv_hi_lo(delta, &hi, &lo);
                        emit_le32((((uint32_t)hi & 0xFFFFFU) << 12) |
                                  ((uint32_t)op[2].reg << 7) | 0x17U);
                        emit_le32(rv_enc_s(lo, op[0].reg, op[2].reg,
                                           sts[i].f3, sts[i].opc));
                        return;
                    }
                    int anchor = (cur_pass == 2) ? rv_synth_anchor() : -1;
                    rv_emit_pcrel_pair_auipc(op[2].reg, &op[1].expr,
                                             R_RISCV_PCREL_HI20_ZX);
                    if (cur_pass == 2)
                        add_reloc(anchor, R_RISCV_PCREL_LO12_S_ZX, 0);
                    emit_le32(rv_enc_s(0, op[0].reg, op[2].reg, sts[i].f3,
                                       sts[i].opc));
                    return;
                }
                die_line("bad FP store operands");
            }
            rv_need_reg(&op[0], "store source must be a register");
            if (nop == 2 && op[1].kind == RVK_MEM) {
                if (op[1].expr.has_sym || op[1].expr.has_sym2 ||
                    op[1].expr.is_local_ref)
                    die_line("symbolic store displacement unsupported");
                emit_le32(rv_enc_s(rv_imm12(&op[1]), op[0].reg,
                                   op[1].memreg, sts[i].f3, sts[i].opc));
                return;
            }
            if (nop == 3 && op[1].kind == RVK_SYM && op[1].expr.has_sym &&
                !op[1].expr.has_sym2 && op[1].expr.is_local_ref == 0 &&
                op[2].kind == RVK_REG) {
                /* GAS pseudo: auipc rt,%pcrel_hi(sym); st rs,0(rt)
                 * with PCREL_LO12_S against the synthesised anchor. */
                int64_t delta = 0;
                if (rv_same_sec_delta(&op[1].expr, &delta)) {
                    int64_t hi = 0, lo = 0;
                    rv_hi_lo(delta, &hi, &lo);
                    emit_le32((((uint32_t)hi & 0xFFFFFU) << 12) |
                              ((uint32_t)op[2].reg << 7) | 0x17U);
                    emit_le32(rv_enc_s(lo, op[0].reg, op[2].reg, sts[i].f3,
                                       sts[i].opc));
                    return;
                }
                int anchor = (cur_pass == 2) ? rv_synth_anchor() : -1;
                rv_emit_pcrel_pair_auipc(op[2].reg, &op[1].expr,
                                         R_RISCV_PCREL_HI20_ZX);
                if (cur_pass == 2)
                    add_reloc(anchor, R_RISCV_PCREL_LO12_S_ZX, 0);
                emit_le32(rv_enc_s(0, op[0].reg, op[2].reg, sts[i].f3,
                                   sts[i].opc));
                return;
            }
            die_line("bad store operands");
        }
    }

    /* CSR instructions and pseudos (SYSTEM opcode 0x73):
     * csrrw/csrrs/csrrc (+i forms), csrw/csrs/csrc/csrr pseudos,
     * fscsr/frflags/frrm/frcsr/fsflags/fsrm (+i) FP aliases,
     * rdtime/rdcycle/rdinstret. */
    if (strcmp(mn, "csrrw") == 0 || strcmp(mn, "csrrs") == 0 ||
        strcmp(mn, "csrrc") == 0 || strcmp(mn, "csrw") == 0 ||
        strcmp(mn, "csrs") == 0 || strcmp(mn, "csrc") == 0 ||
        strcmp(mn, "csrrwi") == 0 || strcmp(mn, "csrrsi") == 0 ||
        strcmp(mn, "csrrci") == 0 || strcmp(mn, "csrwi") == 0 ||
        strcmp(mn, "csrsi") == 0 || strcmp(mn, "csrci") == 0 ||
        strcmp(mn, "csrr") == 0 || strcmp(mn, "fscsr") == 0 ||
        strcmp(mn, "frflags") == 0 || strcmp(mn, "frrm") == 0 ||
        strcmp(mn, "frcsr") == 0 || strcmp(mn, "fsflags") == 0 ||
        strcmp(mn, "fsrm") == 0 || strcmp(mn, "fsflagsi") == 0 ||
        strcmp(mn, "fsrmi") == 0 || strcmp(mn, "rdtime") == 0 ||
        strcmp(mn, "rdcycle") == 0 || strcmp(mn, "rdinstret") == 0) {
        int f3 = -1, wmode = 0;   /* f3<0: pseudo needing translation */
        int csr = -1, rd = 0;
        int64_t imm = 0;
        int issrcimm = 0;
        if (strcmp(mn, "csrrw") == 0) f3 = 1;
        else if (strcmp(mn, "csrrs") == 0) f3 = 2;
        else if (strcmp(mn, "csrrc") == 0) f3 = 3;
        else if (strcmp(mn, "csrrwi") == 0) { f3 = 5; issrcimm = 1; }
        else if (strcmp(mn, "csrrsi") == 0) { f3 = 6; issrcimm = 1; }
        else if (strcmp(mn, "csrrci") == 0) { f3 = 7; issrcimm = 1; }
        else if (strcmp(mn, "csrw") == 0) f3 = 1;
        else if (strcmp(mn, "csrs") == 0) f3 = 2;
        else if (strcmp(mn, "csrc") == 0) f3 = 3;
        else if (strcmp(mn, "csrwi") == 0) { f3 = 5; issrcimm = 1; }
        else if (strcmp(mn, "csrsi") == 0) { f3 = 6; issrcimm = 1; }
        else if (strcmp(mn, "csrci") == 0) { f3 = 7; issrcimm = 1; }
        else if (strcmp(mn, "csrr") == 0) f3 = 2;
        else if (strcmp(mn, "fscsr") == 0) { f3 = 1; csr = 0x003; }
        else if (strcmp(mn, "frflags") == 0) { f3 = 2; csr = 0x001; }
        else if (strcmp(mn, "frrm") == 0) { f3 = 2; csr = 0x002; }
        else if (strcmp(mn, "frcsr") == 0) { f3 = 2; csr = 0x003; }
        else if (strcmp(mn, "fsflags") == 0) { f3 = 2; csr = 0x001; wmode = 1; }
        else if (strcmp(mn, "fsrm") == 0) { f3 = 2; csr = 0x002; wmode = 1; }
        else if (strcmp(mn, "fsflagsi") == 0) { f3 = 5; csr = 0x001; issrcimm = 1; }
        else if (strcmp(mn, "fsrmi") == 0) { f3 = 5; csr = 0x002; issrcimm = 1; }
        else if (strcmp(mn, "rdtime") == 0) { f3 = 2; csr = 0xC01; }
        else if (strcmp(mn, "rdcycle") == 0) { f3 = 2; csr = 0xC00; }
        else if (strcmp(mn, "rdinstret") == 0) { f3 = 2; csr = 0xC02; }
        (void)wmode;
        if (csr < 0) {
            /* csr operand position: csrr/csrw-style first, else second */
            int p = (strcmp(mn, "csrw") == 0 || strcmp(mn, "csrs") == 0 ||
                     strcmp(mn, "csrc") == 0 || strcmp(mn, "csrwi") == 0 ||
                     strcmp(mn, "csrsi") == 0 || strcmp(mn, "csrci") == 0 ||
                     (strcmp(mn, "fscsr") == 0 && nop == 1)) ? 0 : 1;
            if (nop <= p) die_line("bad CSR operands");
            csr = rv_csr_num(&op[p]);
        }
        if (strcmp(mn, "csrr") == 0 || strcmp(mn, "rdtime") == 0 ||
            strcmp(mn, "rdcycle") == 0 || strcmp(mn, "rdinstret") == 0 ||
            strcmp(mn, "frflags") == 0 || strcmp(mn, "frrm") == 0 ||
            strcmp(mn, "frcsr") == 0) {
            int wantnop = (strcmp(mn, "csrr") == 0) ? 2 : 1;
            if (nop != wantnop) die_line("bad csrr-style operands");
            rv_need_reg(&op[0], "CSR destination must be a register");
            emit_le32(rv_enc_csr(csr, 0, (uint32_t)f3, op[0].reg));
            return;
        }
        if (strcmp(mn, "csrw") == 0 || strcmp(mn, "csrs") == 0 ||
            strcmp(mn, "csrc") == 0 || strcmp(mn, "csrwi") == 0 ||
            strcmp(mn, "csrsi") == 0 || strcmp(mn, "csrci") == 0 ||
            strcmp(mn, "fsflags") == 0 || strcmp(mn, "fsrm") == 0 ||
            (strcmp(mn, "fscsr") == 0 && nop == 1)) {
            if (nop != 2 && !(strcmp(mn, "fscsr") == 0 && nop == 1))
                die_line("bad CSR-write operands");
            if (strcmp(mn, "fscsr") == 0 && nop == 1) {
                rv_need_reg(&op[0], "fscsr source must be a register");
                emit_le32(rv_enc_csr(csr, op[0].reg, 1, 0));
                return;
            }
            if (issrcimm) {
                emit_le32(rv_enc_csr(csr, (int)rv_csr_uimm5(&op[1]), (uint32_t)f3, 0));
            } else if (op[1].kind == RVK_IMM) {
                /* GAS: csrw/csrs/csrc with a numeric operand take the
                 * immediate forms csrrwi/csrrsi/csrrci (rd = x0). */
                emit_le32(rv_enc_csr(csr, (int)rv_csr_uimm5(&op[1]),
                                     (uint32_t)(f3 + 4), 0));
            } else {
                rv_need_reg(&op[1], "CSR source must be a register");
                emit_le32(rv_enc_csr(csr, op[1].reg, (uint32_t)f3, 0));
            }
            return;
        }
        if (strcmp(mn, "fscsr") == 0 && nop == 2) {
            rv_need_reg(&op[0], "fscsr destination must be a register");
            rv_need_reg(&op[1], "fscsr source must be a register");
            emit_le32(rv_enc_csr(csr, op[1].reg, 1, op[0].reg));
            return;
        }
        if (strcmp(mn, "fsflagsi") == 0 || strcmp(mn, "fsrmi") == 0) {
            if (nop != 2) die_line("bad fsflagsi/fsrmi operands");
            rv_need_reg(&op[0], "fsflagsi destination must be a register");
            emit_le32(rv_enc_csr(csr, (int)rv_csr_uimm5(&op[1]),
                                 (uint32_t)f3, op[0].reg));
            return;
        }
        /* explicit csrrw/csrrs/csrrc (+i) */
        if (nop != 3) die_line("bad CSR operands");
        rv_need_reg(&op[0], "CSR destination must be a register");
        rd = op[0].reg;
        if (issrcimm || op[2].kind == RVK_IMM) {
            if (op[2].kind == RVK_IMM && !issrcimm) f3 += 4;
            imm = rv_csr_uimm5(&op[2]);
        } else {
            rv_need_reg(&op[2], "CSR source must be a register");
            imm = op[2].reg;
        }
        emit_le32(rv_enc_csr(csr, (int)imm, (uint32_t)f3, rd));
        return;
    }

    /* fence pred,succ / sfence.vma rs1[,rs2] */
    if (strcmp(mn, "fence") == 0) {
        int pred = 0xF, succ = 0xF;
        if (nop == 2) {
            pred = rv_fence_mask(&op[0]);
            succ = rv_fence_mask(&op[1]);
        } else if (nop != 0) {
            die_line("bad fence operands");
        }
        emit_le32(((uint32_t)(pred << 4 | succ) << 20) | 0x0FU);
        return;
    }
    if (strcmp(mn, "sfence.vma") == 0) {
        int rs1 = 0, rs2 = 0;
        if (nop >= 1) { rv_need_reg(&op[0], "sfence.vma rs1 must be a register"); rs1 = op[0].reg; }
        if (nop >= 2) { rv_need_reg(&op[1], "sfence.vma rs2 must be a register"); rs2 = op[1].reg; }
        if (nop > 2) die_line("bad sfence.vma operands");
        emit_le32((0x09U << 25) | ((uint32_t)rs2 << 20) | ((uint32_t)rs1 << 15) | 0x73U);
        return;
    }

    /* AMO atomics: amo<op>.w/.d[.aq][.rl] rd, rs2, (rs1); lr/sc */
    {
        static const struct { const char *n; uint32_t f5; } amos[] = {
            { "amoadd", 0x00 }, { "amoswap", 0x01 }, { "lr", 0x02 },
            { "sc", 0x03 }, { "amoxor", 0x04 }, { "amoor", 0x08 },
            { "amoand", 0x0C }, { "amomin", 0x10 }, { "amomax", 0x14 },
            { "amominu", 0x18 }, { "amomaxu", 0x1C }, { NULL, 0 }
        };
        for (int i = 0; amos[i].n != NULL; i++) {
            size_t bl = strlen(amos[i].n);
            if (strncmp(mn, amos[i].n, bl) != 0 || mn[bl] != '.') continue;
            const char *sfx = mn + bl;
            int aq = 0, rl = 0, sz = -1;
            while (*sfx == '.') {
                sfx++;
                if (sfx[0] == 'w' && (sfx[1] == '.' || sfx[1] == '\0')) { sz = 2; sfx++; }
                else if (sfx[0] == 'd' && (sfx[1] == '.' || sfx[1] == '\0')) { sz = 3; sfx++; }
                else if (sfx[0] == 'a' && sfx[1] == 'q' && sfx[2] == 'r' && sfx[3] == 'l' &&
                         (sfx[4] == '.' || sfx[4] == '\0')) { aq = 1; rl = 1; sfx += 4; }
                else if (sfx[0] == 'a' && sfx[1] == 'q' && (sfx[2] == '.' || sfx[2] == '\0')) { aq = 1; sfx += 2; }
                else if (sfx[0] == 'r' && sfx[1] == 'l' && (sfx[2] == '.' || sfx[2] == '\0')) { rl = 1; sfx += 2; }
                else die_line("bad AMO suffix");
            }
            if (*sfx != '\0' || sz < 0) die_line("bad AMO mnemonic");
            int is_lr = strcmp(amos[i].n, "lr") == 0;
            int is_sc = strcmp(amos[i].n, "sc") == 0;
            int rs2 = 0;
            rv_need_reg(&op[0], "AMO destination must be a register");
            if (is_lr) {
                if (nop != 2 || op[1].kind != RVK_MEM) die_line("bad lr operands");
            } else {
                if (nop != 3 || op[2].kind != RVK_MEM) die_line("bad AMO operands");
                rv_need_reg(&op[1], "AMO source must be a register");
                rs2 = op[1].reg;
            }
            const struct rv_op *mem = is_lr ? &op[1] : &op[2];
            if (mem->expr.has_sym || mem->expr.has_sym2 || mem->expr.is_local_ref)
                die_line("symbolic AMO displacement unsupported");
            emit_le32((amos[i].f5 << 27) | ((uint32_t)aq << 26) |
                      ((uint32_t)rl << 25) | ((uint32_t)rs2 << 20) |
                      ((uint32_t)mem->memreg << 15) | ((uint32_t)sz << 12) |
                      ((uint32_t)op[0].reg << 7) | 0x2FU);
            (void)is_sc;
            return;
        }
    }

    /* FP register moves: fmv.<fmt>.x / fmv.x.<fmt>, fmv.s/fmv.d */
    {
        static const struct { const char *n; uint32_t f5; uint32_t fmt; int tofp; } fmv[] = {
            { "fmv.s.x", 30, 0, 1 }, { "fmv.w.x", 30, 0, 1 },
            { "fmv.d.x", 30, 1, 1 }, { "fmv.h.x", 30, 2, 1 },
            { "fmv.x.s", 28, 0, 0 }, { "fmv.x.w", 28, 0, 0 },
            { "fmv.x.d", 28, 1, 0 }, { "fmv.x.h", 28, 2, 0 },
            { NULL, 0, 0, 0 }
        };
        for (int i = 0; fmv[i].n != NULL; i++) {
            if (strcmp(mn, fmv[i].n) != 0) continue;
            if (nop != 2) die_line("bad fmv operands");
            if (fmv[i].tofp) {
                if (op[0].kind != RVK_FPREG) die_line("fmv destination must be an FP register");
                rv_need_reg(&op[1], "fmv source must be a GP register");
            } else {
                rv_need_reg(&op[0], "fmv destination must be a GP register");
                if (op[1].kind != RVK_FPREG) die_line("fmv source must be an FP register");
            }
            emit_le32((fmv[i].f5 << 27) | (fmv[i].fmt << 25) |
                      ((uint32_t)op[1].reg << 15) |
                      ((uint32_t)op[0].reg << 7) | 0x53U);
            return;
        }
        if ((strcmp(mn, "fmv.s") == 0 || strcmp(mn, "fmv.d") == 0) && nop == 2) {
            if (op[0].kind != RVK_FPREG || op[1].kind != RVK_FPREG)
                die_line("fmv destination/source must be FP registers");
            uint32_t fmt = (mn[4] == 'd') ? 1U : 0U;
            /* fmv.<fmt> rd,rs == fsgnj.<fmt> rd,rs,rs (funct5=00100) */
            emit_le32((4U << 27) | (fmt << 25) |
                      ((uint32_t)op[1].reg << 20) | ((uint32_t)op[1].reg << 15) |
                      ((uint32_t)op[0].reg << 7) | 0x53U);
            return;
        }
    }

    /* FP arithmetic / compare / convert (OP-FP 0x53, Stage S4: the
     * QBE rv64 optab FP set, emit.c:13-92).  Layout: bits31-27 select
     * the operation family, bits26-25 = fmt (0=.s, 1=.d), bits14-12 =
     * rm or sub-opcode.  Defaults match riscv64-unknown-elf-as
     * -mno-relax (verified word-by-word): arith/sqrt/fp-fp converts
     * take rm=dyn(7) when no rm operand is written, except
     * fcvt.d.s and fcvt.d.w/fcvt.d.wu which GAS encodes with rm=0.
     * fge/fgt are GAS pseudos
     * (fle/flt with rs1/rs2 swapped).  The fsgnj/fmin/fmax/fsqrt
     * forms are not in QBE's optab but share these formats; fneg
     * rides the
     * fsgnj encoding with rs2=rs1, f3=1. */
    {
        static const struct { const char *n; uint32_t f5; } arith[] = {
            { "fadd", 0 }, { "fsub", 1 }, { "fmul", 2 }, { "fdiv", 3 },
            { NULL, 0 }
        };
        for (int i = 0; arith[i].n != NULL; i++) {
            size_t bl = strlen(arith[i].n);
            if (strncmp(mn, arith[i].n, bl) != 0 || mn[bl] != '.') continue;
            uint32_t fmt;
            if (strcmp(mn + bl, ".s") == 0) fmt = 0;
            else if (strcmp(mn + bl, ".d") == 0) fmt = 1;
            else die_line("bad FP format suffix");
            if (nop != 3 && nop != 4) die_line("bad FP arithmetic operands");
            if (op[0].kind != RVK_FPREG || op[1].kind != RVK_FPREG ||
                op[2].kind != RVK_FPREG)
                die_line("FP arithmetic operands must be FP registers");
            emit_le32((arith[i].f5 << 27) | (fmt << 25) |
                      ((uint32_t)op[2].reg << 20) |
                      ((uint32_t)op[1].reg << 15) |
                      ((uint32_t)(nop == 4 ? rv_fp_rm(&op[3]) : 7) << 12) |
                      ((uint32_t)op[0].reg << 7) | 0x53U);
            return;
        }
        if (nop >= 1 && (strcmp(mn, "fneg.s") == 0 ||
                         strcmp(mn, "fneg.d") == 0)) {
            if (nop != 2 || op[0].kind != RVK_FPREG ||
                op[1].kind != RVK_FPREG)
                die_line("bad fneg operands");
            emit_le32((4U << 27) | ((mn[5] == 'd' ? 1U : 0U) << 25) |
                      ((uint32_t)op[1].reg << 20) |
                      ((uint32_t)op[1].reg << 15) | (1U << 12) |
                      ((uint32_t)op[0].reg << 7) | 0x53U);
            return;
        }
        {
            static const struct { const char *n; uint32_t f5, f3; } sgnj[] = {
                { "fsgnj", 4, 0 }, { "fsgnjn", 4, 1 }, { "fsgnjx", 4, 2 },
                { "fmin", 5, 0 }, { "fmax", 5, 1 }, { NULL, 0, 0 }
            };
            for (int i = 0; sgnj[i].n != NULL; i++) {
                size_t bl = strlen(sgnj[i].n);
                if (strncmp(mn, sgnj[i].n, bl) != 0 || mn[bl] != '.')
                    continue;
                uint32_t fmt;
                if (strcmp(mn + bl, ".s") == 0) fmt = 0;
                else if (strcmp(mn + bl, ".d") == 0) fmt = 1;
                else die_line("bad FP format suffix");
                if (nop != 3 || op[0].kind != RVK_FPREG ||
                    op[1].kind != RVK_FPREG || op[2].kind != RVK_FPREG)
                    die_line("bad FP sign/min/max operands");
                emit_le32((sgnj[i].f5 << 27) | (fmt << 25) |
                          ((uint32_t)op[2].reg << 20) |
                          ((uint32_t)op[1].reg << 15) |
                          (sgnj[i].f3 << 12) |
                          ((uint32_t)op[0].reg << 7) | 0x53U);
                return;
            }
        }
        if ((strcmp(mn, "fsqrt.s") == 0 || strcmp(mn, "fsqrt.d") == 0)) {
            if ((nop != 2 && nop != 3) || op[0].kind != RVK_FPREG ||
                op[1].kind != RVK_FPREG)
                die_line("bad fsqrt operands");
            emit_le32((11U << 27) | ((mn[6] == 'd' ? 1U : 0U) << 25) |
                      ((uint32_t)op[1].reg << 15) |
                      ((uint32_t)(nop == 3 ? rv_fp_rm(&op[2]) : 7) << 12) |
                      ((uint32_t)op[0].reg << 7) | 0x53U);
            return;
        }
        {
            static const struct { const char *n; uint32_t f3; int swap; } cmp[] = {
                { "feq", 2, 0 }, { "fle", 0, 0 }, { "flt", 1, 0 },
                { "fge", 0, 1 }, { "fgt", 1, 1 }, { NULL, 0, 0 }
            };
            for (int i = 0; cmp[i].n != NULL; i++) {
                size_t bl = strlen(cmp[i].n);
                if (strncmp(mn, cmp[i].n, bl) != 0 || mn[bl] != '.')
                    continue;
                uint32_t fmt;
                if (strcmp(mn + bl, ".s") == 0) fmt = 0;
                else if (strcmp(mn + bl, ".d") == 0) fmt = 1;
                else die_line("bad FP format suffix");
                if (nop != 3 || op[1].kind != RVK_FPREG ||
                    op[2].kind != RVK_FPREG)
                    die_line("bad FP compare operands");
                rv_need_reg(&op[0], "FP compare destination must be a GP register");
                emit_le32((20U << 27) | (fmt << 25) |
                          ((uint32_t)(cmp[i].swap ? op[1].reg : op[2].reg) << 20) |
                          ((uint32_t)(cmp[i].swap ? op[2].reg : op[1].reg) << 15) |
                          (cmp[i].f3 << 12) |
                          ((uint32_t)op[0].reg << 7) | 0x53U);
                return;
            }
        }
        if (strncmp(mn, "fcvt.", 5) == 0) {
            const char *dot = strchr(mn + 5, '.');
            int afp = 0, bfp = 0, av, bv;
            if (dot == NULL) die_line("bad fcvt mnemonic");
            av = rv_fp_class(mn + 5, (size_t)(dot - (mn + 5)), &afp);
            bv = rv_fp_class(dot + 1, strlen(dot + 1), &bfp);
            if (av < 0 || bv < 0) die_line("bad fcvt mnemonic");
            if (nop != 2 && nop != 3) die_line("bad fcvt operands");
            if (afp && bfp) {
                /* fcvt.s.d / fcvt.d.s: rs2 field = source fmt */
                if (op[0].kind != RVK_FPREG || op[1].kind != RVK_FPREG)
                    die_line("bad fcvt.fp-fp operands");
                emit_le32((8U << 27) | ((uint32_t)av << 25) |
                          ((uint32_t)bv << 20) |
                          ((uint32_t)op[1].reg << 15) |
                          ((uint32_t)(nop == 3 ? rv_fp_rm(&op[2])
                                               : (av == 1 && bv == 0) ? 0 : 7) << 12) |
                          ((uint32_t)op[0].reg << 7) | 0x53U);
            } else if (!afp && bfp) {
                /* fcvt.<int>.<fp>: rs2 field = dest int type */
                if (op[1].kind != RVK_FPREG)
                    die_line("bad fcvt.int-fp operands");
                rv_need_reg(&op[0], "fcvt int destination must be a GP register");
                emit_le32((24U << 27) | ((uint32_t)bv << 25) |
                          ((uint32_t)av << 20) |
                          ((uint32_t)op[1].reg << 15) |
                          ((uint32_t)(nop == 3 ? rv_fp_rm(&op[2]) : 7) << 12) |
                          ((uint32_t)op[0].reg << 7) | 0x53U);
            } else if (afp && !bfp) {
                /* fcvt.<fp>.<int>: rs2 field = source int type */
                if (op[0].kind != RVK_FPREG)
                    die_line("bad fcvt.fp-int operands");
                rv_need_reg(&op[1], "fcvt source must be a GP register");
                /* GAS quirk (verified): fcvt.d.w/fcvt.d.wu default
                 * to rm=0, all other int->fp forms to rm=dyn(7). */
                emit_le32((26U << 27) | ((uint32_t)av << 25) |
                          ((uint32_t)bv << 20) |
                          ((uint32_t)op[1].reg << 15) |
                          ((uint32_t)(nop == 3 ? rv_fp_rm(&op[2])
                                               : (av == 1 && bv < 2) ? 0 : 7) << 12) |
                          ((uint32_t)op[0].reg << 7) | 0x53U);
            } else {
                die_line("bad fcvt operand classes");
            }
            return;
        }
    }

    /* R-type ALU/MUL tables */
    {
        static const struct { const char *n; uint32_t f3; uint32_t f7; uint32_t opc; } rr[] = {
            { "add", 0, 0x00, 0x33 }, { "sub", 0, 0x20, 0x33 },
            { "sll", 1, 0x00, 0x33 }, { "slt", 2, 0x00, 0x33 },
            { "sltu", 3, 0x00, 0x33 }, { "xor", 4, 0x00, 0x33 },
            { "srl", 5, 0x00, 0x33 }, { "sra", 5, 0x20, 0x33 },
            { "or", 6, 0x00, 0x33 }, { "and", 7, 0x00, 0x33 },
            { "addw", 0, 0x00, 0x3B }, { "subw", 0, 0x20, 0x3B },
            { "sllw", 1, 0x00, 0x3B }, { "srlw", 5, 0x00, 0x3B },
            { "sraw", 5, 0x20, 0x3B },
            { "mul", 0, 0x01, 0x33 }, { "mulw", 0, 0x01, 0x3B },
            { "div", 4, 0x01, 0x33 }, { "divw", 4, 0x01, 0x3B },
            { "divu", 5, 0x01, 0x33 }, { "divuw", 5, 0x01, 0x3B },
            { "rem", 6, 0x01, 0x33 }, { "remw", 6, 0x01, 0x3B },
            { "remu", 7, 0x01, 0x33 }, { "remuw", 7, 0x01, 0x3B },
            { NULL, 0, 0, 0 }
        };
        for (int i = 0; rr[i].n != NULL; i++) {
            if (strcmp(mn, rr[i].n) != 0 || nop != 3) continue;
            rv_need_reg(&op[0], "R-type destination must be a register");
            rv_need_reg(&op[1], "R-type source must be a register");
            if (op[2].kind == RVK_REG) {
                emit_le32(rv_enc_r(rr[i].f7, op[2].reg, op[1].reg, rr[i].f3,
                                   op[0].reg, rr[i].opc));
                return;
            }
            if (op[2].kind == RVK_IMM) {
                /* GAS immediate forms: add/xor/and/or/slt/sltu and
                 * the shifts have I-type spellings under the same
                 * mnemonic; sub and the M-extension ops do not. */
                static const struct { const char *n; uint32_t f3; uint32_t opc; int shamt_hi; } im[] = {
                    { "add", 0, 0x13, 0 }, { "xor", 4, 0x13, 0 },
                    { "or", 6, 0x13, 0 }, { "and", 7, 0x13, 0 },
                    { "slt", 2, 0x13, 0 }, { "sltu", 3, 0x13, 0 },
                    { "addw", 0, 0x1B, 0 },
                    { "sll", 1, 0x13, 0x000 }, { "srl", 5, 0x13, 0x000 },
                    { "sra", 5, 0x13, 0x400 },
                    { "sllw", 1, 0x1B, 0x000 }, { "srlw", 5, 0x1B, 0x000 },
                    { "sraw", 5, 0x1B, 0x400 },
                    { NULL, 0, 0, 0 }
                };
                for (int j = 0; im[j].n != NULL; j++) {
                    if (strcmp(mn, im[j].n) != 0) continue;
                    int64_t v = op[2].expr.num;
                    if (im[j].f3 == 1 || im[j].f3 == 5) {
                        int64_t mx = (im[j].opc == 0x1BU) ? 31 : 63;
                        if (v < 0 || v > mx)
                            die_line("RISC-V shift amount out of range");
                        emit_le32(rv_enc_i((int64_t)im[j].shamt_hi | v,
                                           op[1].reg, im[j].f3, op[0].reg,
                                           im[j].opc));
                    } else {
                        if (v < -2048 || v > 2047)
                            die_line("RISC-V imm12 out of range");
                        emit_le32(rv_enc_i(v, op[1].reg, im[j].f3, op[0].reg,
                                           im[j].opc));
                    }
                    return;
                }
                die_line("immediate form of this RISC-V instruction is illegal (GAS agrees)");
            }
            die_line("bad R-type third operand");
        }
    }

    /* Explicit I-type ALU and shifts */
    {
        static const struct { const char *n; uint32_t f3; uint32_t opc; int64_t hi; int64_t mx; } ii[] = {
            { "addi", 0, 0x13, 0, -1 }, { "slti", 2, 0x13, 0, -1 },
            { "sltiu", 3, 0x13, 0, -1 }, { "xori", 4, 0x13, 0, -1 },
            { "ori", 6, 0x13, 0, -1 }, { "andi", 7, 0x13, 0, -1 },
            { "addiw", 0, 0x1B, 0, -1 },
            { "slli", 1, 0x13, 0x000, 63 }, { "srli", 5, 0x13, 0x000, 63 },
            { "srai", 5, 0x13, 0x400, 63 },
            { "slliw", 1, 0x1B, 0x000, 31 }, { "srliw", 5, 0x1B, 0x000, 31 },
            { "sraiw", 5, 0x1B, 0x400, 31 },
            { NULL, 0, 0, 0, 0 }
        };
        for (int i = 0; ii[i].n != NULL; i++) {
            if (strcmp(mn, ii[i].n) != 0 || nop != 3) continue;
            rv_need_reg(&op[0], "I-type destination must be a register");
            rv_need_reg(&op[1], "I-type source must be a register");
            if (op[2].kind == RVK_PLO || op[2].kind == RVK_LO) {
                uint32_t rt = (op[2].kind == RVK_PLO)
                                  ? R_RISCV_PCREL_LO12_I_ZX
                                  : R_RISCV_LO12_I_ZX;
                int sidx = find_or_add_sym(op[2].expr.sym);
                if (cur_pass == 2) add_reloc(sidx, rt, op[2].expr.num);
                emit_le32(rv_enc_i(0, op[1].reg, ii[i].f3, op[0].reg,
                                   ii[i].opc));
                return;
            }
            if (op[2].kind != RVK_IMM || op[2].expr.has_sym)
                die_line("bad I-type immediate");
            {
                int64_t v = op[2].expr.num;
                if (ii[i].mx >= 0) {
                    if (v < 0 || v > ii[i].mx)
                        die_line("RISC-V shift amount out of range");
                    emit_le32(rv_enc_i(ii[i].hi | v, op[1].reg, ii[i].f3,
                                       op[0].reg, ii[i].opc));
                } else {
                    if (v < -2048 || v > 2047)
                        die_line("RISC-V imm12 out of range");
                    emit_le32(rv_enc_i(v, op[1].reg, ii[i].f3, op[0].reg,
                                       ii[i].opc));
                }
            }
            return;
        }
    }

    fprintf(stderr, "as:%d: unknown RISC-V instruction '%s'\n",
            cur_line, mn_raw);
    exit(1);
}

static int is_st_reg(const struct operand *o)
{
    return o->kind == OP_REG && o->special == 6;
}

static void x87_mem_prefix(const struct operand *m, int rexw)
{
    if (m->kind != OP_MEM) die_line("x87 instruction requires memory operand");
    emit_mem_prefixes(m);
    int x = m->has_index ? m->index_reg : 0;
    int b = (m->has_base && !m->is_rip) ? m->base_reg : 0;
    if (rexw || x >= 8 || b >= 8) emit_rex_if_needed(rexw, 0, x, b, 0);
}

static void x87_mem_op(uint8_t opc, uint8_t ext, const struct operand *m)
{
    x87_mem_prefix(m, 0);
    emit_byte(opc);
    emit_modrm_op(ext, m, 0);
}

static int x87_reg_num(const struct operand *o)
{
    if (!is_st_reg(o)) die_line("x87 stack register operand required");
    return o->special_num & 7;
}

/* Encode x87 (and a few closely-related FPU/SSE state) instructions. */
static int handle_x87(const char *mn, const struct operand *op, int nop)
{
    /* No-operand x87 instructions. */
    static const struct { const char *n; uint32_t op; } zero[] = {
        {"fninit", 0xDBE3U}, {"finit", 0x9BDBE3U},
        {"fnclex", 0xDBE2U}, {"fclex", 0x9BDBE2U},
        {"fnop", 0xD9D0U},
        {"fld1", 0xD9E8U}, {"fldl2t", 0xD9E9U}, {"fldl2e", 0xD9EAU},
        {"fldpi", 0xD9EBU}, {"fldlg2", 0xD9ECU}, {"fldln2", 0xD9EDU},
        {"fldz", 0xD9EEU},
        {"f2xm1", 0xD9F0U}, {"fyl2x", 0xD9F1U}, {"fptan", 0xD9F2U},
        {"fpatan", 0xD9F3U}, {"fxtract", 0xD9F4U}, {"fprem1", 0xD9F5U},
        {"fdecstp", 0xD9F6U}, {"fincstp", 0xD9F7U}, {"fprem", 0xD9F8U},
        {"fyl2xp1", 0xD9F9U}, {"fsqrt", 0xD9FAU}, {"fsincos", 0xD9FBU},
        {"frndint", 0xD9FCU}, {"fscale", 0xD9FDU}, {"fsin", 0xD9FEU},
        {"fcos", 0xD9FFU},
        {"fchs", 0xD9E0U}, {"fabs", 0xD9E1U}, {"ftst", 0xD9E4U},
        {"fxam", 0xD9E5U},
        {"fcompp", 0xDED9U}, {"fucompp", 0xDAE9U},
        {NULL, 0}
    };
    if (nop == 0) {
        for (int i = 0; zero[i].n != NULL; i++) {
            if (strcmp(mn, zero[i].n) == 0) {
                uint32_t v = zero[i].op;
                if (v >> 16) emit_byte((uint8_t)(v >> 16));
                emit_byte((uint8_t)(v >> 8));
                emit_byte((uint8_t)v);
                return 1;
            }
        }
        if (strcmp(mn, "fwait") == 0 || strcmp(mn, "wait") == 0) {
            emit_byte(0x9BU);
            return 1;
        }
        if (strcmp(mn, "emms") == 0) {
            emit_byte(0x0FU); emit_byte(0x77U);
            return 1;
        }
        if (strcmp(mn, "fxch") == 0) {
            emit_byte(0xD9U); emit_byte(0xC9U);
            return 1;
        }
        if (strcmp(mn, "faddp") == 0 || strcmp(mn, "fmulp") == 0 ||
            strcmp(mn, "fsubp") == 0 || strcmp(mn, "fsubrp") == 0 ||
            strcmp(mn, "fdivp") == 0 || strcmp(mn, "fdivrp") == 0) {
            uint8_t regb = strcmp(mn, "faddp") == 0 ? 0U :
                           strcmp(mn, "fmulp") == 0 ? 1U :
                           strcmp(mn, "fsubp") == 0 ? 4U :
                           strcmp(mn, "fsubrp") == 0 ? 5U :
                           strcmp(mn, "fdivp") == 0 ? 6U : 7U;
            emit_byte(0xDEU);
            emit_byte((uint8_t)(0xC1U | (regb << 3)));
            return 1;
        }
    }

    /* Memory forms (loads/stores/arithmetic/control). */
    if (nop == 1 && op[0].kind == OP_MEM) {
        static const struct { const char *n; uint8_t op; uint8_t ext; uint8_t wait; } mt[] = {
            {"fadds",0xD8,0,0},{"faddl",0xDC,0,0},{"fadd",0xD8,0,0},
            {"fmuls",0xD8,1,0},{"fmull",0xDC,1,0},{"fmul",0xD8,1,0},
            {"fcoms",0xD8,2,0},{"fcompl",0xDC,2,0},{"fcom",0xD8,2,0},
            {"fcomps",0xD8,3,0},{"fcompl",0xDC,3,0},{"fcomp",0xD8,3,0},
            {"fsubs",0xD8,4,0},{"fsubl",0xDC,4,0},{"fsub",0xD8,4,0},
            {"fsubrs",0xD8,5,0},{"fsubrl",0xDC,5,0},{"fsubr",0xD8,5,0},
            {"fdivs",0xD8,6,0},{"fdivl",0xDC,6,0},{"fdiv",0xD8,6,0},
            {"fdivrs",0xD8,7,0},{"fdivrl",0xDC,7,0},{"fdivr",0xD8,7,0},
            {"fiadds",0xDE,0,0},{"fiaddl",0xDA,0,0},{"fiadd",0xDE,0,0},
            {"fimuls",0xDE,1,0},{"fimull",0xDA,1,0},{"fimul",0xDE,1,0},
            {"ficoms",0xDE,2,0},{"ficoml",0xDA,2,0},{"ficom",0xDE,2,0},
            {"ficomps",0xDE,3,0},{"ficompl",0xDA,3,0},{"ficomp",0xDE,3,0},
            {"fisubs",0xDE,4,0},{"fisubl",0xDA,4,0},{"fisub",0xDE,4,0},
            {"fisubrs",0xDE,5,0},{"fisubrl",0xDA,5,0},{"fisubr",0xDE,5,0},
            {"fidivs",0xDE,6,0},{"fidivl",0xDA,6,0},{"fidiv",0xDE,6,0},
            {"fidivrs",0xDE,7,0},{"fidivrl",0xDA,7,0},{"fidivr",0xDE,7,0},
            {"flds",0xD9,0,0},{"fldl",0xDD,0,0},{"fldt",0xDB,5,0},{"fld",0xD9,0,0},
            {"fsts",0xD9,2,0},{"fstl",0xDD,2,0},{"fst",0xD9,2,0},
            {"fstps",0xD9,3,0},{"fstpl",0xDD,3,0},{"fstpt",0xDB,7,0},
            {"fstp",0xD9,3,0},
            {"filds",0xDF,0,0},{"fildl",0xDB,0,0},{"fildll",0xDF,5,0},
            {"fildq",0xDF,5,0},{"fild",0xDF,0,0},
            {"fists",0xDF,2,0},{"fistl",0xDB,2,0},{"fist",0xDF,2,0},
            {"fistps",0xDF,3,0},{"fistpl",0xDB,3,0},{"fistpll",0xDF,7,0},
            {"fistpq",0xDF,7,0},{"fistp",0xDF,3,0},
            {"fisttps",0xDF,1,0},{"fisttpl",0xDB,1,0},{"fisttpll",0xDD,1,0},
            {"fisttpq",0xDD,1,0},{"fisttp",0xDF,1,0},
            {"fbld",0xDF,4,0},{"fbstp",0xDF,6,0},
            {"fldenv",0xD9,4,0},{"fnstenv",0xD9,6,0},{"fstenv",0xD9,6,1},
            {"fnsave",0xDD,6,0},{"fsave",0xDD,6,1},{"frstor",0xDD,4,0},
            {"fnstsw",0xDD,7,0},{"fstsw",0xDD,7,1},
            {"fnstcw",0xD9,7,0},{"fstcw",0xD9,7,1},{"fldcw",0xD9,5,0},
            {"ldmxcsr",0xAE,2,0},{"stmxcsr",0xAE,3,0},
            {NULL,0,0,0}
        };
        for (int i = 0; mt[i].n != NULL; i++) {
            if (strcmp(mn, mt[i].n) != 0) continue;
            if (mt[i].wait) emit_byte(0x9BU);
            if (mt[i].op == 0xAE) {
                x87_mem_prefix(&op[0], 0);
                emit_byte(0x0FU); emit_byte(0xAEU);
                emit_modrm_op(mt[i].ext, &op[0], 0);
            } else {
                x87_mem_op(mt[i].op, mt[i].ext, &op[0]);
            }
            return 1;
        }
        if (strcmp(mn, "fxsave") == 0 || strcmp(mn, "fxsaveq") == 0 ||
            strcmp(mn, "fxsave64") == 0) {
            int w = (mn[6] != '\0');
            x87_mem_prefix(&op[0], w);
            emit_byte(0x0FU); emit_byte(0xAEU);
            emit_modrm_op(0, &op[0], 0);
            return 1;
        }
        if (strcmp(mn, "fxrstor") == 0 || strcmp(mn, "fxrstorq") == 0 ||
            strcmp(mn, "fxrstor64") == 0) {
            int w = (mn[7] != '\0');
            x87_mem_prefix(&op[0], w);
            emit_byte(0x0FU); emit_byte(0xAEU);
            emit_modrm_op(1, &op[0], 0);
            return 1;
        }
        if (strcmp(mn, "xsave") == 0 || strcmp(mn, "xsaveq") == 0 ||
            strcmp(mn, "xsave64") == 0) {
            x87_mem_prefix(&op[0], mn[5] != '\0');
            emit_byte(0x0FU); emit_byte(0xAEU);
            emit_modrm_op(4, &op[0], 0);
            return 1;
        }
        if (strcmp(mn, "xrstor") == 0 || strcmp(mn, "xrstorq") == 0 ||
            strcmp(mn, "xrstor64") == 0) {
            x87_mem_prefix(&op[0], mn[6] != '\0');
            emit_byte(0x0FU); emit_byte(0xAEU);
            emit_modrm_op(5, &op[0], 0);
            return 1;
        }
        if (strcmp(mn, "xsaveopt") == 0 || strcmp(mn, "xsaveoptq") == 0 ||
            strcmp(mn, "xsaveopt64") == 0) {
            x87_mem_prefix(&op[0], strncmp(mn, "xsaveopt", 8) == 0 && mn[8] != '\0');
            emit_byte(0x0FU); emit_byte(0xAEU);
            emit_modrm_op(6, &op[0], 0);
            return 1;
        }
        if (strncmp(mn, "xsavec", 6) == 0 || strncmp(mn, "xsaves", 6) == 0 ||
            strncmp(mn, "xrstors", 7) == 0) {
            int ext, w;
            if (strncmp(mn, "xsavec", 6) == 0) { ext = 4; w = mn[6] != '\0'; }
            else if (strncmp(mn, "xsaves", 6) == 0) { ext = 5; w = mn[6] != '\0'; }
            else { ext = 3; w = mn[7] != '\0'; }
            x87_mem_prefix(&op[0], w);
            emit_byte(0x0FU); emit_byte(0xC7U);
            emit_modrm_op((uint8_t)ext, &op[0], 0);
            return 1;
        }
    }

    /* fstsw / fnstsw %ax */
    if (nop == 1 && op[0].kind == OP_REG && op[0].reg == 0 &&
        op[0].reg_sz == RSZ_16 && !op[0].special) {
        if (strcmp(mn, "fnstsw") == 0) {
            emit_byte(0xDFU); emit_byte(0xE0U); return 1;
        }
        if (strcmp(mn, "fstsw") == 0) {
            emit_byte(0x9BU); emit_byte(0xDFU); emit_byte(0xE0U); return 1;
        }
    }

    /* x87 register forms. */
    if (strcmp(mn, "fld") == 0 && nop == 1 && is_st_reg(&op[0])) {
        emit_byte(0xD9U); emit_byte((uint8_t)(0xC0U + x87_reg_num(&op[0])));
        return 1;
    }
    if (strcmp(mn, "fst") == 0 && nop == 1 && is_st_reg(&op[0])) {
        emit_byte(0xDDU); emit_byte((uint8_t)(0xD0U + x87_reg_num(&op[0])));
        return 1;
    }
    if (strcmp(mn, "fstp") == 0 && nop == 1 && is_st_reg(&op[0])) {
        emit_byte(0xDDU); emit_byte((uint8_t)(0xD8U + x87_reg_num(&op[0])));
        return 1;
    }
    if (strcmp(mn, "fxch") == 0 && nop == 1 && is_st_reg(&op[0])) {
        emit_byte(0xD9U); emit_byte((uint8_t)(0xC8U + x87_reg_num(&op[0])));
        return 1;
    }
    if (strcmp(mn, "ffree") == 0 && nop == 1 && is_st_reg(&op[0])) {
        emit_byte(0xDDU); emit_byte((uint8_t)(0xC0U + x87_reg_num(&op[0])));
        return 1;
    }
    if (strcmp(mn, "ffreep") == 0 && nop == 1 && is_st_reg(&op[0])) {
        emit_byte(0xDFU); emit_byte((uint8_t)(0xC0U + x87_reg_num(&op[0])));
        return 1;
    }
    if (strcmp(mn, "fcom") == 0 || strcmp(mn, "fcomp") == 0 ||
        strcmp(mn, "fucom") == 0 || strcmp(mn, "fucomp") == 0) {
        int i = 1;
        if (nop == 1 && is_st_reg(&op[0])) i = x87_reg_num(&op[0]);
        else if (nop != 0) return 0;
        if (strcmp(mn, "fcom") == 0) { emit_byte(0xD8U); emit_byte((uint8_t)(0xD0U + i)); }
        else if (strcmp(mn, "fcomp") == 0) { emit_byte(0xD8U); emit_byte((uint8_t)(0xD8U + i)); }
        else if (strcmp(mn, "fucom") == 0) { emit_byte(0xDDU); emit_byte((uint8_t)(0xE0U + i)); }
        else { emit_byte(0xDDU); emit_byte((uint8_t)(0xE8U + i)); }
        return 1;
    }
    if (strcmp(mn, "fcomi") == 0 || strcmp(mn, "fcomip") == 0 ||
        strcmp(mn, "fucomi") == 0 || strcmp(mn, "fucomip") == 0) {
        if (nop != 2 || !is_st_reg(&op[0]) || !is_st_reg(&op[1]))
            return 0;
        if (x87_reg_num(&op[1]) != 0) return 0;
        int i = x87_reg_num(&op[0]);
        int is_u = (mn[0] == 'f' && mn[1] == 'u');
        int is_p = strstr(mn, "ip") != NULL;
        emit_byte(is_p ? 0xDFU : 0xDBU);
        emit_byte((uint8_t)((is_u ? 0xE8U : 0xF0U) + i));
        return 1;
    }
    {
        static const struct { const char *n; uint8_t opc; uint8_t cc; } cmov[] = {
            {"fcmovb",0xDA,0},{"fcmove",0xDA,1},{"fcmovbe",0xDA,2},
            {"fcmovu",0xDA,3},{"fcmovnb",0xDB,0},{"fcmovne",0xDB,1},
            {"fcmovnbe",0xDB,2},{"fcmovnu",0xDB,3},{NULL,0,0}
        };
        for (int i = 0; cmov[i].n != NULL; i++) {
            if (strcmp(mn, cmov[i].n) == 0 && nop == 2 &&
                is_st_reg(&op[0]) && is_st_reg(&op[1]) &&
                x87_reg_num(&op[1]) == 0) {
                emit_byte(cmov[i].opc);
                emit_byte((uint8_t)(0xC0U | (cmov[i].cc << 3) |
                                    x87_reg_num(&op[0])));
                return 1;
            }
        }
    }
    {
        /* fadd/fmul/fsub/fsubr/fdiv/fdivr and pop forms faddp/... */
        static const struct { const char *n; uint8_t regb; int pop; } ar[] = {
            {"fadd",0,0},{"fmul",1,0},{"fsub",4,0},{"fsubr",5,0},
            {"fdiv",6,0},{"fdivr",7,0},
            {"faddp",0,1},{"fmulp",1,1},{"fsubp",4,1},{"fsubrp",5,1},
            {"fdivp",6,1},{"fdivrp",7,1},
            {NULL,0,0}
        };
        for (int i = 0; ar[i].n != NULL; i++) {
            if (strcmp(mn, ar[i].n) != 0) continue;
            if (ar[i].pop) {
                int idx = 1;
                if (nop == 1 && is_st_reg(&op[0])) idx = x87_reg_num(&op[0]);
                else if (nop == 2 && is_st_reg(&op[0]) && is_st_reg(&op[1])) {
                    if (x87_reg_num(&op[0]) == 0) idx = x87_reg_num(&op[1]);
                    else if (x87_reg_num(&op[1]) == 0) idx = x87_reg_num(&op[0]);
                    else idx = x87_reg_num(&op[1]);
                } else if (nop != 0) return 0;
                emit_byte(0xDEU);
                emit_byte((uint8_t)(0xC0U | (ar[i].regb << 3) | idx));
                return 1;
            }
            if (nop == 1 && is_st_reg(&op[0])) {
                emit_byte(0xD8U);
                emit_byte((uint8_t)(0xC0U | (ar[i].regb << 3) |
                                    x87_reg_num(&op[0])));
                return 1;
            }
            if (nop == 2 && is_st_reg(&op[0]) && is_st_reg(&op[1])) {
                int n0 = x87_reg_num(&op[0]), n1 = x87_reg_num(&op[1]);
                if (n0 == 0) {
                    emit_byte(0xDCU);
                    emit_byte((uint8_t)(0xC0U | (ar[i].regb << 3) | n1));
                    return 1;
                }
                if (n1 == 0) {
                    emit_byte(0xD8U);
                    emit_byte((uint8_t)(0xC0U | (ar[i].regb << 3) | n0));
                    return 1;
                }
            }
            return 0;
        }
    }
    return 0;
}

/* A GP register source must be a real general-purpose register of the
   width the mnemonic suffix (or the destination) selects: control,
   segment, debug and x87 registers are not encodable here, and GNU as
   rejects a width mix instead of widening or narrowing silently. */
static void gp_src_sz_ok(const char *mn, const struct operand *src, enum reg_sz sz)
{
    if (src->kind == OP_REG && src->special)
        die_linef("%s source must be a general-purpose register or memory", mn);
    if (src->kind == OP_REG && !src->is_xmm && src->reg_sz != sz)
        die_linef("%s source and destination sizes differ", mn);
}

static int handle_misc_x86(const char *mn, const struct operand *op, int nop)
{
    /* bsf / bsr: 0F BC / BD /r */
    if ((strncmp(mn, "bsf", 3) == 0 || strncmp(mn, "bsr", 3) == 0) &&
        nop == 2 && op[1].kind == OP_REG && !op[1].is_xmm && !op[1].special) {
        char sfx = mn[3];
        if (sfx == '\0' || sfx == 'w' || sfx == 'l' || sfx == 'q') {
            enum reg_sz sz = infer_sz(sfx, &op[1], NULL);
            if (sz != RSZ_8) {
                emit_prefix_and_rex(sz, op[1].reg, &op[0], 0);
                emit_byte(0x0FU);
                emit_byte(mn[2] == 'f' ? 0xBCU : 0xBDU);
                emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
                return 1;
            }
        }
    }
    /* tzcnt / lzcnt: F3 [66] [REX.W] 0F BC/BD /r.
       The opcode selects the instruction (BC = tzcnt, BD = lzcnt); the
       mnemonic does not do so by itself. */
    if ((strncmp(mn, "tzcnt", 5) == 0 || strncmp(mn, "lzcnt", 5) == 0) &&
        nop == 2 && op[1].kind == OP_REG && !op[1].is_xmm &&
        !op[1].special && op[0].kind != OP_IMM) {
        char sfx = mn[5];
        if (sfx == '\0' || sfx == 'w' || sfx == 'l' || sfx == 'q') {
            enum reg_sz sz = infer_sz(sfx, &op[1], NULL);
            if (sz != RSZ_8) {
                gp_src_sz_ok(mn, &op[0], sz);
                emit_mem_prefixes(&op[0]);
                emit_opsize_prefix(sz);
                emit_byte(0xF3U);
                if (x86_mode() == 64) {
                    int x = (op[0].kind == OP_MEM && op[0].has_index)
                                ? op[0].index_reg : 0;
                    int b = (op[0].kind == OP_REG) ? op[0].reg :
                            (op[0].kind == OP_MEM && op[0].has_base &&
                             !op[0].is_rip) ? op[0].base_reg : 0;
                    emit_rex_if_needed(sz == RSZ_64, op[1].reg, x, b, 0);
                }
                emit_byte(0x0FU);
                emit_byte(strncmp(mn, "tzcnt", 5) == 0 ? 0xBCU : 0xBDU);
                emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
                return 1;
            }
        }
    }
    /* popcnt: F3 [66] [REX.W] 0F B8 /r */
    if (strncmp(mn, "popcnt", 6) == 0 && nop == 2 &&
        op[1].kind == OP_REG && !op[1].is_xmm && !op[1].special) {
        char sfx = mn[6];
        if (sfx == '\0' || sfx == 'w' || sfx == 'l' || sfx == 'q') {
            enum reg_sz sz = infer_sz(sfx, &op[1], NULL);
            if (sz != RSZ_8 && op[0].kind != OP_IMM) {
                gp_src_sz_ok(mn, &op[0], sz);
                emit_mem_prefixes(&op[0]);
                emit_opsize_prefix(sz);
                emit_byte(0xF3U);
                if (x86_mode() == 64) {
                    int x = (op[0].kind == OP_MEM && op[0].has_index) ? op[0].index_reg : 0;
                    int b = (op[0].kind == OP_REG) ? op[0].reg :
                            (op[0].kind == OP_MEM && op[0].has_base && !op[0].is_rip)
                                ? op[0].base_reg : 0;
                    emit_rex_if_needed(sz == RSZ_64, op[1].reg, x, b, 0);
                }
                emit_byte(0x0FU); emit_byte(0xB8U);
                emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
                return 1;
            }
        }
    }
    /* rdrand / rdseed */
    if ((strcmp(mn, "rdrand") == 0 || strcmp(mn, "rdseed") == 0) &&
        nop == 1 && op[0].kind == OP_REG && !op[0].is_xmm && !op[0].special) {
        int is_seed = mn[1] == 'd' && mn[2] == 's';
        enum reg_sz sz = op[0].reg_sz;
        if (sz == RSZ_16) emit_byte(0x66U);
        if (x86_mode() == 64)
            emit_rex_if_needed(sz == RSZ_64, 0, 0, op[0].reg, 0);
        emit_byte(0x0FU); emit_byte(0xC7U);
        emit_modrm_op(is_seed ? 7U : 6U, &op[0], 0);
        return 1;
    }
    if (strcmp(mn, "rdpmc") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x33U); return 1;
    }
    if ((strcmp(mn, "invpcid") == 0 || strcmp(mn, "invpcidq") == 0) &&
        nop == 2 && op[0].kind == OP_MEM && op[1].kind == OP_REG &&
        !op[1].is_xmm && !op[1].special) {
        emit_mem_prefixes(&op[0]);
        emit_byte(0x66U);
        if (x86_mode() == 64) {
            int x = op[0].has_index ? op[0].index_reg : 0;
            int b = (op[0].has_base && !op[0].is_rip) ? op[0].base_reg : 0;
            emit_rex_if_needed(0, op[1].reg, x, b, 0);
        }
        emit_byte(0x0FU); emit_byte(0x38U); emit_byte(0x82U);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return 1;
    }
    if (strcmp(mn, "stac") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xCBU); return 1;
    }
    if (strcmp(mn, "clac") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xCAU); return 1;
    }
    if (strcmp(mn, "xgetbv") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xD0U); return 1;
    }
    if (strcmp(mn, "xsetbv") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xD1U); return 1;
    }
    if (strcmp(mn, "rdpkru") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xEEU); return 1;
    }
    if (strcmp(mn, "wrpkru") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xEFU); return 1;
    }
    if (strcmp(mn, "monitor") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xC8U); return 1;
    }
    if (strcmp(mn, "mwait") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xC9U); return 1;
    }
    if (strcmp(mn, "monitorx") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xFAU); return 1;
    }
    if (strcmp(mn, "mwaitx") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xFBU); return 1;
    }
    /* clflush/clflushopt/clwb and prefetchw */
    if ((strcmp(mn, "clflush") == 0 || strcmp(mn, "clflushopt") == 0 ||
         strcmp(mn, "clwb") == 0) && nop == 1 && op[0].kind == OP_MEM) {
        int opt = strcmp(mn, "clwb") != 0;
        if (strcmp(mn, "clflush") != 0) emit_byte(0x66U);
        x87_mem_prefix(&op[0], 0);
        emit_byte(0x0FU); emit_byte(0xAEU);
        emit_modrm_op(strcmp(mn, "clwb") == 0 ? 6U : 7U, &op[0], 0);
        (void)opt;
        return 1;
    }
    if ((strcmp(mn, "prefetchw") == 0 || strcmp(mn, "prefetchwt1") == 0) &&
        nop == 1 && op[0].kind == OP_MEM) {
        x87_mem_prefix(&op[0], 0);
        emit_byte(0x0FU); emit_byte(0x0DU);
        emit_modrm_op(strcmp(mn, "prefetchw") == 0 ? 1U : 2U, &op[0], 0);
        return 1;
    }
    return 0;
}

static void assemble_insn(const char *mn_raw, char *rest)
{
    if (opt_riscv) { assemble_insn_rv(mn_raw, rest); return; }

    char mn[32];
    size_t ml = strlen(mn_raw);
    if (ml >= sizeof(mn)) die_line("mnemonic too long");
    for (size_t i = 0; i <= ml; i++) mn[i] = (char)tolower((unsigned char)mn_raw[i]);

    char *ops_s[4] = { NULL, NULL, NULL, NULL };
    int nop = 0;
    /* 4 slots: VEX/EVEX three-operand forms add an immediate operand
       (vpalignr $n, src2, src1, dst), so the historical 3 would truncate. */
    split_ops(rest, ops_s, 4, &nop);
    struct operand op[4];
    for (int i = 0; i < nop; i++) parse_operand(ops_s[i], &op[i]);

    if (handle_sse(mn, op, nop)) return;
    if (handle_x87(mn, op, nop)) return;
    if (handle_misc_x86(mn, op, nop)) return;

    if (strcmp(mn, "endbr64") == 0 && nop == 0) {
        /* CET indirect-branch landing pad, emitted by the QBE/host
           toolchain at every function entry.  Encode the real bytes
           (F3 0F 1E FA = endbr64): on any pre-CET CPU (and Cproc-Linux has
           no CET enforcement planned) the F3 0F 1E form decodes as a
           multi-byte NOP, so the bytes are a no-op here while staying
           bit-identical to GAS output for host-linked tests/objdump
           comparisons.  A plain 0x90 would also run, but would make
           object bytes differ from every other assembler for no gain. */
        emit_byte(0xF3U); emit_byte(0x0FU); emit_byte(0x1EU); emit_byte(0xFAU);
        return;
    }
    if (strcmp(mn, "endbr32") == 0 && nop == 0) {
        emit_byte(0xF3U); emit_byte(0x0FU); emit_byte(0x1EU); emit_byte(0xFBU);
        return;
    }
    if (strcmp(mn, "ud2") == 0 && nop == 0) { emit_byte(0x0FU); emit_byte(0x0BU); return; }
    if (strcmp(mn, "ud1") == 0 && nop == 2 && op[1].kind == OP_REG) {
        enum reg_sz sz = infer_sz('\0', &op[1], NULL);
        emit_prefix_and_rex(sz, op[1].reg, &op[0], 0);
        emit_byte(0x0FU); emit_byte(0xB9U);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return;
    }
    if (strcmp(mn, "nop") == 0) { emit_byte(0x90U); return; }
    if (strcmp(mn, "cld") == 0) { emit_byte(0xFCU); return; }
    if (strcmp(mn, "std") == 0) { emit_byte(0xFDU); return; }
    if (strcmp(mn, "clc") == 0) { emit_byte(0xF8U); return; }
    if (strcmp(mn, "stc") == 0) { emit_byte(0xF9U); return; }
    if (strcmp(mn, "cmc") == 0) { emit_byte(0xF5U); return; }
    if (strcmp(mn, "leave") == 0) {
        if (code16gcc_mode && x86_mode() == 16) emit_byte(0x66U);
        emit_byte(0xC9U); return;
    }
    if (strcmp(mn, "ret") == 0 || strcmp(mn, "retq") == 0 || strcmp(mn, "retl") == 0 ||
        strcmp(mn, "retw") == 0) {
        if (strcmp(mn, "retw") == 0) emit_opsize_prefix(RSZ_16);
        else if (strcmp(mn, "retl") == 0) emit_opsize_prefix(RSZ_32);
        else if (strcmp(mn, "ret") == 0 && code16gcc_mode)
            emit_opsize_prefix(RSZ_32);
        else if (strcmp(mn, "retq") == 0 && x86_mode() == 16)
            emit_opsize_prefix(RSZ_64);
        emit_byte(0xC3U);
        return;
    }
    if (strcmp(mn, "syscall") == 0) { emit_byte(0x0FU); emit_byte(0x05U); return; }
    if (strcmp(mn, "cdq") == 0 || strcmp(mn, "cltd") == 0) {
        emit_opsize_prefix(RSZ_32);
        emit_byte(0x99U); return;
    }
    if (strcmp(mn, "cqo") == 0 || strcmp(mn, "cqto") == 0) {
        if (x86_mode() == 64) emit_byte(0x48U);
        emit_byte(0x99U);
        return;
    }
    if (strcmp(mn, "cwtl") == 0 || strcmp(mn, "cwde") == 0) {
        emit_opsize_prefix(RSZ_32); emit_byte(0x98U); return;
    }
    if (strcmp(mn, "cdqe") == 0) { if (x86_mode() == 64) emit_byte(0x48U); emit_byte(0x98U); return; }
    if (strcmp(mn, "int") == 0 && nop == 1 && op[0].kind == OP_IMM) {
        emit_byte(0xCDU);
        emit_byte((uint8_t)op[0].expr.num);
        return;
    }
    if ((strcmp(mn, "rep") == 0 || strcmp(mn, "repe") == 0 ||
         strcmp(mn, "repz") == 0) && nop == 0) { emit_byte(0xF3U); return; }
    if ((strcmp(mn, "repne") == 0 || strcmp(mn, "repnz") == 0) && nop == 0) {
        emit_byte(0xF2U); return;
    }
    if (strcmp(mn, "movsb") == 0 && nop == 0) { emit_byte(0xA4U); return; }
    if (strcmp(mn, "stosb") == 0 && nop == 0) { emit_byte(0xAAU); return; }
    if (strcmp(mn, "lodsb") == 0 && nop == 0) { emit_byte(0xACU); return; }
    if (strcmp(mn, "scasb") == 0 && nop == 0) { emit_byte(0xAEU); return; }
    if (strcmp(mn, "cmpsb") == 0 && nop == 0) { emit_byte(0xA6U); return; }
    {
        static const struct { const char *n; uint8_t op; int p66; } strs[] = {
            {"insb", 0x6CU, 0}, {"insw", 0x6DU, 1}, {"insl", 0x6DU, 0},
            {"insd", 0x6DU, 0},
            {"outsb", 0x6EU, 0}, {"outsw", 0x6FU, 1}, {"outsl", 0x6FU, 0},
            {"outsd", 0x6FU, 0},
            {"movsw", 0xA5U, 1}, {"movsl", 0xA5U, 0}, {"movsd", 0xA5U, 0},
            {"stosw", 0xABU, 1}, {"stosl", 0xABU, 0}, {"stosd", 0xABU, 0},
            {"lodsw", 0xADU, 1}, {"lodsl", 0xADU, 0}, {"lodsd", 0xADU, 0},
            {"scasw", 0xAFU, 1}, {"scasl", 0xAFU, 0}, {"scasd", 0xAFU, 0},
            {"cmpsw", 0xA7U, 1}, {"cmpsl", 0xA7U, 0}, {"cmpsd", 0xA7U, 0},
            {NULL, 0, 0}
        };
        for (int i = 0; strs[i].n != NULL; i++) {
            if (strcmp(mn, strs[i].n) == 0 && nop == 0) {
                emit_opsize_prefix(strs[i].p66 ? RSZ_16 : RSZ_32);
                emit_byte(strs[i].op);
                return;
            }
        }
    }
    if (strcmp(mn, "cli") == 0 && nop == 0) { emit_byte(0xFAU); return; }
    if (strcmp(mn, "sti") == 0 && nop == 0) { emit_byte(0xFBU); return; }
    if (strcmp(mn, "hlt") == 0 && nop == 0) { emit_byte(0xF4U); return; }
    if (strcmp(mn, "pause") == 0 && nop == 0) {
        emit_byte(0xF3U); emit_byte(0x90U); return;
    }
    if (strcmp(mn, "mfence") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0xAEU); emit_byte(0xF0U); return;
    }
    if (strcmp(mn, "lfence") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0xAEU); emit_byte(0xE8U); return;
    }
    if (strcmp(mn, "sfence") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0xAEU); emit_byte(0xF8U); return;
    }
    if (strcmp(mn, "cpuid") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0xA2U); return;
    }
    if (strcmp(mn, "rdmsr") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x32U); return;
    }
    if (strcmp(mn, "wrmsr") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x30U); return;
    }
    if ((strcmp(mn, "rdgsbase") == 0 || strcmp(mn, "wrgsbase") == 0 ||
         strcmp(mn, "rdfsbase") == 0 || strcmp(mn, "wrfsbase") == 0) && nop == 1 &&
        op[0].kind == OP_REG) {
        int is_wr = mn[0] == 'w';
        int is_gs = strstr(mn, "gs") != NULL;
        emit_byte(0xF3U);
        if (x86_mode() == 64 && op[0].reg_sz == RSZ_64)
            emit_rex_if_needed(1, 0, 0, op[0].reg, 0);
        else if (x86_mode() == 64 && (op[0].reg & 8))
            emit_rex_if_needed(0, 0, 0, op[0].reg, 0);
        emit_byte(0x0FU); emit_byte(0xAEU);
        emit_modrm_op(is_wr ? (is_gs ? 3 : 2) : (is_gs ? 1 : 0), &op[0], 0);
        return;
    }
    if ((strcmp(mn, "pushf") == 0 || strcmp(mn, "pushfl") == 0 ||
         strcmp(mn, "pushfq") == 0) && nop == 0) {
        if (strcmp(mn, "pushfl") == 0 && x86_mode() != 32) emit_byte(0x66U);
        else if (strcmp(mn, "pushfq") == 0 && x86_mode() == 16) emit_byte(0x66U);
        emit_byte(0x9CU); return;
    }
    if ((strcmp(mn, "popf") == 0 || strcmp(mn, "popfl") == 0 ||
         strcmp(mn, "popfq") == 0) && nop == 0) {
        if (strcmp(mn, "popfl") == 0 && x86_mode() != 32) emit_byte(0x66U);
        else if (strcmp(mn, "popfq") == 0 && x86_mode() == 16) emit_byte(0x66U);
        emit_byte(0x9DU); return;
    }
    if (strcmp(mn, "int3") == 0 && nop == 0) { emit_byte(0xCCU); return; }
    if (strcmp(mn, "swapgs") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xF8U); return;
    }
    if (strcmp(mn, "movsq") == 0 && nop == 0) {
        if (x86_mode() == 64) emit_byte(0x48U); emit_byte(0xA5U); return;
    }
    if (strcmp(mn, "stosq") == 0 && nop == 0) {
        if (x86_mode() == 64) emit_byte(0x48U); emit_byte(0xABU); return;
    }
    if (strcmp(mn, "lodsq") == 0 && nop == 0) {
        if (x86_mode() == 64) emit_byte(0x48U); emit_byte(0xADU); return;
    }
    if (strcmp(mn, "scasq") == 0 && nop == 0) {
        if (x86_mode() == 64) emit_byte(0x48U); emit_byte(0xAFU); return;
    }
    if (strcmp(mn, "cmpsq") == 0 && nop == 0) {
        if (x86_mode() == 64) emit_byte(0x48U); emit_byte(0xA7U); return;
    }
    if (strcmp(mn, "pushal") == 0 && nop == 0) { emit_opsize_prefix(RSZ_32); emit_byte(0x60U); return; }
    if (strcmp(mn, "popal") == 0 && nop == 0) { emit_opsize_prefix(RSZ_32); emit_byte(0x61U); return; }
    if (strcmp(mn, "lretq") == 0 && nop == 0) {
        if (x86_mode() == 64) emit_byte(0x48U); emit_byte(0xCBU); return;
    }
    if (strcmp(mn, "lretw") == 0 && nop == 0) { emit_opsize_prefix(RSZ_16); emit_byte(0xCBU); return; }
    if (strcmp(mn, "lret") == 0 || strcmp(mn, "lretl") == 0) {
        if (strcmp(mn, "lretl") == 0 ||
            (strcmp(mn, "lret") == 0 && code16gcc_mode))
            emit_opsize_prefix(RSZ_32);
        emit_byte(0xCBU); return;
    }
    if ((strcmp(mn, "iretq") == 0 || strcmp(mn, "iret") == 0) && nop == 0) {
        if (opt_64) emit_byte(0x48U);
        emit_byte(0xCFU);
        return;
    }

    /* in / out */
    if (((strcmp(mn, "inb") == 0 || strcmp(mn, "inw") == 0 ||
          strcmp(mn, "inl") == 0 || strcmp(mn, "outb") == 0 ||
          strcmp(mn, "outw") == 0 || strcmp(mn, "outl") == 0)) && nop == 2) {
        int is_out = mn[0] == 'o';
        int szc = mn[strlen(mn) - 1U];
        if (szc == 'w') emit_opsize_prefix(RSZ_16);
        else if (szc == 'l' || szc == 'd') emit_opsize_prefix(RSZ_32);
        if (!is_out) {
            /* inb %dx, %al / inb (%dx), %al / inb $port, %al */
            if ((op[0].kind == OP_REG && op[0].reg == 2) ||
                (op[0].kind == OP_MEM && op[0].has_base && op[0].base_reg == 2 &&
                 !op[0].has_index && !op[0].is_rip && op[0].expr.num == 0)) {
                emit_byte(szc == 'b' ? 0xECU : 0xEDU); return;
            }
            if (op[0].kind == OP_IMM) {
                emit_byte(szc == 'b' ? 0xE4U : 0xE5U);
                emit_byte((uint8_t)op[0].expr.num);
                return;
            }
        } else {
            if ((op[1].kind == OP_REG && op[1].reg == 2) ||
                (op[1].kind == OP_MEM && op[1].has_base && op[1].base_reg == 2 &&
                 !op[1].has_index && !op[1].is_rip && op[1].expr.num == 0)) {
                emit_byte(szc == 'b' ? 0xEEU : 0xEFU); return;
            }
            if (op[1].kind == OP_IMM) {
                emit_byte(szc == 'b' ? 0xE6U : 0xE7U);
                emit_byte((uint8_t)op[1].expr.num);
                return;
            }
        }
        die_line("unsupported in/out form");
    }

    /* Prefetch hints: 0F 18 /0..3 (nta,t0,t1,t2) */
    if (strcmp(mn, "prefetchnta") == 0 || strcmp(mn, "prefetcht0") == 0 ||
        strcmp(mn, "prefetcht1") == 0 || strcmp(mn, "prefetcht2") == 0) {
        if (nop != 1 || op[0].kind != OP_MEM) die_line("prefetch needs memory operand");
        uint8_t ext = strcmp(mn, "prefetchnta") == 0 ? 0U :
                      strcmp(mn, "prefetcht0") == 0 ? 1U :
                      strcmp(mn, "prefetcht1") == 0 ? 2U : 3U;
        emit_prefix_and_rex(RSZ_32, 0, &op[0], 0);
        emit_byte(0x0FU); emit_byte(0x18U);
        emit_modrm_op(ext, &op[0], 0);
        return;
    }
    /* movnti src GP reg, dst mem: 0F C3 /r (REX.W for 64-bit src) */
    if (strcmp(mn, "movnti") == 0 && nop == 2 && op[0].kind == OP_REG &&
        op[1].kind == OP_MEM) {
        int w64 = (op[0].reg_sz == RSZ_64);
        if (x86_mode() == 64) emit_rex_if_needed(w64, op[0].reg, 0,
            op[1].has_base && !op[1].is_rip ? op[1].base_reg : 0u, 0);
        emit_byte(0x0FU); emit_byte(0xC3U);
        emit_modrm_op((uint8_t)op[0].reg, &op[1], 0);
        return;
    }
    /* Bit test family: bt/bts/btr/btc r/m, reg or imm8 */
    {
        static const struct { const char *n; uint8_t reg_opc; uint8_t ext; } bts[] = {
            {"bt", 0xA3, 4}, {"bts", 0xAB, 5}, {"btr", 0xB3, 6},
            {"btc", 0xBB, 7}, {NULL, 0, 0}
        };
        for (int bi = 0; bts[bi].n != NULL; bi++) {
            size_t nl = strlen(bts[bi].n);
            if (strncmp(mn, bts[bi].n, nl) == 0 && nop == 2 &&
                (mn[nl] == '\0' || mn[nl] == 'b' || mn[nl] == 'w' ||
                 mn[nl] == 'l' || mn[nl] == 'q')) {
                enum reg_sz sz = infer_sz(mn[nl], (op[0].kind == OP_REG) ? &op[0] : &op[1],
                                          &op[1]);
                int byte_op = (sz == RSZ_8);
                if (op[0].kind == OP_IMM) {
                    emit_prefix_and_rex(sz, 0, &op[1], byte_op);
                    emit_byte(0x0FU); emit_byte(0xBAU);
                    emit_modrm_op(bts[bi].ext, &op[1], 1);
                    emit_byte((uint8_t)op[0].expr.num);
                    return;
                }
                if (op[0].kind == OP_REG) {
                    emit_prefix_and_rex(sz, op[0].reg, &op[1], byte_op);
                    emit_byte(0x0FU); emit_byte(bts[bi].reg_opc);
                    emit_modrm_op((uint8_t)op[0].reg, &op[1], 0);
                    return;
                }
            }
        }
    }

    if (strcmp(mn, "rdtsc") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x31U); return;
    }
    if (strcmp(mn, "rdtscp") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x01U); emit_byte(0xF9U); return;
    }
    /* rdpid: F3 [REX.B] 0F C7 /7.  The destination is a 32-bit GP register
       in 32-bit mode and a 64-bit one in 64-bit mode (GNU as rejects
       %eax there); r8-r15 need REX.B. */
    if (strcmp(mn, "rdpid") == 0 && nop == 1 && op[0].kind == OP_REG &&
        !op[0].is_xmm && !op[0].special) {
        enum reg_sz want = x86_mode() == 64 ? RSZ_64 : RSZ_32;
        if (op[0].reg_sz != want)
            die_linef("rdpid destination must be a %d-bit GP register",
                      want == RSZ_64 ? 64 : 32);
        emit_byte(0xF3U);
        if (x86_mode() == 64)
            emit_rex_if_needed(0, 0, 0, op[0].reg, 0);
        emit_byte(0x0FU); emit_byte(0xC7U);
        emit_modrm_op(7, &op[0], 0);
        return;
    }
    {
        static const struct { const char *n; uint8_t opc; uint8_t ext; } cx[] = {
            {"cmpxchg8b", 0xC7, 1}, {"cmpxchg16b", 0xC7, 1},
            {NULL, 0, 0}
        };
        for (int i = 0; cx[i].n != NULL; i++) {
            if (strcmp(mn, cx[i].n) == 0 && nop == 1 &&
                op[0].kind == OP_MEM) {
                emit_mem_prefixes(&op[0]);
                if (strcmp(mn, "cmpxchg16b") == 0) {
                    if (x86_mode() == 64) emit_rex_if_needed(1, 0, 0,
                        op[0].has_base ? op[0].base_reg : 0, 0);
                } else {
                    if (x86_mode() == 64 && op[0].has_base &&
                        (op[0].base_reg & 8))
                        emit_rex_if_needed(0, 0, 0, op[0].base_reg, 0);
                }
                emit_byte(0x0FU); emit_byte(0xC7U);
                emit_modrm_op(1, &op[0], 0);
                return;
            }
        }
    }
    if ((strncmp(mn, "cmpxchg", 7) == 0 && mn[7] != '8' && mn[7] != '1') ||
        strncmp(mn, "xadd", 4) == 0) {
        int is_cmp = mn[0] == 'c';
        const char *base = is_cmp ? "cmpxchg" : "xadd";
        size_t bl = strlen(base);
        if (strncmp(mn, base, bl) == 0 && nop == 2 &&
            (mn[bl] == '\0' || mn[bl] == 'b' || mn[bl] == 'w' ||
             mn[bl] == 'l' || mn[bl] == 'q')) {
            enum reg_sz sz = infer_sz(mn[bl], &op[0], &op[1]);
            int byte_op = (sz == RSZ_8);
            if (op[0].kind == OP_REG) {
                emit_prefix_and_rex(sz, op[0].reg, &op[1], byte_op);
                emit_byte(0x0FU);
                emit_byte(is_cmp ? (byte_op ? 0xB0U : 0xB1U)
                                 : (byte_op ? 0xC0U : 0xC1U));
                emit_modrm_op((uint8_t)op[0].reg, &op[1], 0);
                return;
            }
        }
    }
    if ((strncmp(mn, "lsl", 3) == 0 || strncmp(mn, "lar", 3) == 0) &&
        nop == 2 && op[1].kind == OP_REG) {
        size_t bl = 3;
        if (mn[bl] == '\0' || mn[bl] == 'w' || mn[bl] == 'l' || mn[bl] == 'q') {
            enum reg_sz sz = infer_sz(mn[bl], &op[1], NULL);
            emit_prefix_and_rex(sz, op[1].reg, &op[0], 0);
            emit_byte(0x0FU);
            emit_byte(mn[1] == 's' ? 0x03U : 0x02U);
            emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
            return;
        }
    }

    /* xchg */
    if (strncmp(mn, "xchg", 4) == 0 && nop == 2) {
        enum reg_sz sz = infer_sz(mn[4], &op[0], &op[1]);
        int byte_op = sz == RSZ_8;
        if (op[0].kind == OP_REG) {
            emit_prefix_and_rex(sz, op[0].reg, &op[1], byte_op);
            emit_byte(byte_op ? 0x86U : 0x87U);
            emit_modrm_op((uint8_t)op[0].reg, &op[1], 0);
            return;
        }
        if (op[1].kind == OP_REG) {
            emit_prefix_and_rex(sz, op[1].reg, &op[0], byte_op);
            emit_byte(byte_op ? 0x86U : 0x87U);
            emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
            return;
        }
    }

    /* descriptor loads: lgdt/lidt/ltr (+ sgdt/sidt) */
    {
        uint8_t ext = 0;
        int is_grp = 1;
        char base_mn[16];
        strncpy(base_mn, mn, sizeof(base_mn) - 1U);
        base_mn[sizeof(base_mn) - 1U] = '\0';
        {
            size_t bl = strlen(base_mn);
            if (bl > 2U && (base_mn[bl - 1U] == 'b' || base_mn[bl - 1U] == 'w' ||
                            base_mn[bl - 1U] == 'l' || base_mn[bl - 1U] == 'q')) {
                base_mn[bl - 1U] = '\0';
            }
        }
        if (strcmp(mn, "smsw") == 0) ext = 4;
        else if (strcmp(base_mn, "sgdt") == 0) ext = 0;
        else if (strcmp(base_mn, "sidt") == 0) ext = 1;
        else if (strcmp(base_mn, "lgdt") == 0) ext = 2;
        else if (strcmp(base_mn, "lidt") == 0) ext = 3;
        else if (strcmp(base_mn, "invlpg") == 0) ext = 7;
        else is_grp = 0;
        if (is_grp && nop == 1) {
            emit_prefix_and_rex(RSZ_32, 0, &op[0], 0);
            emit_byte(0x0FU);
            emit_byte(0x01U);
            emit_modrm_op(ext, &op[0], 0);
            return;
        }
        /* group 6 (0F 00): ltr=/3, str=/1, sldt=/0, lldt=/2 */
        {
            uint8_t ext6 = 0;
            int is6 = 1;
            if (strcmp(mn, "lmsw") == 0) ext6 = 6;
            else if (strcmp(mn, "verw") == 0) ext6 = 5;
            else if (strcmp(base_mn, "sldt") == 0) ext6 = 0;
            else if (strcmp(base_mn, "str") == 0) ext6 = 1;
            else if (strcmp(base_mn, "lldt") == 0) ext6 = 2;
            else if (strcmp(base_mn, "ltr") == 0) ext6 = 3;
            else is6 = 0;
            if (is6 && nop == 1) {
                emit_prefix_and_rex(RSZ_32, 0, &op[0], 0);
                emit_byte(0x0FU);
                emit_byte(0x00U);
                emit_modrm_op(ext6, &op[0], 0);
                return;
            }
        }
    }

    /* far jump */
    if (strcmp(mn, "sysretq") == 0 && nop == 0) {
        emit_byte(0x48U); emit_byte(0x0FU); emit_byte(0x07U); return;
    }
    if (strcmp(mn, "sysretl") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x07U); return;
    }
    if (strcmp(mn, "wbinvd") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x09U); return;
    }
    if (strcmp(mn, "invd") == 0 && nop == 0) {
        emit_byte(0x0FU); emit_byte(0x08U); return;
    }
    if (strcmp(mn, "syscallq") == 0 && nop == 0) {
        emit_byte(0x48U); emit_byte(0x0FU); emit_byte(0x05U); return;
    }
    if (((strcmp(mn, "loop") == 0 || strcmp(mn, "loope") == 0 ||
          strcmp(mn, "loopne") == 0 || strcmp(mn, "jecxz") == 0 ||
          strcmp(mn, "jrcxz") == 0)) && nop == 1) {
        uint8_t opcode = strcmp(mn, "loop") == 0 ? 0xE2U :
                         strcmp(mn, "loope") == 0 ? 0xE1U :
                         strcmp(mn, "loopne") == 0 ? 0xE0U : 0xE3U;
        /* jecxz counts with cx, so 64-bit code needs the 0x67
           address-size override; jrcxz counts with rcx (no prefix). */
        if (strcmp(mn, "jecxz") == 0 && x86_mode() == 64) emit_byte(0x67U);
        emit_byte(opcode);
        if (cur_pass == 2) {
            int tsec = 0;
            uint64_t toff = 0;
            int64_t rel;
            if (op[0].expr.is_local_ref != 0 &&
                resolve_local_ref(&op[0].expr, &tsec, &toff)) {
                if (tsec != cur_sec)
                    die_line("loop target not in same section");
                rel = (int64_t)toff - (int64_t)(secs[cur_sec].len + 1U);
            } else if (op[0].expr.has_sym) {
                int sidx = -1;
                for (size_t si = 0; si < nsym; si++) {
                    if (strcmp(syms[si].name, op[0].expr.sym) == 0) {
                        sidx = (int)si;
                        break;
                    }
                }
                if (sidx < 0 || syms[sidx].sec != cur_sec) {
                    die_line("loop target not in same section");
                }
                rel = (int64_t)syms[sidx].val + op[0].expr.num -
                      (int64_t)(secs[cur_sec].len + 1U);
            } else {
                rel = op[0].expr.num;
            }
            if (rel < -128 || rel > 127)
                die_linef("%s target out of range for a rel8 branch", mn);
            emit_byte((uint8_t)(int8_t)rel);
        } else {
            emit_byte(0);
        }
        return;
    }
    if ((strcmp(mn, "lcall") == 0 || strcmp(mn, "lcalll") == 0 ||
         strcmp(mn, "lcallw") == 0) && (nop == 2 ||
         (nop == 1 && op[0].indirect))) {
        if (op[0].indirect) {
            int m = x86_mode();
            enum reg_sz psz = strcmp(mn, "lcallw") == 0 ? RSZ_16 :
                              (strcmp(mn, "lcalll") == 0 ? RSZ_32 :
                               (m == 16 ? RSZ_16 : RSZ_32));
            emit_mem_prefixes(&op[0]);
            emit_opsize_prefix(psz);
            if (m == 64 && op[0].has_base && (op[0].base_reg & 8))
                emit_rex_if_needed(0, 0, op[0].has_index ? op[0].index_reg : 0,
                                   op[0].base_reg, 0);
            else if (m == 64 && op[0].has_index && (op[0].index_reg & 8))
                emit_rex_if_needed(0, 0, op[0].index_reg, 0, 0);
            emit_byte(0xFFU);
            emit_modrm_op(3, &op[0], 0);
            return;
        }
        if (op[0].kind == OP_IMM && op[1].kind == OP_IMM) {
            int is_w = strcmp(mn, "lcallw") == 0;
            int osz = is_w ? 16 : (x86_mode() == 16 ? 16 : 32);
            if (osz == 16) emit_opsize_prefix(RSZ_16);
            emit_byte(0x9AU);
            int width = (osz == 16) ? 2 : 4;
            uint32_t abs_t = (width == 2) ? (opt_64 ? R_X86_64_16 : R_386_16)
                                          : (opt_64 ? R_X86_64_32 : R_386_32);
            emit_abs_field(&op[1].expr, width, abs_t, pc_reloc_type_for(width),
                           (int64_t)secs[cur_sec].len);
            emit_le16((uint16_t)op[0].expr.num);
            return;
        }
    }
    if ((strcmp(mn, "ljmp") == 0 || strcmp(mn, "ljmpq") == 0 ||
         strcmp(mn, "ljmpl") == 0 || strcmp(mn, "ljmpw") == 0) && (nop == 2 ||
         (nop == 1 && op[0].indirect))) {
        if (op[0].indirect) {
            int m = x86_mode();
            enum reg_sz psz = strcmp(mn, "ljmpw") == 0 ? RSZ_16 :
                              (strcmp(mn, "ljmpl") == 0 ? RSZ_32 :
                               (m == 16 ? RSZ_16 : RSZ_32));
            emit_mem_prefixes(&op[0]);
            emit_opsize_prefix(psz);
            if (m == 64 && op[0].has_base && (op[0].base_reg & 8))
                emit_rex_if_needed(0, 0, op[0].has_index ? op[0].index_reg : 0,
                                   op[0].base_reg, 0);
            else if (m == 64 && op[0].has_index && (op[0].index_reg & 8))
                emit_rex_if_needed(0, 0, op[0].index_reg, 0, 0);
            emit_byte(0xFFU);
            emit_modrm_op(5, &op[0], 0);
            return;
        }
        if (op[0].kind == OP_IMM && op[1].kind == OP_IMM) {
            int is_w = strcmp(mn, "ljmpw") == 0;
            int is_l = strcmp(mn, "ljmpl") == 0;
            int defsz = (x86_mode() == 16) ? 16 : 32;
            int osz = is_w ? 16 : (is_l ? 32 : defsz);
            emit_opsize_prefix(osz == 16 ? RSZ_16 : RSZ_32);
            emit_byte(0xEAU);
            int width = (osz == 16) ? 2 : 4;
            uint32_t abs_t = (width == 2) ? (opt_64 ? R_X86_64_16 : R_386_16)
                                          : (opt_64 ? R_X86_64_32 : R_386_32);
            emit_abs_field(&op[1].expr, width, abs_t, pc_reloc_type_for(width),
                           (int64_t)secs[cur_sec].len);
            emit_le16((uint16_t)op[0].expr.num);
            return;
        }
    }

    /* push / pop */
    if (strncmp(mn, "push", 4) == 0 && nop == 1) {
        if (op[0].special == 1) {
            emit_seg_prefix(&op[0]);
            emit_byte(0xFFU);
            emit_byte(0x34U);   /* /6 mod=00 reg=6 rm=100 (SIB) */
            emit_byte(0x25U);
            emit_le32((uint32_t)(int32_t)op[0].expr.num);
            return;
        }
        if (op[0].special == 3) {
            static const uint8_t pushseg[6] = { 0x06U, 0x0EU, 0x16U,
                                                0x1EU, 0xA0U, 0xA8U };
            if (op[0].special_num >= 4) emit_byte(0x0FU);
            emit_byte(pushseg[op[0].special_num]);
            return;
        }
        if (op[0].kind == OP_REG) {
            enum reg_sz psz = op[0].reg_sz;
            if (mn[4] == 'w') psz = RSZ_16;
            else if (mn[4] == 'l') psz = RSZ_32;
            else if (mn[4] == 'q') psz = RSZ_64;
            emit_opsize_prefix(psz);
            if (x86_mode() == 64) emit_rex_if_needed(0, 0, 0, op[0].reg, 0);
            emit_byte((uint8_t)(0x50U + (op[0].reg & 7)));
            return;
        }
        if (op[0].kind == OP_IMM) {
            int esz;
            char sfx = mn[4];
            if (sfx == 'w') esz = 16;
            else if (sfx == 'l') esz = 32;
            else if (sfx == 'q') esz = 64;
            else { int m = x86_mode(); esz = m == 16 ? 16 : (m == 64 ? 64 : 32); }
            enum reg_sz psz = esz == 16 ? RSZ_16 : (esz == 32 ? RSZ_32 : RSZ_64);
            simm32_check("push", psz, &op[0].expr);
            emit_opsize_prefix(psz);
            if (!op[0].expr.has_sym && !op[0].expr.has_sym2 &&
                !op[0].expr.is_local_ref && !op[0].expr.is_local_ref2 &&
                op[0].expr.num >= -128 && op[0].expr.num <= 127) {
                emit_byte(0x6AU);
                emit_byte((uint8_t)(int8_t)op[0].expr.num);
            } else if (esz == 16) {
                emit_byte(0x68U);
                emit_abs_field(&op[0].expr, 2,
                               opt_64 ? R_X86_64_16 : R_386_16,
                               pc_reloc_type_for(2),
                               (int64_t)secs[cur_sec].len);
            } else {
                emit_byte(0x68U);
                emit_abs_field(&op[0].expr, 4,
                               opt_64 ? R_X86_64_32S : R_386_32,
                               pc_reloc_type_for(4),
                               (int64_t)secs[cur_sec].len);
            }
            return;
        }
        if (op[0].kind == OP_MEM) {
            emit_prefix_and_rex(RSZ_32, 0, &op[0], 0);
            emit_byte(0xFFU);
            emit_modrm_op(6, &op[0], 0);
            return;
        }
    }
    if (strncmp(mn, "pop", 3) == 0 && nop == 1) {
        if (op[0].special == 1) {
            emit_seg_prefix(&op[0]);
            emit_byte(0x8FU);
            emit_byte(0x04U);   /* /0 mod=00 reg=0 rm=100 (SIB) */
            emit_byte(0x25U);
            emit_le32((uint32_t)(int32_t)op[0].expr.num);
            return;
        }
        if (op[0].special == 3) {
            static const uint8_t popseg[6] = { 0x07U, 0x0FU, 0x17U,
                                               0x1FU, 0xA1U, 0xA9U };
            if (op[0].special_num >= 4) emit_byte(0x0FU);
            emit_byte(popseg[op[0].special_num]);
            return;
        }
        if (op[0].kind == OP_REG) {
            enum reg_sz psz = op[0].reg_sz;
            if (mn[3] == 'w') psz = RSZ_16;
            else if (mn[3] == 'l') psz = RSZ_32;
            else if (mn[3] == 'q') psz = RSZ_64;
            emit_opsize_prefix(psz);
            if (x86_mode() == 64) emit_rex_if_needed(0, 0, 0, op[0].reg, 0);
            emit_byte((uint8_t)(0x58U + (op[0].reg & 7)));
            return;
        }
        if (op[0].kind == OP_MEM) {
            emit_prefix_and_rex(RSZ_32, 0, &op[0], 0);
            emit_byte(0x8FU);
            emit_modrm_op(0, &op[0], 0);
            return;
        }
    }

    /* call / jmp / jcc */
    if ((strcmp(mn, "call") == 0 || strcmp(mn, "callq") == 0 ||
         strcmp(mn, "calll") == 0) && nop == 1) {
        if (op[0].indirect) {
            emit_prefix_and_rex(RSZ_32, 0, &op[0], 0);
            emit_byte(0xFFU);
            emit_modrm_op(2, &op[0], 0);
        } else {
            char sfx = (mn[4] == 'w' || mn[4] == 'l' || mn[4] == 'q') ? mn[4] : '\0';
            int m = x86_mode();
            int esz = sfx == 'w' ? 16 : sfx == 'l' ? 32 : sfx == 'q' ? 64 :
                      (m == 16 ? (code16gcc_mode ? 32 : 16) :
                       (m == 64 ? 64 : 32));
            emit_opsize_prefix(esz == 16 ? RSZ_16 :
                               esz == 32 ? RSZ_32 : RSZ_64);
            if (esz == 16) {
                emit_byte(0xE8U);
                emit_rel16_call_target(&op[0]);
            } else {
                emit_byte(0xE8U);
                emit_rel32_call_target(&op[0]);
            }
        }
        return;
    }
    if ((strcmp(mn, "jmp") == 0 || strcmp(mn, "jmpq") == 0 ||
         strcmp(mn, "jmpl") == 0) && nop == 1) {
        if (op[0].indirect) {
            emit_prefix_and_rex(RSZ_32, 0, &op[0], 0);
            emit_byte(0xFFU);
            emit_modrm_op(4, &op[0], 0);
        } else {
            int sdisp = 0;
            if ((strcmp(mn, "jmp") == 0 || strcmp(mn, "jmpq") == 0) &&
                try_short_branch(&op[0].expr, &sdisp, 3)) {
                emit_byte(0xEBU);
                emit_byte((uint8_t)(int8_t)sdisp);
                return;
            }
            char sfx = (mn[3] == 'w' || mn[3] == 'l' || mn[3] == 'q') ? mn[3] : '\0';
            int m = x86_mode();
            int esz = sfx == 'w' ? 16 : sfx == 'l' ? 32 : sfx == 'q' ? 64 :
                      (m == 16 ? 16 : (m == 64 ? 64 : 32));
            if (sfx != '\0') emit_opsize_prefix(esz == 16 ? RSZ_16 :
                                                esz == 32 ? RSZ_32 : RSZ_64);
            if (esz == 16) {
                emit_byte(0xE9U);
                emit_rel16_target(&op[0]);
            } else {
                emit_byte(0xE9U);
                emit_rel32_target(&op[0]);
            }
        }
        return;
    }
    int jc = jcc_code(mn);
    if (jc >= 0 && nop == 1) {
        int sdisp = 0;
        if (try_short_branch(&op[0].expr, &sdisp, 4)) {
            emit_byte((uint8_t)(0x70 + (jc & 0x0F)));
            emit_byte((uint8_t)(int8_t)sdisp);
            return;
        }
        emit_byte(0x0FU);
        emit_byte((uint8_t)jc);
        if (x86_mode() == 16) emit_rel16_target(&op[0]);
        else emit_rel32_target(&op[0]);
        return;
    }
    int sc = setcc_code(mn);
    if (sc >= 0 && nop == 1) {
        emit_prefix_and_rex(RSZ_8, 0, &op[0], 1);
        emit_byte(0x0FU);
        emit_byte((uint8_t)sc);
        emit_modrm_op(0, &op[0], 0);
        return;
    }
    {
        char csuf = '\0';
        int cc = cmovcc_code(mn, &csuf);
        if (cc >= 0 && nop == 2 && op[1].kind == OP_REG && !op[1].is_xmm) {
            enum reg_sz sz = infer_sz(csuf, &op[1], NULL);
            if (sz == RSZ_8) die_line("cmov with byte operands is not encodable");
            if (sz == RSZ_64) sz = RSZ_64;
            else if (sz != RSZ_16 && sz != RSZ_32) sz = RSZ_32;
            emit_prefix_and_rex(sz, op[1].reg, &op[0], 0);
            emit_byte(0x0FU);
            emit_byte((uint8_t)(0x40U + cc));
            emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
            return;
        }
    }

    /* mov / movzb* / movzw* / movsb* / movsw* / movslq / lea */
    if (strncmp(mn, "movzb", 5) == 0 && nop == 2 && op[1].kind == OP_REG) {
        enum reg_sz dsz = infer_sz(mn[5], &op[1], NULL);
        emit_movx_prefix(dsz, op[1].reg, &op[0]);
        emit_byte(0x0FU);
        emit_byte(0xB6U);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return;
    }
    if (strncmp(mn, "movzw", 5) == 0 && nop == 2 && op[1].kind == OP_REG) {
        enum reg_sz dsz = infer_sz(mn[5], &op[1], NULL);
        emit_movx_prefix(dsz, op[1].reg, &op[0]);
        emit_byte(0x0FU);
        emit_byte(0xB7U);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return;
    }
    if (strncmp(mn, "movsb", 5) == 0 && nop == 2 && op[1].kind == OP_REG) {
        enum reg_sz dsz = infer_sz(mn[5], &op[1], NULL);
        emit_movx_prefix(dsz, op[1].reg, &op[0]);
        emit_byte(0x0FU);
        emit_byte(0xBEU);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return;
    }
    if (strncmp(mn, "movsw", 5) == 0 && nop == 2 && op[1].kind == OP_REG) {
        enum reg_sz dsz = infer_sz(mn[5], &op[1], NULL);
        emit_movx_prefix(dsz, op[1].reg, &op[0]);
        emit_byte(0x0FU);
        emit_byte(0xBFU);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return;
    }
    if (strcmp(mn, "movslq") == 0 && nop == 2 && op[1].kind == OP_REG) {
        emit_prefix_and_rex(RSZ_64, op[1].reg, &op[0], 0);
        emit_byte(0x63U);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return;
    }
    if ((strcmp(mn, "movabsq") == 0 || strcmp(mn, "movabs") == 0) && nop == 2 && op[1].kind == OP_REG) {
        emit_rex_if_needed(1, op[1].reg, 0, 0, 0);
        emit_byte((uint8_t)(0xB8U + (op[1].reg & 7)));
        if (op[0].kind == OP_IMM && op[0].expr.has_sym) {
            int64_t dv = 0;
            if (op[0].expr.has_sym2 && cur_pass == 2 &&
                expr_try_resolve_diff(&op[0].expr, &dv)) {
                emit_le64((uint64_t)dv);
            } else {
                int sidx = find_or_add_sym(op[0].expr.sym);
                add_reloc(sidx, R_X86_64_64, op[0].expr.num);
                emit_le64(0);
            }
        } else if (op[0].kind == OP_IMM) {
            emit_le64((uint64_t)op[0].expr.num);
        } else {
            die_line("bad movabsq");
        }
        return;
    }
    if ((strcmp(mn, "mov") == 0 || strcmp(mn, "movb") == 0 ||
         strcmp(mn, "movw") == 0 || strcmp(mn, "movl") == 0 ||
         strcmp(mn, "movq") == 0) && nop == 2) {
        enum reg_sz sz = infer_sz(mn[3], &op[0], &op[1]);
        encode_mov(sz, &op[0], &op[1]);
        return;
    }
    if (strncmp(mn, "lea", 3) == 0 && nop == 2 && op[1].kind == OP_REG) {
        enum reg_sz sz = infer_sz(mn[3], &op[1], NULL);
        emit_prefix_and_rex(sz, op[1].reg, &op[0], 0);
        emit_byte(0x8DU);
        emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
        return;
    }

    /* Binary ALU: add, or, adc, sbb, and, sub, xor, cmp */
    struct { const char *n; uint8_t base; uint8_t ext; } alus[] = {
        {"add",0x00,0},{"or",0x08,1},{"adc",0x10,2},{"sbb",0x18,3},
        {"and",0x20,4},{"sub",0x28,5},{"xor",0x30,6},{"cmp",0x38,7},
        {NULL,0,0}
    };
    for (int i = 0; alus[i].n != NULL; i++) {
        size_t nl = strlen(alus[i].n);
        if (strncmp(mn, alus[i].n, nl) == 0 &&
            (mn[nl] == '\0' || mn[nl] == 'b' || mn[nl] == 'w' ||
             mn[nl] == 'l' || mn[nl] == 'q') && nop == 2) {
            enum reg_sz sz = infer_sz(mn[nl], &op[0], &op[1]);
            encode_alu(alus[i].base, alus[i].ext, sz, &op[0], &op[1]);
            return;
        }
    }

    /* test */
    if (strncmp(mn, "test", 4) == 0 && nop == 2) {
        enum reg_sz sz = infer_sz(mn[4], &op[0], &op[1]);
        int byte_op = (sz == RSZ_8);
        if (op[0].kind == OP_REG) {
            emit_prefix_and_rex(sz, op[0].reg, &op[1], byte_op);
            emit_byte(byte_op ? 0x84U : 0x85U);
            emit_modrm_op((uint8_t)op[0].reg, &op[1], 0);
            return;
        }
        if (op[0].kind == OP_MEM && op[1].kind == OP_REG) {
            emit_prefix_and_rex(sz, op[1].reg, &op[0], byte_op);
            emit_byte(byte_op ? 0x84U : 0x85U);
            emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
            return;
        }
        if (op[0].kind == OP_IMM) {
            int imm_sz = byte_op ? 1 : (sz == RSZ_16 ? 2 : 4);
            simm32_check("test", sz, &op[0].expr);
            emit_prefix_and_rex(sz, 0, &op[1], byte_op);
            if (op[1].kind == OP_REG && !op[1].is_xmm && !op[1].special &&
                op[1].reg == 0) {
                emit_byte(byte_op ? 0xA8U : 0xA9U);
            } else {
                emit_byte(byte_op ? 0xF6U : 0xF7U);
                emit_modrm_op(0, &op[1], imm_sz);
            }
            emit_abs_field(&op[0].expr, imm_sz,
                           opt_64 ? (imm_sz == 1 ? R_X86_64_8 :
                                     imm_sz == 2 ? R_X86_64_16 : R_X86_64_32S)
                                  : (imm_sz == 1 ? R_386_8 : imm_sz == 2 ? R_386_16 : R_386_32),
                           pc_reloc_type_for(imm_sz), (int64_t)secs[cur_sec].len);
            return;
        }
    }

    /* imul */
    if (strncmp(mn, "imul", 4) == 0) {
        enum reg_sz sz = infer_sz(mn[4], &op[nop - 1], NULL);
        if (nop == 2 && op[1].kind == OP_REG) {
            if (op[0].kind == OP_IMM) {
                /* imul $imm, %reg: 0x69 imm32 / 0x6B imm8. */
                int64_t iv = op[0].expr.num;
                simm32_check("imul", sz, &op[0].expr);
                if (sz == RSZ_16) iv = (int64_t)(int16_t)(uint16_t)iv;
                else if (sz == RSZ_32) iv = (int64_t)(int32_t)(uint32_t)iv;
                emit_prefix_and_rex(sz, op[1].reg, &op[1], 0);
                if (sz == RSZ_8 || (iv >= -128 && iv <= 127)) {
                    emit_byte(0x6BU);
                    emit_modrm_op((uint8_t)op[1].reg, &op[1], 1);
                    emit_byte((uint8_t)(int8_t)iv);
                } else {
                    emit_byte(0x69U);
                    emit_modrm_op((uint8_t)op[1].reg, &op[1], 4);
                    emit_le32((uint32_t)(int32_t)iv);
                }
                return;
            }
            emit_prefix_and_rex(sz, op[1].reg, &op[0], 0);
            emit_byte(0x0FU);
            emit_byte(0xAFU);
            emit_modrm_op((uint8_t)op[1].reg, &op[0], 0);
            return;
        }
        if (nop == 3 && op[0].kind == OP_IMM && op[2].kind == OP_REG) {
            int64_t iv = op[0].expr.num;
            simm32_check("imul", sz, &op[0].expr);
            if (sz == RSZ_16) iv = (int64_t)(int16_t)(uint16_t)iv;
            else if (sz == RSZ_32) iv = (int64_t)(int32_t)(uint32_t)iv;
            emit_prefix_and_rex(sz, op[2].reg, &op[1], 0);
            if (iv >= -128 && iv <= 127 && sz != RSZ_8) {
                emit_byte(0x6BU);
                emit_modrm_op((uint8_t)op[2].reg, &op[1], 1);
                emit_byte((uint8_t)(int8_t)iv);
            } else {
                emit_byte(0x69U);
                emit_modrm_op((uint8_t)op[2].reg, &op[1], 4);
                emit_le32((uint32_t)(int32_t)iv);
            }
            return;
        }
        if (nop == 1) {
            emit_prefix_and_rex(sz, 0, &op[0], 0);
            emit_byte(0xF7U);
            emit_modrm_op(5, &op[0], 0);
            return;
        }
    }

    /* Unary: neg, not, mul, div, idiv, inc, dec */
    struct { const char *n; uint8_t opc; uint8_t ext; } unaries[] = {
        {"not",0xF6,2},{"neg",0xF6,3},{"mul",0xF6,4},{"div",0xF6,6},
        {"idiv",0xF6,7},{"inc",0xFE,0},{"dec",0xFE,1},{NULL,0,0}
    };
    for (int i = 0; unaries[i].n != NULL; i++) {
        size_t nl = strlen(unaries[i].n);
        if (strncmp(mn, unaries[i].n, nl) == 0 &&
            (mn[nl] == '\0' || mn[nl] == 'b' || mn[nl] == 'w' ||
             mn[nl] == 'l' || mn[nl] == 'q') && nop == 1) {
            enum reg_sz sz = infer_sz(mn[nl], &op[0], NULL);
            int byte_op = (sz == RSZ_8);
            if ((strcmp(unaries[i].n, "inc") == 0 ||
                 strcmp(unaries[i].n, "dec") == 0) &&
                op[0].kind == OP_REG && !op[0].is_xmm && !op[0].special &&
                x86_mode() != 64) {
                emit_opsize_prefix(sz);
                emit_byte((uint8_t)((unaries[i].ext ? 0x48U : 0x40U) +
                                    (op[0].reg & 7)));
                return;
            }
            emit_prefix_and_rex(sz, 0, &op[0], byte_op);
            emit_byte((uint8_t)(unaries[i].opc + (byte_op ? 0U : 1U)));
            emit_modrm_op(unaries[i].ext, &op[0], 0);
            return;
        }
    }

    if (strcmp(mn, "bswap") == 0 && nop == 1 && op[0].kind == OP_REG &&
        !op[0].is_xmm && !op[0].special) {
        /* 0F C8+rd: byte swap a 32- or 64-bit GP register. */
        if (op[0].reg_sz != RSZ_32 && op[0].reg_sz != RSZ_64)
            die_line("bswap needs a 32- or 64-bit register");
        if (x86_mode() == 64)
            emit_rex_if_needed(op[0].reg_sz == RSZ_64, 0, 0, op[0].reg, 0);
        emit_byte(0x0FU);
        emit_byte((uint8_t)(0xC8U + (op[0].reg & 7)));
        return;
    }

    /* Double-precision shifts: shld/shrd src, dst [,cl|$imm] */
    if ((strncmp(mn, "shld", 4) == 0 || strncmp(mn, "shrd", 4) == 0) &&
        nop == 3) {
        int is_left = mn[2] == 'l';
        enum reg_sz sz = infer_sz(mn[4], &op[1], NULL);
        int byte_op = sz == RSZ_8;
        if (op[0].kind == OP_IMM) {
            imm8_check(mn, &op[0]);
            emit_prefix_and_rex(sz, op[1].reg, &op[2], byte_op);
            emit_byte(0x0FU);
            emit_byte(is_left ? 0xA4U : 0xACU);
            emit_modrm_op((uint8_t)op[1].reg, &op[2], 1);
            emit_byte((uint8_t)op[0].expr.num);
            return;
        }
        emit_prefix_and_rex(sz, op[0].reg, &op[1], byte_op);
        emit_byte(0x0FU);
        emit_byte(is_left ? 0xA5U : 0xADU);
        emit_modrm_op((uint8_t)op[0].reg, &op[1], 0);
        return;
    }

    /* Shifts: shl/sal, shr, sar */
    struct { const char *n; uint8_t ext; } shifts[] = {
        {"shl",4},{"sal",4},{"shr",5},{"sar",7},{"rol",0},{"ror",1},
        {"rcl",2},{"rcr",3},{NULL,0}
    };
    for (int i = 0; shifts[i].n != NULL; i++) {
        size_t nl = strlen(shifts[i].n);
        if (strncmp(mn, shifts[i].n, nl) == 0 &&
            (mn[nl] == '\0' || mn[nl] == 'b' || mn[nl] == 'w' ||
             mn[nl] == 'l' || mn[nl] == 'q')) {
            enum reg_sz sz = infer_sz(mn[nl], (nop == 2) ? &op[1] : &op[0], NULL);
            int byte_op = (sz == RSZ_8);
            if (nop == 1) {
                emit_prefix_and_rex(sz, 0, &op[0], byte_op);
                emit_byte(byte_op ? 0xD0U : 0xD1U);
                emit_modrm_op(shifts[i].ext, &op[0], 0);
                return;
            }
            if (nop == 2 && op[0].kind == OP_REG && op[0].reg == 1 && op[0].reg_sz == RSZ_8) {
                emit_prefix_and_rex(sz, 0, &op[1], byte_op);
                emit_byte(byte_op ? 0xD2U : 0xD3U);
                emit_modrm_op(shifts[i].ext, &op[1], 0);
                return;
            }
            if (nop == 2 && op[0].kind == OP_IMM) {
                imm8_check(mn, &op[0]);
                emit_prefix_and_rex(sz, 0, &op[1], byte_op);
                if (op[0].expr.num == 1) {
                    emit_byte(byte_op ? 0xD0U : 0xD1U);
                    emit_modrm_op(shifts[i].ext, &op[1], 0);
                } else {
                    emit_byte(byte_op ? 0xC0U : 0xC1U);
                    emit_modrm_op(shifts[i].ext, &op[1], 1);
                    emit_byte((uint8_t)op[0].expr.num);
                }
                return;
            }
        }
    }

    /* FPU/SSE state save/restore (kfpu) and x87 memory load/store:
     * fxsave/fxrstor 0F AE /0,/1; fnsave DD /6; frstor DD /4;
     * fldl DD /0, fstpl DD /3 (m64real); fildl DB /0, fistpl DB /3
     * (int32); fildq DF /5, fistpq DF /7 (int64); fninit DB E3.
     * Memory operand only (the register forms are different opcodes,
     * e.g. fstpl %st(i) is DD D8+i, not DD /3 mod=3).  REX.B/X is
     * emitted for r8..r15 base/index in 64-bit mode (REX.R unused:
     * the REG field is an opcode extension), matching GAS
     * (`fldl (%r8)` = 41 DD 00); emit_modrm_op alone drops those bits. */
    {
        struct { const char *n; int fx; uint8_t opc; uint8_t ext; } fpus[] = {
            {"fxsave",1,0xAE,0},{"fxrstor",1,0xAE,1},
            {"fnsave",0,0xDD,6},{"frstor",0,0xDD,4},
            {"fldl",0,0xDD,0},{"fstpl",0,0xDD,3},
            {"fildl",0,0xDB,0},{"fistpl",0,0xDB,3},
            {"fildq",0,0xDF,5},{"fistpq",0,0xDF,7},
            {NULL,0,0,0}
        };
        for (int i = 0; fpus[i].n != NULL; i++) {
            if (strcmp(mn, fpus[i].n) == 0 && nop == 1) {
                int rex_x = (op[0].kind == OP_MEM && op[0].has_index) ? op[0].index_reg : 0;
                int rex_b = (op[0].kind == OP_MEM && op[0].has_base && !op[0].is_rip) ? op[0].base_reg : 0;
                if (op[0].kind != OP_MEM)
                    die_line("x87/FPU instruction requires a memory operand");
                emit_rex_if_needed(0, 0, rex_x, rex_b, 0);
                if (fpus[i].fx) { emit_byte(0x0FU); emit_byte(fpus[i].opc); }
                else emit_byte(fpus[i].opc);
                emit_modrm_op(fpus[i].ext, &op[0], 0);
                return;
            }
        }
        if (strcmp(mn, "fninit") == 0 && nop == 0) {
            emit_byte(0xDBU); emit_byte(0xE3U); return;
        }
    }

    fprintf(stderr, "as:%d: unknown instruction '%s %s'\n", cur_line, mn_raw, rest);
    exit(1);
}

static void process_source(char *src)
{
    /* Strip C-style block comments outside string/char literals. */
    {
        int in_dq = 0, in_sq = 0;
        for (char *p = src; *p != '\0'; p++) {
            if (in_dq) {
                if (*p == '\\' && p[1] != '\0') p++;
                else if (*p == '"') in_dq = 0;
                continue;
            }
            if (in_sq) {
                if (*p == '\\' && p[1] != '\0') p++;
                else if (*p == '\'') in_sq = 0;
                continue;
            }
            if (*p == '"') { in_dq = 1; continue; }
            if (*p == '\'') { in_sq = 1; continue; }
            if (p[0] == '/' && p[1] == '*') {
                p[0] = ' ';
                p[1] = ' ';
                p += 2;
                while (*p != '\0' && !(p[0] == '*' && p[1] == '/')) {
                    if (*p != '\n') *p = ' ';
                    p++;
                }
                if (*p == '*' && p[1] == '/') {
                    p[0] = ' ';
                    p[1] = ' ';
                }
                if (*p == '\0') break;
            }
        }
    }

    cur_line = 0;
    char *line = src;
    while (line != NULL && *line != '\0') {
        cur_line++;
        char *nl = strchr(line, '\n');
        if (nl != NULL) *nl++ = '\0';

        /* QBE data directives can emit very long lines (e.g. musl
         * iconv tables are >13KB), so size the working line buffer
         * dynamically instead of a fixed cap. */
        size_t lbcap = strlen(line) + 1U;
        char *linebuf = (char *)xmalloc(lbcap);
        memcpy(linebuf, line, lbcap);
        strip_comment(linebuf);

        char *p = skip_ws(linebuf);
        while (*p != '\0') {
            /* Quoted label definition: ".Lname":  (QBE quotes labels
               whose names start with '.'). */
            if (*p == '"') {
                char *q = p + 1;
                char lbuf[128];
                size_t li = 0;
                int okq = 1;
                while (*q != '\0' && *q != '"') {
                    char c = *q++;
                    if (c == '\\' && *q != '\0') c = *q++;
                    if (!isalnum((unsigned char)c) && c != '_' && c != '.' && c != '$')
                        okq = 0;
                    if (li + 1U < sizeof(lbuf)) lbuf[li++] = c;
                    else okq = 0;
                }
                if (okq && *q == '"' && li > 0U) {
                    char *after = skip_ws(q + 1);
                    if (*after == ':') {
                        lbuf[li] = '\0';
                        int sidx = find_or_add_sym(lbuf);
                        syms[sidx].sec  = cur_sec;
                        syms[sidx].val  = secs[cur_sec].len;
                        if (opt_riscv) {
                            if (!syms[sidx].type_set) syms[sidx].type = STT_NOTYPE;
                        }
                        p = skip_ws(after + 1);
                        continue;
                    }
                }
            }
            /* Handle label definitions (GNU as permits whitespace before ':'). */
            char *colon = strchr(p, ':');
            if (colon != NULL) {
                int valid_lbl = 1;
                int label_chars = 0;
                for (char *q = p; q < colon; q++) {
                    if (isalnum((unsigned char)*q) || *q == '_' || *q == '.') {
                        label_chars++;
                    } else if (*q != ' ' && *q != '\t') {
                        valid_lbl = 0;
                        break;
                    }
                }
                if (valid_lbl && label_chars > 0 && colon > p) {
                    char *trim_end = colon;
                    while (trim_end > p && (trim_end[-1] == ' ' || trim_end[-1] == '\t')) trim_end--;
                    *trim_end = '\0';
                    *colon = '\0';
                    if (isdigit((unsigned char)p[0])) {
                        if (cur_pass == 1) {
                            if (nllbl == cap_llbl) {
                                cap_llbl = cap_llbl ? cap_llbl * 2U : 64U;
                                llbls = (struct local_lbl *)realloc(
                                    llbls, cap_llbl * sizeof(struct local_lbl));
                                if (llbls == NULL) die_line("out of memory");
                            }
                            llbls[nllbl].num = (int)strtol(p, NULL, 10);
                            llbls[nllbl].sec = cur_sec;
                            llbls[nllbl].off = secs[cur_sec].len;
                            nllbl++;
                        } else if (opt_riscv) {
                            /* Pass-2 layout iteration: record into the
                             * side table (swapped in by main only if the
                             * iteration flipped a branch decision). */
                            if (nllbl2 == cap_llbl2) {
                                cap_llbl2 = cap_llbl2 ? cap_llbl2 * 2U : 64U;
                                llbls2 = (struct local_lbl *)realloc(
                                    llbls2, cap_llbl2 * sizeof(struct local_lbl));
                                if (llbls2 == NULL) die_line("out of memory");
                            }
                            llbls2[nllbl2].num = (int)strtol(p, NULL, 10);
                            llbls2[nllbl2].sec = cur_sec;
                            llbls2[nllbl2].off = secs[cur_sec].len;
                            nllbl2++;
                        } else {
                            /* x86 pass 2: update the pass-1 numeric-label
                               table in place so backward references see the
                               current iteration's offsets. */
                            if (llbl_seq < nllbl) {
                                llbls[llbl_seq].num = (int)strtol(p, NULL, 10);
                                llbls[llbl_seq].sec = cur_sec;
                                llbls[llbl_seq].off = secs[cur_sec].len;
                            }
                            llbl_seq++;
                        }
                    } else {
                        int sidx = find_or_add_sym(p);
                        syms[sidx].sec  = cur_sec;
                        syms[sidx].val  = secs[cur_sec].len;
                        if (opt_riscv) {
                            if (!syms[sidx].type_set) syms[sidx].type = STT_NOTYPE;
                        }
                    }
                    p = skip_ws(colon + 1);
                    continue;
                }
            }

            /* Bare name = expr assignment (GAS .set synonym). */
            {
                char *q = p;
                if (isalpha((unsigned char)*q) || *q == '_' || *q == '.') {
                    char *ns = q;
                    while (isalnum((unsigned char)*q) || *q == '_' || *q == '.') q++;
                    char *ne = q;
                    while (*q == ' ' || *q == '\t') q++;
                    if (*q == '=' && q[1] != '=') {
                        char nm[128];
                        size_t nl = (size_t)(ne - ns);
                        if (nl >= sizeof(nm)) nl = sizeof(nm) - 1U;
                        memcpy(nm, ns, nl); nm[nl] = '\0';
                        do_set_directive(nm, q + 1);
                        p = q + 1;
                        while (*p != '\0' && *p != ';') p++;
                        if (*p == ';') {
                            /* continue at statement after semicolon */
                            p++;
                        }
                        /* fall through to semicolon handling below by
                           restarting loop if more text remains */
                        if (*p != '\0') {
                            continue;
                        }
                        break;
                    }
                }
            }

            /* Handle semicolon-separated statements */
            char *semi = NULL;
            int in_dq = 0, in_sq = 0;
            for (char *q = p; *q != '\0'; q++) {
                if (*q == '"' && !in_sq) in_dq = !in_dq;
                else if (*q == '\'' && !in_dq) in_sq = !in_sq;
                else if (*q == ';' && !in_dq && !in_sq) {
                    semi = q;
                    *semi = '\0';
                    break;
                }
            }

            char *tok = p;
            while (*p != '\0' && *p != ' ' && *p != '\t') p++;
            if (*p != '\0') *p++ = '\0';
            char *rest = skip_ws(p);

            /* Strip one or more legacy instruction prefixes (rep*, lock,
             * segment overrides) before dispatching the instruction. */
            for (;;) {
                int pfx = -1;
                /* A semicolon-separated prefix ("lock; cmpxchg") still
                 * applies to the following statement, which is handled
                 * on the next loop iteration after we emit the prefix. */
                int has_next = *rest != '\0' || semi != NULL;
                if ((strcmp(tok, "rep") == 0 || strcmp(tok, "repe") == 0 ||
                     strcmp(tok, "repz") == 0) && has_next)
                    pfx = 0xF3;
                else if ((strcmp(tok, "repne") == 0 ||
                          strcmp(tok, "repnz") == 0) && has_next)
                    pfx = 0xF2;
                else if (strcmp(tok, "lock") == 0 && has_next)
                    pfx = 0xF0;
                else if (strcmp(tok, "es") == 0 && has_next) pfx = 0x26;
                else if (strcmp(tok, "cs") == 0 && has_next) pfx = 0x2E;
                else if (strcmp(tok, "ss") == 0 && has_next) pfx = 0x36;
                else if (strcmp(tok, "ds") == 0 && has_next) pfx = 0x3E;
                else if (strcmp(tok, "fs") == 0 && has_next) pfx = 0x64;
                else if (strcmp(tok, "gs") == 0 && has_next) pfx = 0x65;
                if (pfx < 0)
                    break;
                emit_byte((uint8_t)pfx);
                char *sub = rest;
                tok = sub;
                while (*sub != '\0' && *sub != ' ' && *sub != '\t') sub++;
                if (*sub != '\0') *sub++ = '\0';
                rest = skip_ws(sub);
            }
            if (tok[0] == '.') {
                handle_directive(tok, rest);
            } else if (tok[0] != '\0') {
                assemble_insn(tok, rest);
            }

            if (semi != NULL) {
                p = skip_ws(semi + 1);
            } else {
                break;
            }
        }
        free(linebuf);
        line = nl;
    }
}

/* -------------------------------------------------------------------------
 * ELF Relocatable Writer
 * ------------------------------------------------------------------------- */

struct strtab_buf {
    char  *data;
    size_t len;
    size_t cap;
};

static uint32_t strtab_add(struct strtab_buf *st, const char *s)
{
    if (st->len == 0) {
        st->cap = 256U;
        st->data = (char *)xmalloc(st->cap);
        st->data[0] = '\0';
        st->len = 1U;
    }
    size_t sl = strlen(s) + 1U;
    while (st->len + sl > st->cap) {
        st->cap *= 2U;
        st->data = (char *)realloc(st->data, st->cap);
        if (st->data == NULL) die_line("out of memory");
    }
    uint32_t off = (uint32_t)st->len;
    memcpy(st->data + st->len, s, sl);
    st->len += sl;
    return off;
}

static void write_elf_obj(const char *path)
{
    struct strtab_buf shstr = {NULL, 0, 0};
    struct strtab_buf strtab = {NULL, 0, 0};
    (void)strtab_add(&shstr, "");
    (void)strtab_add(&strtab, "");

    int *sec_elf_idx = (int *)xmalloc((size_t)(nsecs ? nsecs : 1) * sizeof(int));
    int nactive = 0;
    for (int i = 0; i < nsecs; i++) {
        if (secs[i].used || i == SEC_TEXT || i == SEC_DATA || i == SEC_BSS) {
            sec_elf_idx[i] = 1 + nactive++;
        } else {
            sec_elf_idx[i] = -1;
        }
    }
    int symtab_idx = 1 + nactive;
    int *rel_sh_idx = (int *)xmalloc((size_t)(nsecs ? nsecs : 1) * sizeof(int));
    int n_rel_secs = 0;
    for (int i = 0; i < nsecs; i++) {
        if (sec_elf_idx[i] >= 0 && secs[i].nreloc > 0) {
            rel_sh_idx[i] = symtab_idx + 3 + n_rel_secs++;
        } else {
            rel_sh_idx[i] = -1;
        }
    }
    int total_sh = symtab_idx + 3 + n_rel_secs;

    for (size_t i = 0; i < nsym; i++) {
        if (syms[i].alias_to >= 0) continue;
        if (syms[i].sec == -1 && syms[i].bind == STB_LOCAL) {
            syms[i].bind = STB_GLOBAL;
        }
    }

    size_t n_elf_syms = 1U + (size_t)nactive;
    for (size_t i = 0; i < nsym; i++)
        if (syms[i].alias_to < 0) n_elf_syms++;
    for (size_t i = 0; i < nsym; i++) syms[i].elf_idx = 0;
    size_t cur_sym_idx = 1U + (size_t)nactive;
    for (size_t i = 0; i < nsym; i++) {
        if (syms[i].alias_to < 0 && syms[i].bind == STB_LOCAL)
            syms[i].elf_idx = (int)cur_sym_idx++;
    }
    uint32_t first_global = (uint32_t)cur_sym_idx;
    for (size_t i = 0; i < nsym; i++) {
        if (syms[i].alias_to < 0 && syms[i].bind != STB_LOCAL)
            syms[i].elf_idx = (int)cur_sym_idx++;
    }

    uint32_t *sh_name_sec = (uint32_t *)xcalloc((size_t)(nsecs ? nsecs : 1), sizeof(uint32_t));
    uint32_t *sh_name_rel = (uint32_t *)xcalloc((size_t)(nsecs ? nsecs : 1), sizeof(uint32_t));
    for (int i = 0; i < nsecs; i++) {
        if (sec_elf_idx[i] < 0) continue;
        sh_name_sec[i] = strtab_add(&shstr, secs[i].name);
        if (rel_sh_idx[i] >= 0) {
            char rname[256];
            snprintf(rname, sizeof(rname), "%s%s", opt_64 ? ".rela" : ".rel", secs[i].name);
            sh_name_rel[i] = strtab_add(&shstr, rname);
        }
    }
    uint32_t sh_name_symtab   = strtab_add(&shstr, ".symtab");
    uint32_t sh_name_strtab   = strtab_add(&shstr, ".strtab");
    uint32_t sh_name_shstrtab = strtab_add(&shstr, ".shstrtab");

    size_t sym_entsz = opt_64 ? sizeof(Elf64_Sym) : sizeof(Elf32_Sym);
    uint8_t *sym_raw = (uint8_t *)xcalloc(n_elf_syms, sym_entsz);
    {
        int ei = 1;
        for (int i = 0; i < nsecs; i++) {
            if (sec_elf_idx[i] < 0) continue;
            if (opt_64) {
                Elf64_Sym *es = (Elf64_Sym *)sym_raw + ei;
                es->st_info = (STB_LOCAL << 4) | STT_SECTION;
                es->st_shndx = (uint16_t)sec_elf_idx[i];
            } else {
                Elf32_Sym *es = (Elf32_Sym *)sym_raw + ei;
                es->st_info = (STB_LOCAL << 4) | STT_SECTION;
                es->st_shndx = (uint16_t)sec_elf_idx[i];
            }
            ei++;
        }
    }
    for (size_t i = 0; i < nsym; i++) {
        const struct sym_ent *sym = &syms[i];
        if (sym->alias_to >= 0) continue;
        uint32_t name_off = strtab_add(&strtab, sym->name);
        uint16_t shndx = SHN_UNDEF;
        if (sym->sec == -2) shndx = SHN_COMMON;
        else if (sym->sec == -3) shndx = SHN_ABS;
        else if (sym->sec >= 0 && sym->sec < nsecs && sec_elf_idx[sym->sec] >= 0)
            shndx = (uint16_t)sec_elf_idx[sym->sec];
        if (opt_64) {
            Elf64_Sym *es = (Elf64_Sym *)sym_raw + sym->elf_idx;
            es->st_name  = name_off;
            es->st_info  = (uint8_t)((sym->bind << 4) | sym->type);
            es->st_shndx = shndx;
            es->st_value = sym->val;
            es->st_size  = sym->size;
        } else {
            Elf32_Sym *es = (Elf32_Sym *)sym_raw + sym->elf_idx;
            es->st_name  = name_off;
            es->st_info  = (uint8_t)((sym->bind << 4) | sym->type);
            es->st_shndx = shndx;
            es->st_value = (uint32_t)sym->val;
            es->st_size  = (uint32_t)sym->size;
        }
    }

    size_t ehdr_sz = opt_64 ? sizeof(Elf64_Ehdr) : sizeof(Elf32_Ehdr);
    size_t shdr_sz = opt_64 ? sizeof(Elf64_Shdr) : sizeof(Elf32_Shdr);
    size_t rel_entsz = opt_64 ? sizeof(Elf64_Rela) : sizeof(Elf32_Rel);

    size_t cur_off = ehdr_sz;
    uint64_t *sec_off = (uint64_t *)xcalloc((size_t)(nsecs ? nsecs : 1), sizeof(uint64_t));
    for (int i = 0; i < nsecs; i++) {
        if (sec_elf_idx[i] < 0) continue;
        cur_off = (cur_off + 7U) & ~(size_t)7U;
        sec_off[i] = cur_off;
        if (secs[i].sh_type != SHT_NOBITS) cur_off += secs[i].len;
    }
    cur_off = (cur_off + 7U) & ~(size_t)7U;
    uint64_t symtab_off = cur_off;
    size_t symtab_sz = n_elf_syms * sym_entsz;
    cur_off += symtab_sz;

    uint64_t strtab_off = cur_off;
    cur_off += strtab.len;

    uint64_t shstr_off = cur_off;
    cur_off += shstr.len;

    uint64_t *rel_off = (uint64_t *)xcalloc((size_t)(nsecs ? nsecs : 1), sizeof(uint64_t));
    for (int i = 0; i < nsecs; i++) {
        if (rel_sh_idx[i] >= 0) {
            cur_off = (cur_off + 7U) & ~(size_t)7U;
            rel_off[i] = cur_off;
            cur_off += secs[i].nreloc * rel_entsz;
        }
    }

    cur_off = (cur_off + 7U) & ~(size_t)7U;
    uint64_t shdr_off = cur_off;
    size_t total_sz = cur_off + (size_t)total_sh * shdr_sz;
    uint8_t *out = (uint8_t *)xcalloc(total_sz, 1U);

    for (int i = 0; i < nsecs; i++) {
        if (sec_elf_idx[i] < 0) continue;
        if (secs[i].sh_type != SHT_NOBITS && secs[i].len > 0 && secs[i].data)
            memcpy(out + sec_off[i], secs[i].data, secs[i].len);
    }
    memcpy(out + symtab_off, sym_raw, symtab_sz);
    memcpy(out + strtab_off, strtab.data, strtab.len);
    memcpy(out + shstr_off, shstr.data, shstr.len);

    for (int i = 0; i < nsecs; i++) {
        if (rel_sh_idx[i] < 0) continue;
        for (size_t r = 0; r < secs[i].nreloc; r++) {
            const struct reloc_ent *re = &secs[i].relocs[r];
            uint32_t sym_i = (uint32_t)syms[re->sym_idx].elf_idx;
            if (opt_64) {
                Elf64_Rela *ra = (Elf64_Rela *)(out + rel_off[i]) + r;
                ra->r_offset = re->offset;
                ra->r_info   = ((uint64_t)sym_i << 32) | re->type;
                ra->r_addend = re->addend;
            } else {
                Elf32_Rel *rl = (Elf32_Rel *)(out + rel_off[i]) + r;
                rl->r_offset = (uint32_t)re->offset;
                rl->r_info   = (sym_i << 8) | (re->type & 0xFFU);
            }
        }
    }

    if (opt_64) {
        Elf64_Ehdr *eh = (Elf64_Ehdr *)out;
        eh->e_ident[0] = ELFMAG0; eh->e_ident[1] = ELFMAG1;
        eh->e_ident[2] = ELFMAG2; eh->e_ident[3] = ELFMAG3;
        eh->e_ident[4] = ELFCLASS64; eh->e_ident[5] = ELFDATA2LSB;
        eh->e_ident[6] = EV_CURRENT;
        eh->e_type     = 1U;
        eh->e_machine  = opt_riscv ? EM_RISCV_ZX : EM_X86_64;
        eh->e_flags    = opt_riscv ? 4U : 0U;
        eh->e_version  = EV_CURRENT;
        eh->e_shoff    = shdr_off;
        eh->e_ehsize   = sizeof(Elf64_Ehdr);
        eh->e_shentsize = sizeof(Elf64_Shdr);
        eh->e_shnum    = (uint16_t)total_sh;
        eh->e_shstrndx = (uint16_t)(symtab_idx + 2);

        Elf64_Shdr *shs = (Elf64_Shdr *)(out + shdr_off);
        for (int i = 0; i < nsecs; i++) {
            if (sec_elf_idx[i] < 0) continue;
            int idx = sec_elf_idx[i];
            shs[idx].sh_name      = sh_name_sec[i];
            shs[idx].sh_type      = secs[i].sh_type;
            shs[idx].sh_flags     = secs[i].sh_flags;
            shs[idx].sh_offset    = sec_off[i];
            shs[idx].sh_size      = secs[i].len;
            shs[idx].sh_addralign = secs[i].sh_align ? secs[i].sh_align : 1U;
            shs[idx].sh_entsize   = secs[i].entsize;
        }
        shs[symtab_idx].sh_name = sh_name_symtab; shs[symtab_idx].sh_type = SHT_SYMTAB;
        shs[symtab_idx].sh_offset = symtab_off; shs[symtab_idx].sh_size = symtab_sz;
        shs[symtab_idx].sh_link = (uint32_t)(symtab_idx + 1); shs[symtab_idx].sh_info = first_global;
        shs[symtab_idx].sh_addralign = 8U; shs[symtab_idx].sh_entsize = sym_entsz;

        shs[symtab_idx + 1].sh_name = sh_name_strtab; shs[symtab_idx + 1].sh_type = SHT_STRTAB;
        shs[symtab_idx + 1].sh_offset = strtab_off; shs[symtab_idx + 1].sh_size = strtab.len;
        shs[symtab_idx + 1].sh_addralign = 1U;

        shs[symtab_idx + 2].sh_name = sh_name_shstrtab; shs[symtab_idx + 2].sh_type = SHT_STRTAB;
        shs[symtab_idx + 2].sh_offset = shstr_off; shs[symtab_idx + 2].sh_size = shstr.len;
        shs[symtab_idx + 2].sh_addralign = 1U;

        for (int i = 0; i < nsecs; i++) {
            if (rel_sh_idx[i] < 0) continue;
            int idx = rel_sh_idx[i];
            shs[idx].sh_name      = sh_name_rel[i];
            shs[idx].sh_type      = SHT_RELA;
            shs[idx].sh_flags     = SHF_INFO_LINK;
            shs[idx].sh_offset    = rel_off[i];
            shs[idx].sh_size      = secs[i].nreloc * rel_entsz;
            shs[idx].sh_link      = (uint32_t)symtab_idx;
            shs[idx].sh_info      = (uint32_t)sec_elf_idx[i];
            shs[idx].sh_addralign = 8U;
            shs[idx].sh_entsize   = rel_entsz;
        }
    } else {
        Elf32_Ehdr *eh = (Elf32_Ehdr *)out;
        eh->e_ident[0] = ELFMAG0; eh->e_ident[1] = ELFMAG1;
        eh->e_ident[2] = ELFMAG2; eh->e_ident[3] = ELFMAG3;
        eh->e_ident[4] = ELFCLASS32; eh->e_ident[5] = ELFDATA2LSB;
        eh->e_ident[6] = EV_CURRENT;
        eh->e_type     = 1U;
        eh->e_machine  = EM_386;
        eh->e_version  = EV_CURRENT;
        eh->e_shoff    = (uint32_t)shdr_off;
        eh->e_ehsize   = sizeof(Elf32_Ehdr);
        eh->e_shentsize = sizeof(Elf32_Shdr);
        eh->e_shnum    = (uint16_t)total_sh;
        eh->e_shstrndx = (uint16_t)(symtab_idx + 2);

        Elf32_Shdr *shs = (Elf32_Shdr *)(out + shdr_off);
        for (int i = 0; i < nsecs; i++) {
            if (sec_elf_idx[i] < 0) continue;
            int idx = sec_elf_idx[i];
            shs[idx].sh_name      = sh_name_sec[i];
            shs[idx].sh_type      = secs[i].sh_type;
            shs[idx].sh_flags     = secs[i].sh_flags;
            shs[idx].sh_offset    = (uint32_t)sec_off[i];
            shs[idx].sh_size      = (uint32_t)secs[i].len;
            shs[idx].sh_addralign = secs[i].sh_align ? secs[i].sh_align : 1U;
            shs[idx].sh_entsize   = (uint32_t)secs[i].entsize;
        }
        shs[symtab_idx].sh_name = sh_name_symtab; shs[symtab_idx].sh_type = SHT_SYMTAB;
        shs[symtab_idx].sh_offset = (uint32_t)symtab_off; shs[symtab_idx].sh_size = (uint32_t)symtab_sz;
        shs[symtab_idx].sh_link = (uint32_t)(symtab_idx + 1); shs[symtab_idx].sh_info = first_global;
        shs[symtab_idx].sh_addralign = 4U; shs[symtab_idx].sh_entsize = (uint32_t)sym_entsz;

        shs[symtab_idx + 1].sh_name = sh_name_strtab; shs[symtab_idx + 1].sh_type = SHT_STRTAB;
        shs[symtab_idx + 1].sh_offset = (uint32_t)strtab_off; shs[symtab_idx + 1].sh_size = (uint32_t)strtab.len;
        shs[symtab_idx + 1].sh_addralign = 1U;

        shs[symtab_idx + 2].sh_name = sh_name_shstrtab; shs[symtab_idx + 2].sh_type = SHT_STRTAB;
        shs[symtab_idx + 2].sh_offset = (uint32_t)shstr_off; shs[symtab_idx + 2].sh_size = (uint32_t)shstr.len;
        shs[symtab_idx + 2].sh_addralign = 1U;

        for (int i = 0; i < nsecs; i++) {
            if (rel_sh_idx[i] < 0) continue;
            int idx = rel_sh_idx[i];
            shs[idx].sh_name      = sh_name_rel[i];
            shs[idx].sh_type      = SHT_REL;
            shs[idx].sh_flags     = SHF_INFO_LINK;
            shs[idx].sh_offset    = (uint32_t)rel_off[i];
            shs[idx].sh_size      = (uint32_t)(secs[i].nreloc * rel_entsz);
            shs[idx].sh_link      = (uint32_t)symtab_idx;
            shs[idx].sh_info      = (uint32_t)sec_elf_idx[i];
            shs[idx].sh_addralign = 4U;
            shs[idx].sh_entsize   = (uint32_t)rel_entsz;
        }
    }

    int ofd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644U);
    if (ofd < 0) {
        fprintf(stderr, "as: cannot create '%s': %s\n", path, strerror(errno));
        exit(1);
    }
    size_t written = 0;
    while (written < total_sz) {
        ssize_t n = write(ofd, out + written, total_sz - written);
        if (n <= 0) {
            fprintf(stderr, "as: write error on '%s'\n", path);
            close(ofd);
            exit(1);
        }
        written += (size_t)n;
    }
    close(ofd);
    free(sec_elf_idx); free(rel_sh_idx); free(sh_name_sec); free(sh_name_rel);
    free(sec_off); free(rel_off); free(sym_raw); free(out);
}

/* ------------------------------------------------------------------ */
/* Light preprocessor: #include, object-like #define, #ifdef/#ifndef/  */
/* #if (defined()/integer), .macro/.endm expansion.  Enough to assemble */
/* the kernel .S sources, whose headers use only those constructs.     */

struct pp_define {
    char *name;
    char *value;
};

#define PP_MAX_PARAMS 32
struct pp_macro {
    char *name;
    char *params[PP_MAX_PARAMS];
    char *defaults[PP_MAX_PARAMS];
    int   required[PP_MAX_PARAMS];
    int   nparams;
    char *body;
};
static unsigned long pp_macro_uid = 0;

static struct pp_define *pp_defs = NULL;
static int               npp_defs = 0, capp_defs = 0;
static struct pp_macro  *pp_macros = NULL;
static int               npp_macros = 0, capp_macros = 0;

struct pp_ctx {
    int   cond_parent[64];
    int   cond_active[64];
    int   cond_seen[64];
    int   cond_else[64];
    int   cond_sp;
    /* GAS .if/.elseif/.else/.endif stack (separate from #if stack;
     * isr.S uses .if inside a .macro body after substitution). */
    int   gcond_parent[64];
    int   gcond_active[64];
    int   gcond_seen[64];
    int   gcond_else[64];
    int   gcond_sp;
    int   macro_depth;         /* >0 while feeding macro-expansion lines */
    int   collecting;          /* inside .macro ... .endm */
    char *collect_name;
    char *collect_params[PP_MAX_PARAMS];
    char *collect_defaults[PP_MAX_PARAMS];
    int   collect_required[PP_MAX_PARAMS];
    int   collect_nparams;
    char *collect_body;
    size_t collect_len, collect_cap;
    int   in_block_comment;
};

static void pp_die(const char *msg)
{
    fprintf(stderr, "as: preprocessor: %s\n", msg);
    exit(1);
}

static void pp_append(char **buf, size_t *len, size_t *cap, const char *s)
{
    size_t sl = strlen(s);
    while (*len + sl + 1U > *cap) {
        *cap = *cap ? *cap * 2U : 1024U;
        *buf = (char *)realloc(*buf, *cap);
        if (*buf == NULL) pp_die("out of memory");
    }
    memcpy(*buf + *len, s, sl);
    *len += sl;
    (*buf)[*len] = '\0';
}

static const char *pp_find_define(const char *name, size_t nl)
{
    for (int i = 0; i < npp_defs; i++) {
        if (strlen(pp_defs[i].name) == nl &&
            strncmp(pp_defs[i].name, name, nl) == 0) {
            return pp_defs[i].value;
        }
    }
    return NULL;
}

static int pp_is_defined(const char *name, size_t nl)
{
    return pp_find_define(name, nl) != NULL;
}

static void pp_set_define(const char *name, size_t nl, const char *value)
{
    for (int i = 0; i < npp_defs; i++) {
        if (strlen(pp_defs[i].name) == nl &&
            strncmp(pp_defs[i].name, name, nl) == 0) {
            free(pp_defs[i].value);
            pp_defs[i].value = xstrdup(value);
            return;
        }
    }
    if (npp_defs >= capp_defs) {
        capp_defs = capp_defs ? capp_defs * 2 : 32;
        pp_defs = (struct pp_define *)realloc(pp_defs,
                            (size_t)capp_defs * sizeof(struct pp_define));
        if (pp_defs == NULL) pp_die("out of memory");
    }
    pp_defs[npp_defs].name = (char *)xmalloc(nl + 1U);
    memcpy(pp_defs[npp_defs].name, name, nl);
    pp_defs[npp_defs].name[nl] = '\0';
    pp_defs[npp_defs].value = xstrdup(value);
    npp_defs++;
}

static void pp_undefine(const char *name, size_t nl)
{
    for (int i = 0; i < npp_defs; i++) {
        if (strlen(pp_defs[i].name) == nl &&
            strncmp(pp_defs[i].name, name, nl) == 0) {
            free(pp_defs[i].name);
            free(pp_defs[i].value);
            memmove(&pp_defs[i], &pp_defs[i + 1],
                    (size_t)(npp_defs - i - 1) * sizeof(struct pp_define));
            npp_defs--;
            return;
        }
    }
}

static int pp_cond_active(struct pp_ctx *ctx)
{
    return ctx->cond_sp == 0 ? 1 : ctx->cond_active[ctx->cond_sp - 1];
}

static int pp_gcond_active(struct pp_ctx *ctx)
{
    return ctx->gcond_sp == 0 ? 1 : ctx->gcond_active[ctx->gcond_sp - 1];
}

static int pp_all_active(struct pp_ctx *ctx)
{
    return pp_cond_active(ctx) && pp_gcond_active(ctx);
}

static int pp_eval_if(const char *expr)
{
    while (*expr == ' ' || *expr == '\t') expr++;
    if (strncmp(expr, "!defined", 8) == 0) {
        const char *p = expr + 8;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '(') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            const char *st = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            return !pp_is_defined(st, (size_t)(p - st));
        }
        return 0;
    }
    if (strncmp(expr, "defined", 7) == 0) {
        const char *p = expr + 7;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '(') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            const char *st = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            return pp_is_defined(st, (size_t)(p - st));
        }
        return 0;
    }
    if (*expr == '!') return !pp_eval_if(expr + 1);
    {
        char *tmp = xstrdup(expr);
        /* expand defines textually, then read a leading integer */
        for (int pass = 0; pass < 4; pass++) {
            int changed = 0;
            char *out = NULL;
            size_t olen = 0, ocap = 0;
            const char *p = tmp;
            while (*p != '\0') {
                if (isalpha((unsigned char)*p) || *p == '_') {
                    const char *st = p;
                    while (isalnum((unsigned char)*p) || *p == '_') p++;
                    const char *v = pp_find_define(st, (size_t)(p - st));
                    if (v != NULL) {
                        pp_append(&out, &olen, &ocap, v);
                        changed = 1;
                    } else {
                        char *w = (char *)xmalloc((size_t)(p - st) + 1U);
                        memcpy(w, st, (size_t)(p - st));
                        w[p - st] = '\0';
                        pp_append(&out, &olen, &ocap, w);
                        free(w);
                    }
                } else {
                    char one[2] = { *p, '\0' };
                    pp_append(&out, &olen, &ocap, one);
                    p++;
                }
            }
            free(tmp);
            tmp = out ? out : xstrdup("");
            if (!changed) break;
        }
        long v = strtol(tmp, NULL, 0);
        free(tmp);
        return v != 0;
    }
}

static char *pp_expand_once(const char *line, int in_comment,
                            int *out_comment, int *changed)
{
    char *out = NULL;
    size_t olen = 0, ocap = 0;
    *changed = 0;
    *out_comment = in_comment;
    const char *p = line;
    while (*p != '\0') {
        if (*out_comment) {
            if (p[0] == '*' && p[1] == '/') {
                pp_append(&out, &olen, &ocap, "*/");
                p += 2;
                *out_comment = 0;
            } else {
                char one[2] = { *p, '\0' };
                pp_append(&out, &olen, &ocap, one);
                p++;
            }
        } else if (p[0] == '/' && p[1] == '*') {
            pp_append(&out, &olen, &ocap, "/*");
            p += 2;
            *out_comment = 1;
        } else if (p[0] == '/' && p[1] == '/') {
            pp_append(&out, &olen, &ocap, p);
            break;
        } else if (*p == '"') {
            /* copy string literal verbatim */
            const char *st = p;
            p++;
            while (*p != '\0' && *p != '"') {
                if (*p == '\\' && p[1] != '\0') p++;
                p++;
            }
            if (*p == '"') p++;
            size_t n = (size_t)(p - st);
            char *seg = (char *)xmalloc(n + 1U);
            memcpy(seg, st, n);
            seg[n] = '\0';
            pp_append(&out, &olen, &ocap, seg);
            free(seg);
        } else if (isalpha((unsigned char)*p) || *p == '_') {
            const char *st = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            const char *v = pp_find_define(st, (size_t)(p - st));
            if (v != NULL) {
                pp_append(&out, &olen, &ocap, v);
                *changed = 1;
            } else {
                char *w = (char *)xmalloc((size_t)(p - st) + 1U);
                memcpy(w, st, (size_t)(p - st));
                w[p - st] = '\0';
                pp_append(&out, &olen, &ocap, w);
                free(w);
            }
        } else {
            char one[2] = { *p, '\0' };
            pp_append(&out, &olen, &ocap, one);
            p++;
        }
    }
    return out ? out : xstrdup("");
}

static char *pp_expand_line_ctx(const char *line, struct pp_ctx *ctx)
{
    char *cur = xstrdup(line);
    int final_comment = ctx->in_block_comment;
    for (int pass = 0; pass < 6; pass++) {
        int changed = 0;
        int out_comment = ctx->in_block_comment;
        char *next = pp_expand_once(cur, ctx->in_block_comment,
                                    &out_comment, &changed);
        final_comment = out_comment;
        free(cur);
        cur = next;
        if (!changed) break;
    }
    ctx->in_block_comment = final_comment;
    return cur;
}



static char *pp_read_file(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 4096U, len = 0;
    char *buf = (char *)xmalloc(cap);
    for (;;) {
        if (len + 1024U > cap) {
            cap *= 2U;
            buf = (char *)realloc(buf, cap);
            if (buf == NULL) pp_die("out of memory");
        }
        ssize_t n = read(fd, buf + len, cap - len - 1U);
        if (n < 0) {
            close(fd);
            free(buf);
            return NULL;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';
    return buf;
}

static void pp_process_text(const char *text, const char *dir,
                            struct pp_ctx *ctx,
                            char **out, size_t *olen, size_t *ocap);
static char *cv_split_semicolons(const char *src);

static void pp_emit_expanded_line(const char *line, const char *dir,
                                  struct pp_ctx *ctx,
                                  char **out, size_t *olen, size_t *ocap)
{
    char *exp = pp_expand_line_ctx(line, ctx);
    pp_append(out, olen, ocap, exp);
    pp_append(out, olen, ocap, "\n");
    free(exp);
    (void)dir;
    (void)ctx;
}

/* Substitute \param, \@ and \() in a body line (GAS only substitutes
   parameters introduced by a backslash, including inside strings). */
static char *pp_macro_subst_line(const char *line, struct pp_macro *m,
                                 char **args, int nargs, unsigned long uid)
{
    char *out = NULL;
    size_t olen = 0, ocap = 0;
    const char *p = line;
    char uidbuf[32]; snprintf(uidbuf, sizeof(uidbuf), "%lu", uid);
    while (*p != '\0') {
        if (*p == '\\') {
            if (p[1] == '(' && p[2] == ')') { p += 3; continue; }
            if (p[1] == '@') { pp_append(&out, &olen, &ocap, uidbuf); p += 2; continue; }
            if (isalpha((unsigned char)p[1]) || p[1] == '_') {
                const char *st = p + 1;
                const char *q = st;
                while (isalnum((unsigned char)*q) || *q == '_') q++;
                int done = 0;
                for (int i = 0; i < m->nparams; i++) {
                    if (strlen(m->params[i]) == (size_t)(q - st) &&
                        strncmp(m->params[i], st, (size_t)(q - st)) == 0) {
                        pp_append(&out, &olen, &ocap,
                                  (i < nargs && args[i]) ? args[i] : "");
                        done = 1;
                        break;
                    }
                }
                if (done) { p = q; continue; }
                char one[2] = { *p, '\0' };
                pp_append(&out, &olen, &ocap, one);
                p++;
                continue;
            }
            char one[2] = { *p, '\0' };
            pp_append(&out, &olen, &ocap, one);
            p++;
        } else {
            char one[2] = { *p, '\0' };
            pp_append(&out, &olen, &ocap, one);
            p++;
        }
    }
    return out ? out : xstrdup("");
}

static char *pp_clean_macro_arg(const char *s, size_t n)
{
    while (n > 0U && (s[0] == ' ' || s[0] == '\t')) { s++; n--; }
    while (n > 0U && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r')) n--;
    if (n >= 2U && s[0] == '"' && s[n-1] == '"') {
        /* Strip the macro-argument quoting; unescape \" and \\ minimally. */
        const char *a = s + 1;
        size_t an = n - 2U;
        char *r = (char *)xmalloc(an + 1U);
        size_t o = 0;
        for (size_t i = 0; i < an; i++) {
            if (a[i] == '\\' && i + 1U < an && (a[i+1] == '"' || a[i+1] == '\\')) {
                r[o++] = a[++i];
            } else {
                r[o++] = a[i];
            }
        }
        r[o] = '\0';
        return r;
    }
    char *r = (char *)xmalloc(n + 1U);
    memcpy(r, s, n);
    r[n] = '\0';
    return r;
}

static int pp_parse_macro_params(const char *d, struct pp_ctx *ctx)
{
    ctx->collect_nparams = 0;
    for (;;) {
        while (*d == ' ' || *d == '\t' || *d == ',') d++;
        if (*d == '\0' || *d == '\r') break;
        if (ctx->collect_nparams >= PP_MAX_PARAMS) pp_die(".macro: too many parameters");
        const char *ps = d;
        while (*d != '\0' && *d != ':' && *d != '=' && *d != ',' &&
               *d != ' ' && *d != '\t' && *d != '\r') d++;
        if (d == ps) { d++; continue; }
        size_t pn = (size_t)(d - ps);
        char *pname = (char *)xmalloc(pn + 1U);
        memcpy(pname, ps, pn); pname[pn] = '\0';
        int idx = ctx->collect_nparams++;
        ctx->collect_params[idx] = pname;
        ctx->collect_defaults[idx] = NULL;
        ctx->collect_required[idx] = 0;
        while (*d == ' ' || *d == '\t') d++;
        if (*d == ':') {
            d++;
            const char *qs = d;
            while (*d != '\0' && *d != ',' && *d != ' ' && *d != '\t' && *d != '\r') d++;
            size_t qn = (size_t)(d - qs);
            if (qn == 3 && strncmp(qs, "req", 3) == 0) ctx->collect_required[idx] = 1;
        }
        while (*d == ' ' || *d == '\t') d++;
        if (*d == '=') {
            d++;
            while (*d == ' ' || *d == '\t') d++;
            const char *vs = d;
            int depth = 0;
            char quote = 0;
            while (*d != '\0' && *d != '\r' && *d != '\n') {
                char c = *d;
                if (quote) { if (c == quote) quote = 0; d++; continue; }
                if (c == '"' || c == '\'') { quote = c; d++; continue; }
                if (c == '(') { depth++; d++; continue; }
                if (c == ')') { if (depth > 0) depth--; d++; continue; }
                if (depth == 0 && (c == ',' || c == ' ' || c == '\t')) break;
                d++;
            }
            size_t vn = (size_t)(d - vs);
            while (vn > 0 && (vs[vn-1] == ' ' || vs[vn-1] == '\t')) vn--;
            char *val = (char *)xmalloc(vn + 1U);
            memcpy(val, vs, vn); val[vn] = '\0';
            ctx->collect_defaults[idx] = val;
        }
    }
    return 0;
}

static void pp_process_text(const char *text, const char *dir,
                            struct pp_ctx *ctx,
                            char **out, size_t *olen, size_t *ocap)
{
    int cond_base = ctx->cond_sp;
    int gcond_base = ctx->gcond_sp;
    const char *p = text;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        char *line = (char *)xmalloc(llen + 1U);
        memcpy(line, p, llen);
        line[llen] = '\0';
        p = nl ? nl + 1 : p + llen;

        const char *ls = line;
        while (*ls == ' ' || *ls == '\t') ls++;

        if (ctx->collecting) {
            if (strncmp(ls, ".endm", 5) == 0) {
                if (npp_macros >= capp_macros) {
                    capp_macros = capp_macros ? capp_macros * 2 : 16;
                    pp_macros = (struct pp_macro *)realloc(
                        pp_macros, (size_t)capp_macros * sizeof(struct pp_macro));
                    if (pp_macros == NULL) pp_die("out of memory");
                }
                struct pp_macro *m = &pp_macros[npp_macros++];
                memset(m, 0, sizeof(*m));
                m->name = ctx->collect_name;
                m->nparams = ctx->collect_nparams;
                for (int i = 0; i < ctx->collect_nparams; i++) {
                    m->params[i] = ctx->collect_params[i];
                    m->defaults[i] = ctx->collect_defaults[i];
                    m->required[i] = ctx->collect_required[i];
                }
                m->body = ctx->collect_body ? ctx->collect_body : xstrdup("");
                ctx->collecting = 0;
                ctx->collect_name = NULL;
                ctx->collect_body = NULL;
                ctx->collect_len = ctx->collect_cap = 0;
                ctx->collect_nparams = 0;
            } else {
                pp_append(&ctx->collect_body, &ctx->collect_len,
                          &ctx->collect_cap, line);
                pp_append(&ctx->collect_body, &ctx->collect_len,
                          &ctx->collect_cap, "\n");
            }
            free(line);
            continue;
        }

        if (*ls == '#') {
            const char *d = ls + 1;
            while (*d == ' ' || *d == '\t') d++;
            char word[24];
            size_t wi = 0;
            while (isalpha((unsigned char)*d) && wi + 1U < sizeof(word)) {
                word[wi++] = *d++;
            }
            word[wi] = '\0';
            int active = pp_all_active(ctx);

            if (strcmp(word, "ifdef") == 0 || strcmp(word, "ifndef") == 0) {
                while (*d == ' ' || *d == '\t') d++;
                const char *st = d;
                while (isalnum((unsigned char)*d) || *d == '_') d++;
                int def = pp_is_defined(st, (size_t)(d - st));
                int truth = (word[2] == 'd') ? def : !def;
                if (ctx->cond_sp >= 63) pp_die("conditionals too deep");
                int sp = ctx->cond_sp++;
                ctx->cond_parent[sp] = active;
                ctx->cond_active[sp] = active && truth;
                ctx->cond_seen[sp] = truth;
                ctx->cond_else[sp] = 0;
            } else if (strcmp(word, "if") == 0) {
                int truth = active ? pp_eval_if(d) : 0;
                if (ctx->cond_sp >= 63) pp_die("conditionals too deep");
                int sp = ctx->cond_sp++;
                ctx->cond_parent[sp] = active;
                ctx->cond_active[sp] = active && truth;
                ctx->cond_seen[sp] = truth;
                ctx->cond_else[sp] = 0;
            } else if (strcmp(word, "elif") == 0) {
                /* #elif expr: a further branch of the current conditional.
                   The branch is taken only when no earlier branch was and
                   the enclosing context is active.  (libc syscall.S /
                   setjmp.S / crt0.S key their riscv/x86_64/i386 variants
                   off #elif chains, so ignoring it assembled the wrong
                   architecture's code.) */
                if (ctx->cond_sp <= cond_base) pp_die("extraneous #elif");
                int sp = ctx->cond_sp - 1;
                if (ctx->cond_else[sp]) pp_die("#elif after #else");
                int truth = 0;
                if (ctx->cond_parent[sp] && !ctx->cond_seen[sp]) {
                    truth = pp_eval_if(d) != 0;
                }
                ctx->cond_active[sp] = ctx->cond_parent[sp] &&
                                       !ctx->cond_seen[sp] && truth;
                if (truth) ctx->cond_seen[sp] = 1;
            } else if (strcmp(word, "else") == 0) {
                if (ctx->cond_sp <= cond_base) pp_die("extraneous #else");
                int sp = ctx->cond_sp - 1;
                if (ctx->cond_else[sp]) pp_die("extraneous #else");
                ctx->cond_else[sp] = 1;
                ctx->cond_active[sp] = ctx->cond_parent[sp] &&
                                       !ctx->cond_seen[sp];
                ctx->cond_seen[sp] = 1;
            } else if (strcmp(word, "endif") == 0) {
                if (ctx->cond_sp <= cond_base) pp_die("extraneous #endif");
                ctx->cond_sp--;
            } else if (!active) {
                /* skipped directive */
            } else if (strcmp(word, "define") == 0) {
                while (*d == ' ' || *d == '\t') d++;
                const char *st = d;
                while (isalnum((unsigned char)*d) || *d == '_') d++;
                size_t nl = (size_t)(d - st);
                if (*d == '(') {
                    /* function-like macro: not supported in asm sources */
                } else {
                    while (*d == ' ' || *d == '\t') d++;
                    const char *vend = d + strlen(d);
                    while (vend > d && (vend[-1] == ' ' || vend[-1] == '\t' ||
                                        vend[-1] == '\r')) {
                        vend--;
                    }
                    char *val = (char *)xmalloc((size_t)(vend - d) + 1U);
                    memcpy(val, d, (size_t)(vend - d));
                    val[vend - d] = '\0';
                    pp_set_define(st, nl, val);
                    free(val);
                }
            } else if (strcmp(word, "undef") == 0) {
                while (*d == ' ' || *d == '\t') d++;
                const char *st = d;
                while (isalnum((unsigned char)*d) || *d == '_') d++;
                pp_undefine(st, (size_t)(d - st));
            } else if (strcmp(word, "include") == 0) {
                while (*d == ' ' || *d == '\t') d++;
                char ipath[512];
                int is_angle = 0;
                if (*d == '"') {
                    d++;
                    size_t ii = 0;
                    while (*d != '\0' && *d != '"') {
                        if (ii + 1U >= sizeof(ipath)) pp_die("#include path too long");
                        ipath[ii++] = *d++;
                    }
                    ipath[ii] = '\0';
                } else if (*d == '<') {
                    is_angle = 1;
                    d++;
                    size_t ii = 0;
                    while (*d != '\0' && *d != '>') {
                        if (ii + 1U >= sizeof(ipath)) pp_die("#include path too long");
                        ipath[ii++] = *d++;
                    }
                    ipath[ii] = '\0';
                } else {
                    pp_die("bad #include");
                }
                char cand[1024];
                char *content = NULL;
                char resolved_dir[512];
                const char *prefixes[5];
                const char *dirprefix = dir ? dir : "";
                char dirbuf[600];
                prefixes[0] = dirprefix;
                prefixes[1] = "";
                prefixes[2] = "include/";
                prefixes[3] = "/usr/include/";
                prefixes[4] = "/usr/src/include/";
                int tries = is_angle ? 5 : 3;
                for (int t = 0; t < tries && content == NULL; t++) {
                    if (prefixes[t][0] != '\0' &&
                        prefixes[t][strlen(prefixes[t]) - 1U] != '/') {
                        snprintf(cand, sizeof(cand), "%s/%s", prefixes[t], ipath);
                    } else {
                        snprintf(cand, sizeof(cand), "%s%s", prefixes[t], ipath);
                    }
                    content = pp_read_file(cand);
                    if (content != NULL) {
                        const char *slash = strrchr(cand, '/');
                        if (slash != NULL) {
                            size_t dl = (size_t)(slash - cand);
                            if (dl >= sizeof(resolved_dir)) dl = sizeof(resolved_dir) - 1U;
                            memcpy(resolved_dir, cand, dl);
                            resolved_dir[dl] = '\0';
                        } else {
                            resolved_dir[0] = '\0';
                        }
                        strncpy(dirbuf, resolved_dir, sizeof(dirbuf) - 1U);
                        dirbuf[sizeof(dirbuf) - 1U] = '\0';
                    }
                }
                if (content == NULL) {
                    fprintf(stderr, "as: cannot find include '%s'\n", ipath);
                    exit(1);
                }
                pp_process_text(content, dirbuf, ctx, out, olen, ocap);
                free(content);
            }
            else if (strcmp(word, "error") == 0) {
                fprintf(stderr, "as: preprocessor: #error %s\n", d);
                exit(1);
            }
            /* other directives (#pragma, line markers) ignored */
            free(line);
            continue;
        }

        if (!pp_all_active(ctx)) {
            free(line);
            continue;
        }

        if (strncmp(ls, ".macro", 6) == 0 &&
            (ls[6] == ' ' || ls[6] == '\t' || ls[6] == '\0')) {
            const char *d = ls + 6;
            while (*d == ' ' || *d == '\t') d++;
            const char *st = d;
            while (isalnum((unsigned char)*d) || *d == '_') d++;
            ctx->collect_name = (char *)xmalloc((size_t)(d - st) + 1U);
            memcpy(ctx->collect_name, st, (size_t)(d - st));
            ctx->collect_name[d - st] = '\0';
            pp_parse_macro_params(d, ctx);
            ctx->collecting = 1;
            ctx->collect_body = NULL;
            ctx->collect_len = ctx->collect_cap = 0;
            free(line);
            continue;
        }

        /* macro invocation? first word matches a .macro name.
         * A label prefix on the same line (`2:  COPY_TEARDOWN 0` in
         * copy.S) is emitted first, then the invocation expanded. */
        {
            const char *ils = ls;
            const char *label_prefix_end = NULL;
            for (;;) {
                const char *q = ils;
                while (isalnum((unsigned char)*q) || *q == '_' || *q == '.') q++;
                if (q == ils || *q != ':') break;
                q++;
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '\0') break;
                label_prefix_end = q;
                ils = q;
            }
            const char *w = ils;
            while (isalnum((unsigned char)*w) || *w == '_') w++;
            size_t wl = (size_t)(w - ils);
            struct pp_macro *m = NULL;
            for (int i = 0; i < npp_macros; i++) {
                if (strlen(pp_macros[i].name) == wl &&
                    strncmp(pp_macros[i].name, ils, wl) == 0) {
                    m = &pp_macros[i];
                    break;
                }
            }
            if (m != NULL && wl > 0U &&
                (*w == ' ' || *w == '\t' || *w == '\0' || *w == '(')) {
                int paren_args = (*w == '(');
                if (label_prefix_end != NULL) {
                    size_t pl = (size_t)(ils - ls);
                    char *plab = (char *)xmalloc(pl + 1U);
                    memcpy(plab, ls, pl);
                    plab[pl] = '\0';
                    pp_emit_expanded_line(plab, dir, ctx, out, olen, ocap);
                    free(plab);
                }
                /* Parse macro arguments: quoted strings are single args;
                   if top-level comma exists, split on commas else whitespace. */
                char *vals[PP_MAX_PARAMS];
                int filled[PP_MAX_PARAMS];
                for (int i = 0; i < PP_MAX_PARAMS; i++) { vals[i] = NULL; filled[i] = 0; }
                char *argtext;
                if (paren_args) {
                    /* GAS allows MACRO(arg1,arg2) in addition to
                       MACRO arg1,arg2.  Strip the enclosing parens. */
                    const char *ap = w + 1;
                    const char *ae = w + strlen(w);
                    while (ae > ap && (ae[-1] == ' ' || ae[-1] == '\t' || ae[-1] == '\r')) ae--;
                    if (ae > ap && ae[-1] == ')') ae--;
                    size_t al = (size_t)(ae - ap);
                    argtext = (char *)xmalloc(al + 1U);
                    memcpy(argtext, ap, al);
                    argtext[al] = '\0';
                } else {
                    argtext = xstrdup(w);
                }
                size_t atl = strlen(argtext);
                while (atl > 0 && (argtext[atl-1] == ' ' || argtext[atl-1] == '\t' || argtext[atl-1] == '\r')) argtext[--atl] = '\0';
                int has_comma = 0, qd = 0, dep = 0;
                for (const char *q = argtext; *q; q++) {
                    if (*q == '"' && qd != '\'') qd = !qd;
                    else if (*q == '\'' && qd != '"') qd = !qd;
                    else if (!qd && *q == '(') dep++;
                    else if (!qd && *q == ')' && dep > 0) dep--;
                    else if (!qd && dep == 0 && *q == ',') { has_comma = 1; break; }
                }
                char *rawarg[PP_MAX_PARAMS]; int nraw = 0;
                char *scan = argtext;
                while (*scan != '\0' && nraw < PP_MAX_PARAMS) {
                    while (*scan == ' ' || *scan == '\t' || (has_comma && *scan == ',')) scan++;
                    if (*scan == '\0') break;
                    char *st = scan;
                    qd = 0; dep = 0;
                    while (*scan != '\0') {
                        char c = *scan;
                        if (c == '"' && qd != '\'') { qd = !qd; scan++; continue; }
                        if (c == '\'' && qd != '"') { qd = !qd; scan++; continue; }
                        if (!qd && c == '(') { dep++; scan++; continue; }
                        if (!qd && c == ')' && dep > 0) { dep--; scan++; continue; }
                        if (!qd && dep == 0) {
                            if (c == ',' || c == ' ' || c == '\t') break;
                        }
                        scan++;
                    }
                    char *seg = (char *)xmalloc((size_t)(scan - st) + 1U);
                    memcpy(seg, st, (size_t)(scan - st)); seg[scan - st] = '\0';
                    rawarg[nraw++] = seg;
                    if (*scan == ',' || *scan == ' ' || *scan == '\t') scan++;
                }
                int next_pos = 0;
                for (int ai = 0; ai < nraw; ai++) {
                    char *seg = rawarg[ai];
                    int kw = -1;
                    int eqok = 1;
                    for (const char *q = seg; *q; q++) {
                        if (*q == '=' && q[1] != '=') break;
                        if (!(isalnum((unsigned char)*q) || *q == '_')) {
                            if (*q != ' ' && *q != '\t') { eqok = 0; break; }
                        }
                    }
                    const char *eq = strchr(seg, '=');
                    if (eq && eqok && eq > seg) {
                        size_t kn = (size_t)(eq - seg);
                        while (kn > 0 && (seg[kn-1] == ' ' || seg[kn-1] == '\t')) kn--;
                        for (int pi = 0; pi < m->nparams; pi++) {
                            if (strlen(m->params[pi]) == kn && strncmp(m->params[pi], seg, kn) == 0) { kw = pi; break; }
                        }
                    }
                    if (kw >= 0) {
                        const char *v = eq + 1;
                        while (*v == ' ' || *v == '\t') v++;
                        free(vals[kw]); vals[kw] = pp_clean_macro_arg(v, strlen(v)); filled[kw] = 1;
                    } else {
                        while (next_pos < m->nparams && filled[next_pos]) next_pos++;
                        if (next_pos < m->nparams) {
                            free(vals[next_pos]); vals[next_pos] = pp_clean_macro_arg(seg, strlen(seg)); filled[next_pos] = 1; next_pos++;
                        }
                    }
                    free(seg);
                }
                for (int pi = 0; pi < m->nparams; pi++) {
                    if (!vals[pi]) {
                        if (m->defaults[pi]) vals[pi] = xstrdup(m->defaults[pi]);
                        else vals[pi] = xstrdup("");
                    }
                }
                free(argtext);
                unsigned long uid = ++pp_macro_uid;
                char *body_copy = xstrdup(m->body);
                char *bp = body_copy;
                while (*bp != '\0') {
                    char *bnl = strchr(bp, '\n');
                    size_t bl = bnl ? (size_t)(bnl - bp) : strlen(bp);
                    char *bline = (char *)xmalloc(bl + 1U);
                    memcpy(bline, bp, bl);
                    bline[bl] = '\0';
                    char *sub = pp_macro_subst_line(bline, m, vals, m->nparams, uid);
                    /* Split semicolon-separated statements produced by
                     * parameter substitution so nested macro invocations
                     * (e.g. ANNOTATE inside ALTERNATIVE_2 expansions) are
                     * recognized and expanded. */
                    char *wrapped = cv_split_semicolons(sub);
                    ctx->macro_depth++;
                    pp_process_text(wrapped, dir, ctx, out, olen, ocap);
                    ctx->macro_depth--;
                    free(wrapped);
                    free(sub);
                    free(bline);
                    bp = bnl ? bnl + 1 : bp + bl;
                }
                free(body_copy);
                for (int pi = 0; pi < m->nparams; pi++) free(vals[pi]);
                free(line);
                continue;
            }
        }

        pp_emit_expanded_line(line, dir, ctx, out, olen, ocap);
        free(line);
    }
    if (ctx->cond_sp != cond_base) {
        pp_die("unterminated conditional in include");
    }
    if (ctx->collecting) {
        pp_die("unterminated .macro");
    }
}

static char *pp_preprocess(const char *src, const char *in_path)
{
    struct pp_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    char dirbuf[512];
    dirbuf[0] = '\0';
    const char *slash = strrchr(in_path, '/');
    if (slash != NULL) {
        size_t dl = (size_t)(slash - in_path);
        if (dl >= sizeof(dirbuf)) dl = sizeof(dirbuf) - 1U;
        memcpy(dirbuf, in_path, dl);
        dirbuf[dl] = '\0';
    }
    char *out = NULL;
    size_t olen = 0, ocap = 0;
    pp_process_text(src, dirbuf, &ctx, &out, &olen, &ocap);
    return out ? out : xstrdup("");
}

/* -------------------------------------------------------------------------
 * GAS source-level control expansion (.if/.ifc/.ifnc/.elseif/.else/.endif,
 * .irp/.rept/.endr, .set/.equ and symbol=expr assignments).  Runs after
 * C-preprocessing/macro expansion and before the two assembly passes so
 * iteration variables (vector, pgtno, i) and macro-generated conditions
 * evaluate with assembly-time equates.
 * ------------------------------------------------------------------------- */
struct cv_lines {
    char **v;
    size_t n, cap;
};

static void cv_push(struct cv_lines *lv, const char *s)
{
    if (lv->n >= lv->cap) {
        lv->cap = lv->cap ? lv->cap * 2U : 256U;
        lv->v = (char **)realloc(lv->v, lv->cap * sizeof(char *));
        if (lv->v == NULL) die_line("out of memory");
    }
    lv->v[lv->n++] = xstrdup(s);
}

static const char *cv_trim_left(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    return p;
}

static char *cv_trim_dup(const char *a, const char *b)
{
    while (a < b && (*a == ' ' || *a == '\t' || *a == '\r')) a++;
    while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r')) b--;
    char *r = (char *)xmalloc((size_t)(b - a) + 1U);
    memcpy(r, a, (size_t)(b - a));
    r[b - a] = '\0';
    return r;
}

static char *cv_trim_inplace(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r') s++;
    size_t l = strlen(s);
    while (l > 0U && (s[l-1] == ' ' || s[l-1] == '\t' || s[l-1] == '\r')) s[--l] = '\0';
    return s;
}

static int cv_is_dir(const char *s, const char *name)
{
    size_t l = strlen(name);
    if (strncmp(s, name, l) != 0) return 0;
    return s[l] == '\0' || s[l] == ' ' || s[l] == '\t';
}

static int
cv_is_standalone_prefix(const char *src, size_t start, size_t end)
{
    while (start < end && (src[start] == ' ' || src[start] == '\t'))
        start++;
    while (end > start && (src[end - 1] == ' ' || src[end - 1] == '\t'))
        end--;
    size_t n = end - start;
    if (n == 0 || n > 8) return 0;
    char b[9];
    memcpy(b, src + start, n);
    b[n] = '\0';
    return strcmp(b, "rep") == 0 || strcmp(b, "repe") == 0 ||
           strcmp(b, "repz") == 0 || strcmp(b, "repne") == 0 ||
           strcmp(b, "repnz") == 0 || strcmp(b, "lock") == 0 ||
           strcmp(b, "es") == 0 || strcmp(b, "cs") == 0 ||
           strcmp(b, "ss") == 0 || strcmp(b, "ds") == 0 ||
           strcmp(b, "fs") == 0 || strcmp(b, "gs") == 0;
}

static char *cv_split_semicolons(const char *src)
{
    size_t len = strlen(src);
    char *out = (char *)xmalloc(len * 2U + 2U);
    size_t o = 0;
    size_t line_start = 0;
    int in_dq = 0, in_sq = 0, in_hash = 0, in_sl = 0;
    for (size_t i = 0; i < len; i++) {
        char c = src[i];
        if (in_hash) {
            out[o++] = c;
            if (c == '\n') { in_hash = 0; }
            continue;
        }
        if (in_sl) {
            out[o++] = c;
            if (c == '\n') in_sl = 0;
            continue;
        }
        if (in_dq) {
            out[o++] = c;
            if (c == '\\' && i + 1U < len) out[o++] = src[++i];
            else if (c == '"') in_dq = 0;
            continue;
        }
        if (in_sq) {
            out[o++] = c;
            if (c == '\\' && i + 1U < len) out[o++] = src[++i];
            else if (c == '\'') in_sq = 0;
            continue;
        }
        if (c == '"') { in_dq = 1; out[o++] = c; continue; }
        if (c == '\'') { in_sq = 1; out[o++] = c; continue; }
        if (c == '#') { in_hash = 1; out[o++] = c; continue; }
        if (c == '/' && i + 1U < len && src[i+1] == '/') { in_sl = 1; out[o++] = c; out[o++] = src[++i]; continue; }
        if (c == '\n') { out[o++] = c; line_start = i + 1U; continue; }
        if (c == ';') {
            /* Keep a standalone legacy prefix attached to the statement
             * after the semicolon ("lock ; cmpxchg"); process_source
             * strips/emits the prefix and continues at the next stmt. */
            if (!cv_is_standalone_prefix(src, line_start, i)) {
                out[o++] = '\n';
                line_start = i + 1U;
                continue;
            }
        }
        out[o++] = c;
    }
    out[o] = '\0';
    return out;
}

static void ce_expand_lines(char **lines, size_t lo, size_t hi, struct cv_lines *out);

static int cv_reg_name(const char *s)
{
    if (*s != '%') return 0;
    int id = 0, rip = 0, xmm = 0;
    enum reg_sz sz = RSZ_NONE;
    const char *p = s;
    if (!parse_reg_tok(&p, &id, &sz, &rip, &xmm, NULL)) return 0;
    while (*p == ' ' || *p == '\t') p++;
    return *p == '\0';
}

static void cv_handle_set(const char *name, const char *rhs, struct cv_lines *out)
{
    rhs = cv_trim_left(rhs);
    /* Drop a trailing # comment from rhs before evaluating. */
    char *rhs_copy = xstrdup(rhs);
    {
        int dq = 0, sq = 0;
        for (char *q = rhs_copy; *q; q++) {
            if (*q == '"' && !sq) dq = !dq;
            else if (*q == '\'' && !dq) sq = !sq;
            else if (*q == '#' && !dq && !sq) { *q = '\0'; break; }
        }
        char *tr = cv_trim_inplace(rhs_copy);
        memmove(rhs_copy, tr, strlen(tr) + 1U);
    }
    char buf[512];
    int64_t val = 0;
    if (cv_reg_name(rhs_copy)) {
        equate_set_reg(name, rhs_copy);
        snprintf(buf, sizeof(buf), ".set %s, %s", name, rhs_copy);
        cv_push(out, buf);
        free(rhs_copy);
        return;
    }
    struct equate *er = equate_find(rhs_copy);
    if (er != NULL && er->is_reg) {
        equate_set_reg(name, er->reg ? er->reg : "");
        snprintf(buf, sizeof(buf), ".set %s, %s", name, er->reg ? er->reg : "");
        cv_push(out, buf);
        free(rhs_copy);
        return;
    }
    if (eval_cond_ok(rhs_copy, &val)) {
        equate_set_num(name, val);
        snprintf(buf, sizeof(buf), ".set %s, %lld", name, (long long)val);
        cv_push(out, buf);
    } else {
        /* Symbolic expression (typically .L__sym_size_x = .-x): leave it
           for the assembler, which evaluates it when labels are known. */
        snprintf(buf, sizeof(buf), ".set %s, %s", name, rhs_copy);
        cv_push(out, buf);
    }
    free(rhs_copy);
}

static int cv_ifc_compare(const char *rest, int negate)
{
    const char *p = rest;
    const char *comma = strchr(p, ',');
    if (comma == NULL) {
        fprintf(stderr, "as: %d: malformed .ifc\n", cur_line);
        return 0;
    }
    const char *a0 = p, *a1 = comma;
    const char *b0 = comma + 1, *b1 = comma + 1 + strlen(comma + 1);
    /* strip a trailing comment on rhs */
    for (const char *q = b0; *q; q++) if (*q == '#') { b1 = q; break; }
    char *a = cv_trim_dup(a0, a1);
    char *b = cv_trim_dup(b0, b1);
    /* Strip matching surrounding quotes if both have them. */
    size_t al = strlen(a), bl = strlen(b);
    if (al >= 2U && bl >= 2U && a[0] == '"' && a[al-1] == '"' && b[0] == '"' && b[bl-1] == '"') {
        memmove(a, a + 1, al - 2U); a[al-2U] = '\0';
        memmove(b, b + 1, bl - 2U); b[bl-2U] = '\0';
    }
    int eq = strcmp(a, b) == 0;
    free(a); free(b);
    return negate ? !eq : eq;
}

static void cv_expand_if(char **lines, size_t nlines, size_t *ip, struct cv_lines *out)
{
    size_t i = *ip;
    const char *t = cv_trim_left(lines[i]);
    int is_ifc = cv_is_dir(t, ".ifc");
    int is_ifnc = cv_is_dir(t, ".ifnc");
    int init_true = 0;
    if (is_ifc || is_ifnc) {
        const char *rest = t + (is_ifc ? 4 : 5);
        rest = cv_trim_left(rest);
        init_true = cv_ifc_compare(rest, is_ifnc);
    } else {
        const char *rest = t + 3;
        rest = cv_trim_left(rest);
        int64_t v = 0;
        init_true = eval_cond_ok(rest, &v) ? (v != 0) : 0;
    }
    int taken = 0;
    int active = init_true;
    size_t branch_start = i + 1;
    size_t j = i + 1;
    int depth = 0;
    for (; j < nlines; j++) {
        const char *lj = cv_trim_left(lines[j]);
        if (cv_is_dir(lj, ".if") || cv_is_dir(lj, ".ifc") || cv_is_dir(lj, ".ifnc")) {
            depth++;
            continue;
        }
        if (cv_is_dir(lj, ".endif")) {
            if (depth == 0) {
                if (!taken && active) {
                    ce_expand_lines(lines, branch_start, j, out);
                }
                break;
            }
            depth--;
            continue;
        }
        if (depth == 0 && (cv_is_dir(lj, ".elseif") || cv_is_dir(lj, ".else"))) {
            if (!taken && active) {
                ce_expand_lines(lines, branch_start, j, out);
                taken = 1;
            }
            if (cv_is_dir(lj, ".elseif")) {
                const char *rest = cv_trim_left(lj + 7);
                int64_t v = 0;
                active = eval_cond_ok(rest, &v) ? (v != 0) : 0;
            } else {
                active = 1;
            }
            branch_start = j + 1;
        }
    }
    *ip = j;
}

static char *cv_subst_irp(const char *line, const char *sym, const char *val)
{
    size_t sl = strlen(sym);
    size_t vl = strlen(val);
    char *out = NULL;
    size_t olen = 0, ocap = 0;
    pp_append(&out, &olen, &ocap, "");
    const char *p = line;
    while (*p) {
        if (*p == '\\' && strncmp(p + 1, sym, sl) == 0 &&
            !(isalnum((unsigned char)p[1 + sl]) || p[1 + sl] == '_')) {
            pp_append(&out, &olen, &ocap, val);
            p += 1 + sl;
            if (p[0] == '\\' && p[1] == '(' && p[2] == ')') p += 3;
            continue;
        }
        char one[2] = { *p, '\0' };
        pp_append(&out, &olen, &ocap, one);
        p++;
    }
    return out ? out : xstrdup("");
}

static void cv_expand_loop(char **lines, size_t nlines, size_t *ip, struct cv_lines *out)
{
    size_t i = *ip;
    const char *t = cv_trim_left(lines[i]);
    int is_irp = cv_is_dir(t, ".irp");
    size_t j = i + 1;
    int depth = 0;
    for (; j < nlines; j++) {
        const char *lj = cv_trim_left(lines[j]);
        if (cv_is_dir(lj, ".rept") || cv_is_dir(lj, ".irp")) { depth++; continue; }
        if (cv_is_dir(lj, ".endr")) {
            if (depth == 0) break;
            depth--;
        }
    }
    size_t blo = i + 1, bhi = j;
    if (is_irp) {
        const char *p = t + 4;
        while (*p == ' ' || *p == '\t') p++;
        const char *vs = p;
        while (isalnum((unsigned char)*p) || *p == '_') p++;
        size_t syml = (size_t)(p - vs);
        char *sym = (char *)xmalloc(syml + 1U);
        memcpy(sym, vs, syml); sym[syml] = '\0';
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        char *rest = xstrdup(p);
        char *end = rest + strlen(rest);
        int dq = 0, sq = 0, par = 0, has_comma = 0;
        for (char *q = rest; q < end; q++) {
            if (*q == '"' && !sq) dq = !dq;
            else if (*q == '\'' && !dq) sq = !sq;
            else if (!dq && !sq && *q == '(') par++;
            else if (!dq && !sq && *q == ')' && par > 0) par--;
            else if (!dq && !sq && par == 0 && *q == ',') { has_comma = 1; break; }
        }
        char *scan = rest;
        int guard = 0;
        while (scan < end && guard++ < 100000) {
            while (scan < end && (*scan == ',' || *scan == ' ' || *scan == '\t')) scan++;
            if (scan >= end) break;
            char *st = scan;
            dq = sq = par = 0;
            while (scan < end) {
                char c = *scan;
                if (c == '"' && !sq) dq = !dq;
                else if (c == '\'' && !dq) sq = !sq;
                else if (!dq && !sq && c == '(') par++;
                else if (!dq && !sq && c == ')' && par > 0) par--;
                else if (!dq && !sq && par == 0) {
                    if (has_comma ? (c == ',') : (c == ' ' || c == '\t')) break;
                }
                scan++;
            }
            char *val = cv_trim_dup(st, scan);
            /* strip matching quotes */
            size_t vl = strlen(val);
            if (vl >= 2U && val[0] == '"' && val[vl-1] == '"') {
                memmove(val, val + 1, vl - 2U); val[vl-2U] = '\0';
            }
            char **subs = (char **)xmalloc((bhi - blo ? bhi - blo : 1U) * sizeof(char *));
            for (size_t k = blo; k < bhi; k++) subs[k - blo] = cv_subst_irp(lines[k], sym, val);
            ce_expand_lines(subs, 0, bhi - blo, out);
            for (size_t k = 0; k < bhi - blo; k++) free(subs[k]);
            free(subs);
            free(val);
            if (has_comma && *scan == ',') scan++;
        }
        free(rest);
        free(sym);
    } else {
        const char *expr = cv_trim_left(t + 5);
        char *ecopy = xstrdup(expr);
        {
            int dq = 0, sq = 0;
            for (char *q = ecopy; *q; q++) {
                if (*q == '"' && !sq) dq = !dq;
                else if (*q == '\'' && !dq) sq = !sq;
                else if (*q == '#' && !dq && !sq) { *q = '\0'; break; }
            }
        }
        char *et = cv_trim_inplace(ecopy);
        int64_t count = 0;
        if (!eval_cond_ok(et, &count) || count < 0) {
            fprintf(stderr, "as: %d: bad .rept count '%s'\n", cur_line, et);
            exit(1);
        }
        free(ecopy);
        if (count > 1000000) {
            fprintf(stderr, "as: .rept count too large\n");
            exit(1);
        }
        for (int64_t k = 0; k < count; k++) {
            ce_expand_lines(lines, blo, bhi, out);
        }
    }
    *ip = j;
}

static void ce_expand_lines(char **lines, size_t lo, size_t hi, struct cv_lines *out)
{
    for (size_t i = lo; i < hi; i++) {
        char *copy = xstrdup(lines[i]);
        char *t = cv_trim_inplace(copy);
        if (*t == '\0') { free(copy); continue; }
        if (*t == '#') { free(copy); continue; } /* preprocessor line marker/comment */
        if (cv_is_dir(t, ".rept") || cv_is_dir(t, ".irp")) {
            cv_expand_loop(lines, hi, &i, out);
            free(copy);
            continue;
        }
        if (cv_is_dir(t, ".if") || cv_is_dir(t, ".ifc") || cv_is_dir(t, ".ifnc")) {
            cv_expand_if(lines, hi, &i, out);
            free(copy);
            continue;
        }
        if (cv_is_dir(t, ".endif") || cv_is_dir(t, ".else") || cv_is_dir(t, ".elseif") ||
            cv_is_dir(t, ".endr")) {
            /* Stray terminator: ignore rather than emit as assembler text. */
            free(copy);
            continue;
        }
        if (cv_is_dir(t, ".set") || cv_is_dir(t, ".equ")) {
            const char *p = t;
            while (*p && *p != ' ' && *p != '\t') p++;
            while (*p == ' ' || *p == '\t') p++;
            const char *ns = p;
            while (*p && *p != ',' && *p != ' ' && *p != '\t') p++;
            char *nm = cv_trim_dup(ns, p);
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
            cv_handle_set(nm, p, out);
            free(nm);
            free(copy);
            continue;
        }
        /* bare name = expr assignment */
        {
            const char *p = t;
            if (isalpha((unsigned char)*p) || *p == '_' || *p == '.') {
                const char *ns = p;
                while (isalnum((unsigned char)*p) || *p == '_' || *p == '.') p++;
                const char *ne = p;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '=' && p[1] != '=') {
                    char *nm = cv_trim_dup(ns, ne);
                    cv_handle_set(nm, p + 1, out);
                    free(nm);
                    free(copy);
                    continue;
                }
            }
        }
        /* Preserve trimmed line for assembler. */
        cv_push(out, t);
        free(copy);
    }
}

static char *gas_expand_control(const char *src)
{
    char *flat = cv_split_semicolons(src);
    struct cv_lines lines = { NULL, 0, 0 };
    const char *p = flat;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        char *ln = (char *)xmalloc(l + 1U);
        memcpy(ln, p, l); ln[l] = '\0';
        cv_push(&lines, ln);
        free(ln);
        if (nl == NULL) break;
        p = nl + 1;
    }
    free(flat);
    struct cv_lines out = { NULL, 0, 0 };
    ce_expand_lines(lines.v, 0, lines.n, &out);
    for (size_t i = 0; i < lines.n; i++) free(lines.v[i]);
    free(lines.v);
    size_t total = 1U;
    for (size_t i = 0; i < out.n; i++) total += strlen(out.v[i]) + 1U;
    char *res = (char *)xmalloc(total);
    size_t o = 0;
    for (size_t i = 0; i < out.n; i++) {
        size_t l = strlen(out.v[i]);
        memcpy(res + o, out.v[i], l); o += l;
        res[o++] = '\n';
        free(out.v[i]);
    }
    res[o] = '\0';
    free(out.v);
    return res;
}

static uint64_t layout_signature(void)
{
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < nsecs; i++) {
        h ^= (uint64_t)secs[i].len;
        h *= 1099511628211ULL;
        h ^= (uint64_t)(secs[i].sh_type ^ secs[i].sh_flags);
        h *= 1099511628211ULL;
    }
    for (size_t i = 0; i < nsym; i++) {
        if (syms[i].sec >= 0 || syms[i].sec == -3) {
            h ^= (uint64_t)(uintptr_t)syms[i].name;
            h *= 1099511628211ULL;
            h ^= syms[i].val;
            h *= 1099511628211ULL;
        }
    }
    for (size_t i = 0; i < nllbl; i++) {
        h ^= (uint64_t)(unsigned)llbls[i].num;
        h *= 1099511628211ULL;
        h ^= (uint64_t)(unsigned)llbls[i].sec;
        h *= 1099511628211ULL;
        h ^= llbls[i].off;
        h *= 1099511628211ULL;
    }
    h ^= (uint64_t)branch_sites_n;
    h *= 1099511628211ULL;
    for (size_t i = 0; i < branch_sites_n; i++) {
        h ^= (uint64_t)branch_sites[i].was_short;
        h *= 1099511628211ULL;
        h ^= branch_sites[i].prev_off;
        h *= 1099511628211ULL;
        h ^= (uint64_t)(unsigned)branch_sites[i].prev_sec;
        h *= 1099511628211ULL;
    }
    return h;
}

int main(int argc, char **argv)
{
    const char *in_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-32") == 0 || strcmp(argv[i], "--32") == 0) {
            opt_64 = 0;
        } else if (strcmp(argv[i], "-64") == 0 || strcmp(argv[i], "--64") == 0) {
            opt_64 = 1;
        } else if (strcmp(argv[i], "-mriscv") == 0 ||
                   strcmp(argv[i], "--mriscv") == 0) {
            /* Opt-in RISC-V backend (mirrors -m32/-m64 plumbing):
             * ELF64/RELA output with EM_RISCV; x86 is default. */
            opt_riscv = 1;
            opt_64 = 1;
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            opt_out = argv[++i];
        } else if (strcmp(argv[i], "-m64") == 0 || strcmp(argv[i], "--64") == 0) {
            opt_64 = 1;
        } else if (strcmp(argv[i], "-m32") == 0 || strcmp(argv[i], "--32") == 0) {
            opt_64 = 0;
        } else if (strcmp(argv[i], "-") == 0) {
            in_path = "-";
        } else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("GNU assembler (GNU Binutils) 2.44\n");
            if (strcmp(argv[i], "--version") == 0) return 0;
        } else if (strcmp(argv[i], "-g") == 0 ||
                   strncmp(argv[i], "--gdwarf", 8) == 0 ||
                   strncmp(argv[i], "-gdwarf", 7) == 0 ||
                   strcmp(argv[i], "--noexecstack") == 0 ||
                   strcmp(argv[i], "--fatal-warnings") == 0 ||
                   strcmp(argv[i], "-W") == 0 ||
                   strncmp(argv[i], "-Wa,", 4) == 0 ||
                   strncmp(argv[i], "-I", 2) == 0 ||
                   strncmp(argv[i], "-march=", 7) == 0 ||
                   strncmp(argv[i], "-mcpu=", 6) == 0 ||
                   strcmp(argv[i], "-EL") == 0 || strcmp(argv[i], "-EB") == 0) {
            /* accepted/ignored compatibility options */
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "as: unknown option '%s'\n", argv[i]);
            return 1;
        } else {
            in_path = argv[i];
        }
    }
    if (in_path == NULL) {
        fprintf(stderr, "as: no input file\n");
        return 1;
    }

    int fd;
    if (strcmp(in_path, "-") == 0) {
        fd = 0;
    } else {
        fd = open(in_path, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "as: cannot open '%s': %s\n", in_path, strerror(errno));
            return 1;
        }
    }
    size_t cap = 4096U, len = 0;
    char *src = (char *)xmalloc(cap);
    for (;;) {
        if (len + 1U >= cap) {
            cap *= 2U;
            src = (char *)realloc(src, cap);
            if (src == NULL) die_line("out of memory");
        }
        ssize_t n = read(fd, src + len, cap - len - 1U);
        if (n <= 0) break;
        len += (size_t)n;
    }
    src[len] = '\0';
    if (fd != 0) close(fd);

    /* Predefined arch macros, matching gcc -m64/-m32 for .S sources
     * (dual-branch files such as libc syscall.S key off these). */
    if (opt_riscv) {
        pp_set_define("__riscv", 7U, "1");
        pp_set_define("__riscv_xlen", 12U, "64");
        pp_set_define("__riscv_i", 9U, "1");
        pp_set_define("__riscv_m", 9U, "1");
        pp_set_define("__riscv_a", 9U, "1");
        pp_set_define("__riscv_f", 9U, "1");
        pp_set_define("__riscv_d", 9U, "1");
        pp_set_define("__riscv_c", 9U, "1");
        pp_set_define("__riscv_flen", 12U, "64");
        pp_set_define("__LP64__", 8U, "1");
    } else if (opt_64) {
        pp_set_define("__x86_64__", 10U, "1");
        pp_set_define("__LP64__", 8U, "1");
    } else {
        pp_set_define("__i386__", 8U, "1");
        pp_set_define("__ILP32__", 9U, "1");
    }

    {
        /* GAS statements are semicolon-separated even inside .macro
           bodies; split them before macro expansion so nested macro
           calls on later statements are recognized. */
        char *semisplit = cv_split_semicolons(src);
        free(src);
        src = semisplit;
        char *pp = pp_preprocess(src, in_path);
        free(src);
        char *ctrl = gas_expand_control(pp);
        free(pp);
        src = ctrl;
        const char *pp_dump = getenv("AS_PP_OUT");
        if (pp_dump != NULL) {
            FILE *df = fopen(pp_dump, "w");
            if (df != NULL) {
                fputs(src, df);
                fclose(df);
            }
        }
    }

    init_secs();
    char *copy1 = xstrdup(src);
    cur_pass = 1;
    reset_secs_for_pass();
    process_source(copy1);
    free(copy1);

    cur_pass = 2;
    if (opt_riscv) {
        /* RISC-V long-branch expansion is size-changing: repeat pass 2
         * (on a fresh copy, since process_source edits its buffer) until
         * no branch decision flips. */
        for (int iter = 0; iter < 12; iter++) {
            rv_layout_changed = 0;
            reset_secs_for_pass();
            char *copy2 = xstrdup(src);
            process_source(copy2);
            free(copy2);
            if (!rv_layout_changed) break;
            if (nllbl2 > 0U) {
                free(llbls);
                llbls = llbls2;
                nllbl = nllbl2;
                cap_llbl = cap_llbl2;
                llbls2 = NULL;
                nllbl2 = 0;
                cap_llbl2 = 0;
            }
        }
    } else {
        /* x86 short-branch relaxation and expression-sized .skip/.fill
           depend on label offsets; iterate pass 2 until layout stabilises. */
        uint64_t prev_sig = layout_signature();
        for (int iter = 0; iter < 200; iter++) {
            x86_relax_iter = iter;
            snapshot_prev_layout();
            reset_secs_for_pass();
            char *copy2 = xstrdup(src);
            process_source(copy2);
            free(copy2);
            uint64_t sig = layout_signature();
            if (sig == prev_sig) break;
            prev_sig = sig;
        }
    }
    free(src);

    if (opt_riscv) {
        /* GAS pads executable sections to their alignment at EOF
         * (nops in .text); kern-pipe .text sections end 16-aligned. */
        for (int i = 0; i < SEC_COUNT; i++) {
            if ((secs[i].sh_flags & SHF_EXECINSTR) != 0U &&
                secs[i].sh_align > 1U && secs[i].len > 0U) {
                cur_sec = i;
                emit_align(secs[i].sh_align);
            }
        }
        cur_sec = SEC_TEXT;
    }

    write_elf_obj(opt_out);
    return 0;
}
