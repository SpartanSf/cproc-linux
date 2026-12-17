/*
 * Self-contained minimal GNU-compatible ELF linker (x86-64 / i386) for
 * the Linux kernel build.  Supports:
 *   -r relocatable links, ELF32/ELF64 objects, normal and GNU thin archives,
 *   --whole-archive / --start-group / archive symbol extraction,
 *   linker scripts (SECTIONS, PHDRS, ENTRY, PROVIDE, VERSION, ASSERT,
 *   assignments, KEEP/SORT patterns, dotted location counters),
 *   ET_EXEC and ET_DYN (-shared/-pie), -shared dynamic sections
 *   (.dynsym/.dynstr/.hash/.gnu.hash/.gnu.version/.gnu.version_d/.dynamic),
 *   --build-id=sha1, --emit-relocs, --strip-debug, --no-undefined,
 *   -Bsymbolic, -soname, -z max-page-size= / noexecstack, --orphan-handling.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define EI_NIDENT 16
#define ELFCLASS32 1
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define ET_REL 1
#define ET_EXEC 2
#define ET_DYN 3
#define EM_386 3
#define EM_X86_64 62

#define SHT_NULL 0
#define SHT_PROGBITS 1
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHT_HASH 5
#define SHT_DYNAMIC 6
#define SHT_NOTE 7
#define SHT_NOBITS 8
#define SHT_REL 9
#define SHT_DYNSYM 11
#define SHT_GROUP 17
#define SHT_GNU_HASH 0x6ffffff6
#define SHT_GNU_VERDEF 0x6ffffffd
#define SHT_GNU_VERSYM 0x6fffffff

#define SHF_WRITE 0x1
#define SHF_ALLOC 0x2
#define SHF_EXECINSTR 0x4
#define SHF_INFO_LINK 0x40
#define SHF_STRINGS 0x20
#define SHF_MERGE 0x10

#define SHN_UNDEF 0
#define SHN_ABS 0xfff1
#define SHN_COMMON 0xfff2

#define STB_LOCAL 0
#define STB_GLOBAL 1
#define STB_WEAK 2
#define STB_GNU_UNIQUE 10
#define STT_NOTYPE 0
#define STT_OBJECT 1
#define STT_FUNC 2
#define STT_SECTION 3
#define STT_FILE 4

#define R_386_NONE 0
#define R_386_32 1
#define R_386_PC32 2
#define R_386_PLT32 4
#define R_386_GOTOFF 9
#define R_386_GOTPC 10
#define R_386_16 20
#define R_386_PC16 21
#define R_386_8 22
#define R_386_PC8 23

#define R_X86_64_NONE 0
#define R_X86_64_64 1
#define R_X86_64_PC32 2
#define R_X86_64_GOT32 3
#define R_X86_64_PLT32 4
#define R_X86_64_GOTPCREL 9
#define R_X86_64_32 10
#define R_X86_64_32S 11
#define R_X86_64_16 12
#define R_X86_64_PC16 13
#define R_X86_64_8 14
#define R_X86_64_PC8 15
#define R_X86_64_PC64 24
#define R_X86_64_GOTPCRELX 41
#define R_X86_64_REX_GOTPCRELX 42

static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) { fprintf(stderr, "ld: out of memory\n"); exit(1); } return p; }
static void *xcalloc(size_t n, size_t s) { void *p = calloc(n ? n : 1, s ? s : 1); if (!p) { fprintf(stderr, "ld: out of memory\n"); exit(1); } return p; }
static void *xrealloc(void *p, size_t n) { p = realloc(p, n ? n : 1); if (!p) { fprintf(stderr, "ld: out of memory\n"); exit(1); } return p; }
static char *xstrdup(const char *s) { size_t n = strlen(s) + 1; char *d = xmalloc(n); memcpy(d, s, n); return d; }
static char *xstrndup(const char *s, size_t n) { char *d = xmalloc(n + 1); memcpy(d, s, n); d[n] = 0; return d; }
static void die(const char *msg) { fprintf(stderr, "ld: %s\n", msg); exit(1); }

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }
static uint64_t align_up(uint64_t v, uint64_t a) { if (a < 1) a = 1; return (v + a - 1) & ~(a - 1); }

static uint8_t *read_file(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 8192, n = 0;
    uint8_t *buf = xmalloc(cap);
    for (;;) {
        if (n == cap) { cap *= 2; buf = xrealloc(buf, cap); }
        ssize_t r = read(fd, buf + n, cap - n);
        if (r < 0) { if (errno == EINTR) continue; close(fd); free(buf); return NULL; }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    *len = n;
    return buf;
}

/* ---------------- SHA-1 for --build-id ---------------- */
struct sha1 { uint32_t h[5]; uint64_t len; uint8_t buf[64]; size_t blen; };
static uint32_t rol32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
static void sha1_block(struct sha1 *s, const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) | ((uint32_t)p[i*4+2] << 8) | p[i*4+3];
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
static void sha1_init(struct sha1 *s) {
    s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE;
    s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0; s->len = 0; s->blen = 0;
}
static void sha1_update(struct sha1 *s, const uint8_t *d, size_t n) {
    s->len += n;
    while (n) {
        size_t take = 64 - s->blen; if (take > n) take = n;
        memcpy(s->buf + s->blen, d, take); s->blen += take; d += take; n -= take;
        if (s->blen == 64) { sha1_block(s, s->buf); s->blen = 0; }
    }
}
static void sha1_final(struct sha1 *s, uint8_t out[20]) {
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80; sha1_update(s, &pad, 1);
    uint8_t z = 0; while (s->blen != 56) sha1_update(s, &z, 1);
    uint8_t be[8];
    for (int i = 0; i < 8; i++) be[i] = (uint8_t)(bits >> (56 - i * 8));
    sha1_update(s, be, 8);
    for (int i = 0; i < 5; i++) { out[i*4] = (uint8_t)(s->h[i] >> 24); out[i*4+1] = (uint8_t)(s->h[i] >> 16); out[i*4+2] = (uint8_t)(s->h[i] >> 8); out[i*4+3] = (uint8_t)s->h[i]; }
}
static uint32_t elf_hash(const char *name) {
    uint32_t h = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        h = (h << 4) + *p;
        uint32_t g = h & 0xf0000000U;
        if (g) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}
static uint32_t gnu_hash(const char *name) {
    uint32_t h = 5381;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        h = h * 33 + *p;
    return h;
}

/* ---------------- Forward structs ---------------- */
typedef struct Expr Expr;
typedef struct OutSec OutSec;
typedef struct Obj Obj;
typedef struct PhdrDef PhdrDef;
typedef struct VersionNode VersionNode;
typedef struct Script Script;
typedef struct Archive Archive;
typedef struct InSec InSec;
typedef struct Gsym Gsym;

/* ---------------- Expressions ---------------- */
enum expr_kind { E_NUM, E_STR, E_SYM, E_DOT, E_UNARY, E_BIN, E_TERN, E_CALL };
struct Expr {
    int kind;
    uint64_t num;
    char *str;
    int op;
    Expr *a, *b, *c;
    Expr **args;
    int nargs;
};

/* ---------------- Output sections / actions ---------------- */
struct Pattern { char *glob; };
enum act_kind { A_ASSIGN, A_PATTERNS, A_DATA, A_CONSTRUCTORS };
struct Action {
    int kind;
    /* A_ASSIGN */
    char *lhs;
    int op;                 /* 0:= 1:+= 2:-= 3:*= ... */
    Expr *expr;
    /* A_PATTERNS */
    struct Pattern *pats;
    int npats;
    int sort_mode;          /* 0 none, 1 by name, 2 by align */
    int keep;
    /* A_DATA */
    int data_size;
    uint64_t data_off;
    uint64_t data_val;
};

struct OutSec {
    char *name;
    int index;
    int discard;
    int omit;
    int matched;            /* input sections matched */
    int has_type;
    uint32_t type;
    uint64_t flags;
    uint64_t vaddr, lma, size, align;
    int has_lma;
    Expr *addr_expr, *at_expr, *pre_align_expr;
    int type_info, type_noload;
    Expr *fill_expr;
    int fill_byte;
    char *phdr_names[8]; int nphdr_names;
    int phdr_idx[8]; int nphdr;
    struct Action *acts; int nacts, capacts;
    uint8_t *buf; size_t bufsz;
    uint32_t entsize;
    uint32_t sh_link, sh_info;
    uint64_t file_off;
    int synth_kind;         /* 0 none; 1 hash;2 gnuhash;3 dynsym;4 dynstr;5 versym;6 verdef;7 dynamic;8 buildid;9 eh_frame_hdr */
    int is_reloc_sec;
    int reloc_target;
    uint32_t shstr_off;
    int sec_sym_index;
    int is_script_sec;
    int order;
};

enum item_kind { IT_ASSIGN, IT_OUTSEC, IT_ASSERT, IT_DISCARD, IT_PROVIDE };
struct SectItem {
    int kind;
    char *lhs;
    int op;
    Expr *expr;
    OutSec *sec;
    Expr *assert_cond;
    char *assert_msg;
    int provide;
    int provide_hidden;
};

struct PhdrDef {
    char *name;
    uint32_t type;
    Expr *flags_expr;
    uint32_t flags;
    int filehdr;
    int phdrs_flag;
    int index;
};

struct VersionNode {
    char *name;
    char **globals; int nglobals, capglobals;
    int has_local_star;
};

struct Script {
    char *path;
    PhdrDef *phdrs; int nphdrs, capphdrs;
    struct SectItem *items; int nitems, capitems;
    struct SectItem *globals; int nglobals, capglobals;
    Expr **asserts; char **assert_msgs; int nasserts, capasserts;
    VersionNode *vnodes; int nvnodes, capvnodes;
    char *entry;
    int has_version;
};

/* ---------------- Input objects ---------------- */
struct InSec {
    char *name;
    uint32_t type;
    uint64_t flags, addr, offset, size, align, entsize;
    uint32_t link, info;
    int idx;
    int placed;             /* 0 unplaced, 1 placed, -1 discarded */
    OutSec *out;
    uint64_t out_off;
    int is_synth;
    uint8_t *extra_data;
    int synth_kind;
};

struct InSym {
    char *name;
    uint64_t value, size;
    uint8_t info, other;
    uint16_t shndx;
    int gsym;
    int out_sym;
};

struct Obj {
    char *name;
    uint8_t *data;
    size_t len;
    int is64;
    uint16_t machine;
    InSec *secs; int nsec;
    struct InSym *syms; int nsym;
    uint32_t symtab_sec, strtab_sec;
    uint64_t symtab_off, symtab_size, symtab_entsize;
    const char *strtab; size_t strtab_len;
    int is_synth;
    int *sym_map;           /* input sym index -> output sym index */
    int included;
    int order;
};

/* ---------------- Global symbols ---------------- */
enum gsym_state { G_UNDEF = 0, G_DEF, G_COMMON };
struct Gsym {
    char *name;
    int state;
    uint8_t bind, type, other;
    uint64_t size, align;
    int obj_idx;
    uint32_t sec_idx;
    uint64_t value;
    int order;
    int strong_ref, weak_ref;
    int is_script;
    OutSec *script_sec;
    uint64_t script_val;
    int script_abs;
    int common_placed;
    OutSec *common_sec;
    uint64_t common_off;
    uint64_t resolved;
    OutSec *resolved_sec;
    int out_sym_idx;
    int drop;
};

struct SymMapEntry { char *name; int idx; };
static struct SymMapEntry *ghash = NULL;
static size_t ghash_cap = 0, ghash_used = 0;
static Gsym *gsyms = NULL; static int ngsyms = 0, capgsyms = 0;

static uint64_t str_hash(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) { h ^= *p; h *= 1099511628211ULL; }
    return h;
}
static void ghash_init(void) {
    ghash_cap = 1u << 17;
    ghash = xcalloc(ghash_cap, sizeof(*ghash));
}
static void ghash_grow(void) {
    size_t oldcap = ghash_cap; struct SymMapEntry *old = ghash;
    ghash_cap *= 2; ghash = xcalloc(ghash_cap, sizeof(*ghash)); ghash_used = 0;
    for (size_t i = 0; i < oldcap; i++) {
        if (old[i].name) {
            size_t h = str_hash(old[i].name) & (ghash_cap - 1);
            while (ghash[h].name) h = (h + 1) & (ghash_cap - 1);
            ghash[h] = old[i]; ghash_used++;
        }
    }
    free(old);
}
static int ghash_find(const char *name) {
    size_t h = str_hash(name) & (ghash_cap - 1);
    while (ghash[h].name) {
        if (strcmp(ghash[h].name, name) == 0) return ghash[h].idx;
        h = (h + 1) & (ghash_cap - 1);
    }
    return -1;
}
static void ghash_put(const char *name, int idx) {
    if (ghash_used * 2 >= ghash_cap) ghash_grow();
    size_t h = str_hash(name) & (ghash_cap - 1);
    while (ghash[h].name) {
        if (strcmp(ghash[h].name, name) == 0) { ghash[h].idx = idx; return; }
        h = (h + 1) & (ghash_cap - 1);
    }
    ghash[h].name = (char *)name; ghash[h].idx = idx; ghash_used++;
}
static int find_or_add_gsym(const char *name) {
    int i = ghash_find(name);
    if (i >= 0) return i;
    if (ngsyms == capgsyms) { capgsyms = capgsyms ? capgsyms * 2 : 4096; gsyms = xrealloc(gsyms, (size_t)capgsyms * sizeof(Gsym)); }
    i = ngsyms++;
    memset(&gsyms[i], 0, sizeof(Gsym));
    gsyms[i].name = (char *)name; /* name owned by obj/script; ensure persistent */
    gsyms[i].state = G_UNDEF;
    gsyms[i].bind = STB_GLOBAL;
    gsyms[i].obj_idx = -1;
    gsyms[i].order = i;
    gsyms[i].out_sym_idx = -1;
    ghash_put(gsyms[i].name, i);
    return i;
}

/* ---------------- globals / options ---------------- */
static Obj **objs = NULL; static int nobjs = 0, capobjs = 0;
static OutSec **outsecs = NULL; static int noutsecs = 0, capoutsecs = 0;
OutSec **content_list; int ncontent_list;
static Script *script = NULL;
static int opt_r = 0, opt_shared = 0, opt_pie = 0, opt_64 = 1;
static int opt_noexecstack = 0, opt_strip_debug = 0, opt_emit_relocs = 0;
static int opt_no_undefined = 0, opt_bsymbolic = 0, opt_build_id = 0;
static int opt_eh_frame_hdr = 0, opt_hash_gnu = 0, opt_hash_sysv = 0;
static uint64_t opt_max_page = 0x1000;
static char *opt_out = "a.out";
static char *opt_soname = NULL;
static char *opt_entry = NULL;
static int opt_orphan_warn = 0;
static char *opt_script_path = NULL;

/* archive structures */
struct ArMember { char *name; char *resolved_path; uint8_t *data; size_t size; int loaded; int included; };
struct Archive { char *path; int thin; uint8_t *file; size_t len; struct ArMember *mems; int nmem; };
static struct Archive **archives = NULL; static int narchives = 0, caparchives = 0;

/* script symbol table */
struct Ssym { char *name; int has_val; uint64_t val; OutSec *sec; int defined; int is_global; };
static struct Ssym *ssyms = NULL; static int nssyms = 0, capssyms = 0;
static int ssym_find(const char *name) {
    for (int i = 0; i < nssyms; i++) if (strcmp(ssyms[i].name, name) == 0) return i;
    return -1;
}
static struct Ssym *ssym_get_or_add(const char *name) {
    int i = ssym_find(name);
    if (i >= 0) return &ssyms[i];
    if (nssyms == capssyms) { capssyms = capssyms ? capssyms * 2 : 64; ssyms = xrealloc(ssyms, (size_t)capssyms * sizeof(*ssyms)); }
    i = nssyms++;
    memset(&ssyms[i], 0, sizeof(ssyms[i]));
    ssyms[i].name = xstrdup(name);
    return &ssyms[i];
}
static void ssym_set(const char *name, uint64_t val, OutSec *sec) {
    struct Ssym *s = ssym_get_or_add(name);
    s->has_val = 1; s->val = val; s->sec = sec; s->defined = 1;
}
static int ssym_lookup(const char *name, uint64_t *val, OutSec **sec) {
    int i = ssym_find(name);
    if (i < 0 || !ssyms[i].has_val) return 0;
    if (val) *val = ssyms[i].val;
    if (sec) *sec = ssyms[i].sec;
    return 1;
}

/* outsec lookup by name */
static OutSec *find_outsec(const char *name) {
    for (int i = 0; i < noutsecs; i++)
        if (outsecs[i]->name && strcmp(outsecs[i]->name, name) == 0) return outsecs[i];
    return NULL;
}
static void add_outsec_ptr(OutSec *s) {
    if (noutsecs == capoutsecs) { capoutsecs = capoutsecs ? capoutsecs * 2 : 64; outsecs = xrealloc(outsecs, (size_t)capoutsecs * sizeof(OutSec *)); }
    outsecs[noutsecs] = s; s->order = noutsecs; noutsecs++;
}

/* ---------------- glob matcher ---------------- */
static int glob_match(const char *pat, const char *str) {
    const char *p = pat, *s = str;
    const char *star = NULL, *ss = NULL;
    while (*s) {
        if (*p == '*') { star = p++; ss = s; continue; }
        if (*p == '?' || *p == *s) { p++; s++; continue; }
        if (*p == '[') {
            const char *q = p + 1; int neg = 0, matched = 0;
            if (*q == '!' || *q == '^') { neg = 1; q++; }
            while (*q && *q != ']') {
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    if (*s >= q[0] && *s <= q[2]) matched = 1;
                    q += 3;
                } else {
                    if (*s == *q) matched = 1;
                    q++;
                }
            }
            if (*q == ']') {
                if (matched != neg) { p = q + 1; s++; continue; }
            }
        }
        if (star) { p = star + 1; s = ++ss; continue; }
        return 0;
    }
    while (*p == '*') p++;
    return *p == 0;
}

/* ================= Expression / script parser ================= */
struct SP { const char *s; size_t pos, len; const char *path; };

static void sp_err(struct SP *p, const char *msg) {
    fprintf(stderr, "ld: %s:%zu: %s\n", p->path ? p->path : "<script>", p->pos, msg);
    exit(1);
}
static void skip_ws(struct SP *p) {
    for (;;) {
        while (p->pos < p->len && isspace((unsigned char)p->s[p->pos])) p->pos++;
        if (p->pos + 1 < p->len && p->s[p->pos] == '/' && p->s[p->pos + 1] == '*') {
            p->pos += 2;
            while (p->pos + 1 < p->len && !(p->s[p->pos] == '*' && p->s[p->pos + 1] == '/')) p->pos++;
            if (p->pos + 1 < p->len) p->pos += 2;
            continue;
        }
        break;
    }
}
static int ident_char(int c) { return isalnum((unsigned char)c) || c == '_' || c == '.' || c == '$'; }
static char *read_ident(struct SP *p) {
    skip_ws(p);
    if (p->pos >= p->len) sp_err(p, "unexpected end of script");
    if (p->pos + 9 <= p->len && strncmp(p->s + p->pos, "/DISCARD/", 9) == 0) {
        p->pos += 9; return xstrdup("/DISCARD/");
    }
    if (p->s[p->pos] == '.' && (p->pos + 1 >= p->len || !ident_char((unsigned char)p->s[p->pos + 1]))) {
        p->pos++; return xstrdup(".");
    }
    if (p->s[p->pos] == '/') {
        size_t st = p->pos; p->pos++;
        while (p->pos < p->len && ident_char((unsigned char)p->s[p->pos])) p->pos++;
        return xstrndup(p->s + st, p->pos - st);
    }
    if (!(isalpha((unsigned char)p->s[p->pos]) || p->s[p->pos] == '_' || p->s[p->pos] == '.' || p->s[p->pos] == '$'))
        sp_err(p, "expected identifier");
    size_t st = p->pos;
    while (p->pos < p->len && ident_char((unsigned char)p->s[p->pos])) p->pos++;
    return xstrndup(p->s + st, p->pos - st);
}
static int peek_kw(struct SP *p, const char *kw) {
    size_t save = p->pos;
    skip_ws(p);
    size_t n = strlen(kw);
    int ok = p->pos + n <= p->len && strncmp(p->s + p->pos, kw, n) == 0 &&
             (p->pos + n == p->len || !ident_char((unsigned char)p->s[p->pos + n]));
    p->pos = save;
    return ok;
}
static int try_kw(struct SP *p, const char *kw) {
    if (!peek_kw(p, kw)) return 0;
    skip_ws(p); p->pos += strlen(kw); return 1;
}
static void expect_ch(struct SP *p, char c) {
    skip_ws(p);
    if (p->pos >= p->len || p->s[p->pos] != c) {
        char msg[64]; snprintf(msg, sizeof msg, "expected '%c'", c); sp_err(p, msg);
    }
    p->pos++;
}
static int peek_ch(struct SP *p) { skip_ws(p); return p->pos < p->len ? (unsigned char)p->s[p->pos] : -1; }
static int accept_ch(struct SP *p, char c) { skip_ws(p); if (p->pos < p->len && p->s[p->pos] == c) { p->pos++; return 1; } return 0; }
static char *parse_string(struct SP *p) {
    skip_ws(p);
    if (p->pos >= p->len || p->s[p->pos] != '"') sp_err(p, "expected string");
    p->pos++;
    size_t cap = 64, n = 0; char *b = xmalloc(cap);
    while (p->pos < p->len && p->s[p->pos] != '"') {
        char c = p->s[p->pos++];
        if (c == '\\' && p->pos < p->len) c = p->s[p->pos++];
        if (n + 2 > cap) { cap *= 2; b = xrealloc(b, cap); }
        b[n++] = c;
    }
    if (p->pos >= p->len) sp_err(p, "unterminated string");
    p->pos++;
    b[n] = 0; return b;
}

static Expr *expr_new(int kind) { Expr *e = xcalloc(1, sizeof(*e)); e->kind = kind; return e; }

static Expr *parse_expr(struct SP *p);

static Expr *parse_primary(struct SP *p) {
    skip_ws(p);
    if (p->pos >= p->len) sp_err(p, "expected expression");
    char c = p->s[p->pos];
    if (c == '(') {
        p->pos++; Expr *e = parse_expr(p); expect_ch(p, ')'); return e;
    }
    if (c == '"') { Expr *e = expr_new(E_STR); e->str = parse_string(p); return e; }
    if (isdigit((unsigned char)c)) {
        char *end = NULL;
        uint64_t v = strtoull(p->s + p->pos, &end, 0);
        if (end == p->s + p->pos) sp_err(p, "bad number");
        p->pos = (size_t)(end - p->s);
        Expr *e = expr_new(E_NUM); e->num = v; return e;
    }
    if (isalpha((unsigned char)c) || c == '_' || c == '$' || c == '.') {
        char *name = read_ident(p);
        if (strcmp(name, ".") == 0) { Expr *e = expr_new(E_DOT); free(name); return e; }
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '(') {
            p->pos++;
            Expr *e = expr_new(E_CALL); e->str = name;
            Expr **args = NULL; int nargs = 0, cap = 0;
            skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] != ')') {
                for (;;) {
                    Expr *a = parse_expr(p);
                    if (nargs == cap) { cap = cap ? cap * 2 : 4; args = xrealloc(args, (size_t)cap * sizeof(Expr *)); }
                    args[nargs++] = a;
                    if (accept_ch(p, ',')) continue;
                    break;
                }
            }
            expect_ch(p, ')');
            e->args = args; e->nargs = nargs; return e;
        }
        Expr *e = expr_new(E_SYM); e->str = name; return e;
    }
    sp_err(p, "unexpected character in expression");
    return NULL;
}
static Expr *parse_unary(struct SP *p) {
    skip_ws(p);
    if (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == '-' || c == '~' || c == '!' || c == '+') {
            p->pos++;
            Expr *e = expr_new(E_UNARY); e->op = c; e->a = parse_unary(p); return e;
        }
    }
    return parse_primary(p);
}
static int bin_op_at(struct SP *p, int *op, int *len) {
    skip_ws(p);
    if (p->pos >= p->len) return 0;
    const char *s = p->s + p->pos; size_t rem = p->len - p->pos;
    static const char *ops[] = { "||", "&&", "==", "!=", "<=", ">=", "<<", ">>", "+", "-", "*", "/", "%", "&", "|", "^", "<", ">", NULL };
    for (int i = 0; ops[i]; i++) {
        size_t n = strlen(ops[i]);
        if (rem >= n && strncmp(s, ops[i], n) == 0) {
            /* don't mistake = after etc, but assignment not in expr */
            *op = i; *len = (int)n; return 1;
        }
    }
    return 0;
}
static int op_prec(int op) {
    switch (op) {
    case 0: return 1; /* || */
    case 1: return 2; /* && */
    case 15: return 3; /* | */
    case 16: return 4; /* ^ */
    case 13: return 5; /* & */
    case 2: case 3: return 6; /* == != */
    case 4: case 5: case 17: case 18: return 7; /* <= >= < > */
    case 6: case 7: return 8; /* << >> */
    case 8: case 9: return 9; /* + - */
    case 10: case 11: case 12: return 10; /* * / % */
    default: return 0;
    }
}
static Expr *parse_bin(struct SP *p, int minprec) {
    Expr *lhs = parse_unary(p);
    for (;;) {
        int op, len;
        if (!bin_op_at(p, &op, &len)) break;
        int pr = op_prec(op);
        if (pr < minprec) break;
        p->pos += len;
        Expr *rhs = parse_bin(p, pr + 1);
        Expr *e = expr_new(E_BIN); e->op = op; e->a = lhs; e->b = rhs; lhs = e;
    }
    return lhs;
}
static Expr *parse_expr(struct SP *p) {
    Expr *e = parse_bin(p, 1);
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '?') {
        p->pos++;
        Expr *t = parse_expr(p);
        expect_ch(p, ':');
        Expr *f = parse_expr(p);
        Expr *c = expr_new(E_TERN); c->a = e; c->b = t; c->c = f; return c;
    }
    return e;
}

/* expression evaluation context */
struct EvalCtx {
    uint64_t dot;
    int after_layout;
    int unresolved;
    uint64_t sizeof_headers;
};

static int eval_expr(Expr *e, struct EvalCtx *ctx, uint64_t *out);

static int eval_call(Expr *e, struct EvalCtx *ctx, uint64_t *out) {
    const char *fn = e->str;
    if (strcmp(fn, "ALIGN") == 0) {
        if (e->nargs == 1) {
            uint64_t a; if (!eval_expr(e->args[0], ctx, &a)) return 0;
            *out = align_up(ctx->dot, a); return 1;
        } else if (e->nargs == 2) {
            uint64_t v, a;
            if (!eval_expr(e->args[0], ctx, &v) || !eval_expr(e->args[1], ctx, &a)) return 0;
            *out = align_up(v, a); return 1;
        }
        ctx->unresolved = 1; return 0;
    }
    if (strcmp(fn, "ADDR") == 0) {
        if (e->nargs != 1 || e->args[0]->kind != E_SYM) { ctx->unresolved = 1; return 0; }
        OutSec *s = find_outsec(e->args[0]->str);
        if (!s) { ctx->unresolved = 1; return 0; }
        *out = s->vaddr; return 1;
    }
    if (strcmp(fn, "SIZEOF") == 0) {
        if (e->nargs != 1 || e->args[0]->kind != E_SYM) { ctx->unresolved = 1; return 0; }
        OutSec *s = find_outsec(e->args[0]->str);
        *out = (s && !s->omit) ? s->size : 0; return 1;
    }
    if (strcmp(fn, "ABSOLUTE") == 0 || strcmp(fn, "CONSTANT") == 0) {
        if (e->nargs != 1) { ctx->unresolved = 1; return 0; }
        return eval_expr(e->args[0], ctx, out);
    }
    if (strcmp(fn, "MAX") == 0 || strcmp(fn, "MIN") == 0) {
        uint64_t a, b; if (e->nargs != 2 || !eval_expr(e->args[0], ctx, &a) || !eval_expr(e->args[1], ctx, &b)) return 0;
        *out = strcmp(fn, "MAX") == 0 ? (a > b ? a : b) : (a < b ? a : b); return 1;
    }
    if (strcmp(fn, "DEFINED") == 0) {
        if (e->nargs != 1 || e->args[0]->kind != E_SYM) { ctx->unresolved = 1; return 0; }
        uint64_t v; int gi = ghash_find(e->args[0]->str);
        *out = (ssym_lookup(e->args[0]->str, &v, NULL) || (gi >= 0 && gsyms[gi].state != G_UNDEF)) ? 1 : 0;
        return 1;
    }
    fprintf(stderr, "ld: unsupported linker script function '%s'\n", fn);
    exit(1);
}

static int eval_expr(Expr *e, struct EvalCtx *ctx, uint64_t *out) {
    if (!e) { ctx->unresolved = 1; return 0; }
    switch (e->kind) {
    case E_NUM: *out = e->num; return 1;
    case E_DOT: *out = ctx->dot; return 1;
    case E_STR: *out = 0; return 1;
    case E_SYM: {
        if (strcmp(e->str, "SIZEOF_HEADERS") == 0 && ctx->sizeof_headers) { *out = ctx->sizeof_headers; return 1; }
        uint64_t v; OutSec *sec;
        if (ssym_lookup(e->str, &v, &sec)) { *out = v; return 1; }
        int gi = ghash_find(e->str);
        if (gi >= 0) {
            Gsym *g = &gsyms[gi];
            if (g->state != G_UNDEF) {
                if (g->state == G_DEF && g->sec_idx == SHN_ABS) { *out = g->value; return 1; }
                if (g->resolved_sec || g->is_script) { *out = g->resolved; return 1; }
            }
        }
        ctx->unresolved = 1;
        return 0;
    }
    case E_UNARY: {
        uint64_t v; if (!eval_expr(e->a, ctx, &v)) return 0;
        if (e->op == '-') *out = (uint64_t)(-(int64_t)v);
        else if (e->op == '~') *out = ~v;
        else if (e->op == '!') *out = !v;
        else *out = v;
        return 1;
    }
    case E_BIN: {
        uint64_t a, b; if (!eval_expr(e->a, ctx, &a) || !eval_expr(e->b, ctx, &b)) return 0;
        switch (e->op) {
        case 0: *out = a || b; break;
        case 1: *out = a && b; break;
        case 2: *out = a == b; break;
        case 3: *out = a != b; break;
        case 4: *out = (int64_t)a <= (int64_t)b; break;
        case 5: *out = (int64_t)a >= (int64_t)b; break;
        case 6: *out = a << b; break;
        case 7: *out = a >> b; break;
        case 8: *out = a + b; break;
        case 9: *out = a - b; break;
        case 10: *out = a * b; break;
        case 11: *out = a / (b ? b : 1); break;
        case 12: *out = a % (b ? b : 1); break;
        case 13: *out = a & b; break;
        case 15: *out = a | b; break;
        case 16: *out = a ^ b; break;
        case 17: *out = (int64_t)a < (int64_t)b; break;
        case 18: *out = (int64_t)a > (int64_t)b; break;
        default: *out = 0; break;
        }
        return 1;
    }
    case E_TERN: {
        uint64_t c; if (!eval_expr(e->a, ctx, &c)) return 0;
        return eval_expr(c ? e->b : e->c, ctx, out);
    }
    case E_CALL: return eval_call(e, ctx, out);
    }
    return 0;
}

/* Parse input section pattern group after optional '*'/'(' handled. */
static void action_add_pat(struct Action *a, const char *glob) {
    a->pats = xrealloc(a->pats, (size_t)(a->npats + 1) * sizeof(*a->pats));
    a->pats[a->npats++].glob = xstrdup(glob);
}
static void parse_input_spec(struct SP *p, OutSec *sec);

static void parse_pattern_group_body(struct SP *p, OutSec *sec, int sort_mode) {
    /* We are inside the '(' after '*(' or a SORT wrapper. */
    struct Action act;
    memset(&act, 0, sizeof act);
    act.kind = A_PATTERNS; act.sort_mode = sort_mode;
    for (;;) {
        skip_ws(p);
        if (p->pos >= p->len) sp_err(p, "unterminated section pattern");
        if (p->s[p->pos] == ')') break;
        if (peek_kw(p, "SORT") || peek_kw(p, "SORT_BY_NAME") || peek_kw(p, "SORT_BY_ALIGNMENT")) {
            int sm = 1;
            if (try_kw(p, "SORT_BY_ALIGNMENT")) sm = 2;
            else if (try_kw(p, "SORT_BY_NAME")) sm = 1;
            else { try_kw(p, "SORT"); sm = 1; }
            expect_ch(p, '(');
            parse_pattern_group_body(p, sec, sm);
            expect_ch(p, ')');
            continue;
        }
        if (peek_kw(p, "KEEP")) {
            try_kw(p, "KEEP"); expect_ch(p, '(');
            parse_pattern_group_body(p, sec, sort_mode);
            expect_ch(p, ')');
            continue;
        }
        /* raw pattern token until whitespace or ')' */
        size_t st = p->pos;
        while (p->pos < p->len && !isspace((unsigned char)p->s[p->pos]) && p->s[p->pos] != ')' && p->s[p->pos] != '(') p->pos++;
        if (p->pos == st) sp_err(p, "empty section pattern");
        char *pat = xstrndup(p->s + st, p->pos - st);
        action_add_pat(&act, pat);
        free(pat);
    }
    if (act.npats == 0) { free(act.pats); return; }
    if (sec->nacts == sec->capacts) { sec->capacts = sec->capacts ? sec->capacts * 2 : 16; sec->acts = xrealloc(sec->acts, (size_t)sec->capacts * sizeof(struct Action)); }
    sec->acts[sec->nacts++] = act;
}

static void parse_input_spec(struct SP *p, OutSec *sec) {
    skip_ws(p);
    if (peek_kw(p, "KEEP")) {
        try_kw(p, "KEEP"); expect_ch(p, '(');
        parse_input_spec(p, sec);
        expect_ch(p, ')');
        return;
    }
    if (peek_kw(p, "SORT") || peek_kw(p, "SORT_BY_NAME") || peek_kw(p, "SORT_BY_ALIGNMENT")) {
        int sm = 1;
        if (try_kw(p, "SORT_BY_ALIGNMENT")) sm = 2;
        else if (try_kw(p, "SORT_BY_NAME")) sm = 1;
        else { try_kw(p, "SORT"); sm = 1; }
        expect_ch(p, '(');
        skip_ws(p);
        if (peek_ch(p) == '*') {
            expect_ch(p, '*'); expect_ch(p, '(');
            parse_pattern_group_body(p, sec, sm);
            expect_ch(p, ')');
        } else {
            parse_pattern_group_body(p, sec, sm);
        }
        expect_ch(p, ')');
        return;
    }
    if (peek_ch(p) == '*') {
        expect_ch(p, '*'); expect_ch(p, '(');
        parse_pattern_group_body(p, sec, 0);
        expect_ch(p, ')');
        return;
    }
    sp_err(p, "unsupported input section pattern (expected '*(')");
}

/* Parse assignment head at current pos; returns 1 and sets lhs/op leaving pos after op. */
static int parse_assign_head(struct SP *p, char **lhs, int *op) {
    size_t save = p->pos;
    skip_ws(p);
    if (p->pos >= p->len) return 0;
    char c = p->s[p->pos];
    if (!(isalpha((unsigned char)c) || c == '_' || c == '.' || c == '$')) return 0;
    char *id = read_ident(p);
    skip_ws(p);
    if (p->pos >= p->len) { p->pos = save; free(id); return 0; }
    int o = -1; size_t adv = 0;
    if (p->s[p->pos] == '=' && (p->pos + 1 >= p->len || p->s[p->pos + 1] != '=')) { o = 0; adv = 1; }
    else if (p->pos + 1 < p->len && p->s[p->pos + 1] == '=') {
        char cc = p->s[p->pos];
        if (cc == '+') { o = 1; adv = 2; }
        else if (cc == '-') { o = 2; adv = 2; }
        else if (cc == '*') { o = 3; adv = 2; }
        else if (cc == '/') { o = 4; adv = 2; }
        else if (cc == '|') { o = 5; adv = 2; }
        else if (cc == '&') { o = 6; adv = 2; }
    }
    if (o < 0) { p->pos = save; free(id); return 0; }
    p->pos += adv;
    *lhs = id; *op = o;
    return 1;
}

static Expr *parse_expr_until_stmt(struct SP *p, char **out_lhs, int *out_op, int *is_assert) {
    *is_assert = 0;
    skip_ws(p);
    /* Recognize `. = ASSERT(cond, "msg")` (special non-assignment) */
    size_t save = p->pos;
    if (accept_ch(p, '.')) {
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '=' && (p->pos + 1 >= p->len || p->s[p->pos+1] != '=')) {
            p->pos++;
            skip_ws(p);
            if (try_kw(p, "ASSERT")) {
                p->pos = save;
                *is_assert = 1;
                return NULL;
            }
        }
    }
    p->pos = save;
    skip_ws(p);
    if (try_kw(p, "ASSERT")) { *is_assert = 1; return NULL; }
    p->pos = save;
    if (!parse_assign_head(p, out_lhs, out_op)) sp_err(p, "expected assignment");
    Expr *e = parse_expr(p);
    accept_ch(p, ';');
    return e;
}

/* Parse ASSERT(cond, "msg") after keyword consumed. */
static void parse_assert_call(struct SP *p, Expr **cond, char **msg) {
    expect_ch(p, '(');
    *cond = parse_expr(p);
    expect_ch(p, ',');
    *msg = parse_string(p);
    expect_ch(p, ')');
    accept_ch(p, ';');
}

static void add_global_assert(Script *s, Expr *cond, char *msg) {
    if (s->nasserts == s->capasserts) {
        s->capasserts = s->capasserts ? s->capasserts * 2 : 8;
        s->asserts = xrealloc(s->asserts, (size_t)s->capasserts * sizeof(Expr *));
        s->assert_msgs = xrealloc(s->assert_msgs, (size_t)s->capasserts * sizeof(char *));
    }
    s->asserts[s->nasserts] = cond; s->assert_msgs[s->nasserts] = msg; s->nasserts++;
}
static void add_item(Script *s, struct SectItem it) {
    if (s->nitems == s->capitems) { s->capitems = s->capitems ? s->capitems * 2 : 64; s->items = xrealloc(s->items, (size_t)s->capitems * sizeof(*s->items)); }
    s->items[s->nitems++] = it;
}
static void add_global_item(Script *s, struct SectItem it) {
    if (s->nglobals == s->capglobals) { s->capglobals = s->capglobals ? s->capglobals * 2 : 16; s->globals = xrealloc(s->globals, (size_t)s->capglobals * sizeof(*s->globals)); }
    s->globals[s->nglobals++] = it;
}

static uint32_t parse_phdr_type(struct SP *p) {
    skip_ws(p);
    if (p->pos < p->len && (isdigit((unsigned char)p->s[p->pos]))) {
        char *e = NULL; uint64_t v = strtoull(p->s + p->pos, &e, 0);
        p->pos = (size_t)(e - p->s); return (uint32_t)v;
    }
    char *name = read_ident(p);
    uint32_t t = 0;
    if (strcmp(name, "PT_NULL") == 0) t = 0;
    else if (strcmp(name, "PT_LOAD") == 0) t = 1;
    else if (strcmp(name, "PT_DYNAMIC") == 0) t = 2;
    else if (strcmp(name, "PT_INTERP") == 0) t = 3;
    else if (strcmp(name, "PT_NOTE") == 0) t = 4;
    else if (strcmp(name, "PT_SHLIB") == 0) t = 5;
    else if (strcmp(name, "PT_PHDR") == 0) t = 6;
    else if (strcmp(name, "PT_TLS") == 0) t = 7;
    else if (strcmp(name, "PT_GNU_EH_FRAME") == 0) t = 0x6474e550;
    else if (strcmp(name, "PT_GNU_STACK") == 0) t = 0x6474e551;
    else { fprintf(stderr, "ld: unknown program header type %s\n", name); exit(1); }
    free(name);
    return t;
}

static void parse_phdrs_block(struct SP *p, Script *s) {
    expect_ch(p, '{');
    for (;;) {
        skip_ws(p);
        if (accept_ch(p, '}')) break;
        if (accept_ch(p, ';')) continue;
        PhdrDef d; memset(&d, 0, sizeof d);
        d.name = read_ident(p);
        d.type = parse_phdr_type(p);
        d.flags = 0;
        for (;;) {
            skip_ws(p);
            if (accept_ch(p, ';')) break;
            if (accept_ch(p, '}')) { p->pos--; break; }
            if (try_kw(p, "FLAGS")) {
                expect_ch(p, '(');
                d.flags_expr = parse_expr(p);
                expect_ch(p, ')');
            } else if (try_kw(p, "FILEHDR")) {
                d.filehdr = 1;
            } else if (try_kw(p, "PHDRS")) {
                d.phdrs_flag = 1;
            } else if (try_kw(p, "AT")) {
                expect_ch(p, '('); Expr *tmp = parse_expr(p); (void)tmp; expect_ch(p, ')');
            } else {
                sp_err(p, "unsupported token in PHDRS");
            }
        }
        if (s->nphdrs == s->capphdrs) { s->capphdrs = s->capphdrs ? s->capphdrs * 2 : 8; s->phdrs = xrealloc(s->phdrs, (size_t)s->capphdrs * sizeof(PhdrDef)); }
        d.index = s->nphdrs;
        s->phdrs[s->nphdrs++] = d;
    }
}

static void parse_version_block(struct SP *p, Script *s) {
    expect_ch(p, '{');
    for (;;) {
        skip_ws(p);
        if (accept_ch(p, '}')) break;
        if (accept_ch(p, ';')) continue;
        VersionNode node; memset(&node, 0, sizeof node);
        node.name = read_ident(p);
        expect_ch(p, '{');
        int cur_global = -1;
        for (;;) {
            skip_ws(p);
            if (accept_ch(p, '}')) break;
            if (accept_ch(p, ';')) continue;
            if (try_kw(p, "global:") || try_kw(p, "global")) {
                if (peek_ch(p) == ':') accept_ch(p, ':');
                cur_global = 1; continue;
            }
            if (try_kw(p, "local:") || try_kw(p, "local")) {
                if (peek_ch(p) == ':') accept_ch(p, ':');
                cur_global = 0; continue;
            }
            skip_ws(p);
            if (p->pos >= p->len) sp_err(p, "unexpected end of VERSION block");
            if (p->s[p->pos] == ';' || p->s[p->pos] == '}') { p->pos++; continue; }
            size_t tst = p->pos;
            while (p->pos < p->len && !isspace((unsigned char)p->s[p->pos]) &&
                   p->s[p->pos] != ';' && p->s[p->pos] != '}') p->pos++;
            char *tok = xstrndup(p->s + tst, p->pos - tst);
            if (cur_global == 1) {
                if (node.nglobals == node.capglobals) { node.capglobals = node.capglobals ? node.capglobals * 2 : 8; node.globals = xrealloc(node.globals, (size_t)node.capglobals * sizeof(char *)); }
                node.globals[node.nglobals++] = tok;
            } else if (cur_global == 0) {
                if (strcmp(tok, "*") == 0) node.has_local_star = 1;
                free(tok);
            } else free(tok);
        }
        accept_ch(p, ';');
        if (s->nvnodes == s->capvnodes) { s->capvnodes = s->capvnodes ? s->capvnodes * 2 : 4; s->vnodes = xrealloc(s->vnodes, (size_t)s->capvnodes * sizeof(VersionNode)); }
        s->vnodes[s->nvnodes++] = node;
        s->has_version = 1;
    }
}

static void parse_sections_block(struct SP *p, Script *s) {
    expect_ch(p, '{');
    for (;;) {
        skip_ws(p);
        if (accept_ch(p, '}')) break;
        if (accept_ch(p, ';')) continue;
        /* special `. = ASSERT(...)` or `ASSERT(...)` */
        size_t save = p->pos;
        if (accept_ch(p, '.')) {
            skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] == '=' && (p->pos + 1 >= p->len || p->s[p->pos+1] != '=')) {
                p->pos++;
                skip_ws(p);
                if (try_kw(p, "ASSERT")) {
                    Expr *cond; char *msg; parse_assert_call(p, &cond, &msg);
                    add_global_assert(s, cond, msg); continue;
                }
            }
        }
        p->pos = save;
        if (try_kw(p, "ASSERT")) {
            Expr *cond; char *msg; parse_assert_call(p, &cond, &msg);
            add_global_assert(s, cond, msg); continue;
        }
        /* PROVIDE inside SECTIONS */
        if (try_kw(p, "PROVIDE") || try_kw(p, "PROVIDE_HIDDEN") || try_kw(p, "HIDDEN")) {
            expect_ch(p, '(');
            char *pname = read_ident(p);
            accept_ch(p, '=');
            Expr *pe = parse_expr(p);
            expect_ch(p, ')');
            accept_ch(p, ';');
            struct SectItem it; memset(&it, 0, sizeof it);
            it.kind = IT_ASSIGN; it.lhs = pname; it.op = 0; it.expr = pe; it.provide = 1;
            add_item(s, it);
            continue;
        }
        /* assignment or section */
        save = p->pos;
        char *lhs = NULL; int op = 0;
        if (parse_assign_head(p, &lhs, &op)) {
            Expr *e = parse_expr(p);
            accept_ch(p, ';');
            /* If `sym = ASSERT`? No, handled specially by GNU only with dot. */
            struct SectItem it; memset(&it, 0, sizeof it);
            it.kind = IT_ASSIGN; it.lhs = lhs; it.op = op; it.expr = e;
            add_item(s, it);
            continue;
        }
        p->pos = save;
        /* output section header */
        char *secname = read_ident(p);
        OutSec *sec = xcalloc(1, sizeof(OutSec));
        sec->name = secname;
        sec->discard = strcmp(secname, "/DISCARD/") == 0;
        /* optional header tokens before ':' */
        for (;;) {
            skip_ws(p);
            if (p->pos >= p->len) sp_err(p, "unexpected end in section header");
            if (p->s[p->pos] == ':') { p->pos++; break; }
            if (p->s[p->pos] == '(') {
                p->pos++;
                char *kw = read_ident(p);
                if (strcmp(kw, "INFO") == 0) sec->type_info = 1;
                else if (strcmp(kw, "NOLOAD") == 0) sec->type_noload = 1;
                free(kw);
                expect_ch(p, ')');
                continue;
            }
            if (peek_kw(p, "AT")) { try_kw(p, "AT"); expect_ch(p, '('); sec->at_expr = parse_expr(p); expect_ch(p, ')'); continue; }
            if (peek_kw(p, "ALIGN")) { try_kw(p, "ALIGN"); expect_ch(p, '('); sec->pre_align_expr = parse_expr(p); expect_ch(p, ')'); continue; }
            if (sec->addr_expr == NULL) { sec->addr_expr = parse_expr(p); continue; }
            sp_err(p, "unexpected token in section header");
        }
        /* optional AT/ALIGN between ':' and '{' */
        for (;;) {
            skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] == '{') { p->pos++; break; }
            if (peek_kw(p, "AT")) { try_kw(p, "AT"); expect_ch(p, '('); sec->at_expr = parse_expr(p); expect_ch(p, ')'); continue; }
            if (peek_kw(p, "ALIGN")) { try_kw(p, "ALIGN"); expect_ch(p, '('); Expr *e = parse_expr(p); if (!sec->pre_align_expr) sec->pre_align_expr = e; expect_ch(p, ')'); continue; }
            if (peek_kw(p, "ALIGN_WITH_INPUT")) { try_kw(p, "ALIGN_WITH_INPUT"); continue; }
            sp_err(p, "expected '{' in output section");
        }
        /* block actions */
        for (;;) {
            skip_ws(p);
            if (accept_ch(p, '}')) break;
            if (accept_ch(p, ';')) continue;
            if (try_kw(p, "CONSTRUCTORS")) {
                struct Action a; memset(&a, 0, sizeof a); a.kind = A_CONSTRUCTORS;
                if (sec->nacts == sec->capacts) { sec->capacts = sec->capacts ? sec->capacts * 2 : 16; sec->acts = xrealloc(sec->acts, (size_t)sec->capacts * sizeof(struct Action)); }
                sec->acts[sec->nacts++] = a; continue;
            }
            if (peek_kw(p, "LONG") || peek_kw(p, "QUAD") || peek_kw(p, "SHORT") || peek_kw(p, "BYTE")) {
                int sz = 4;
                if (try_kw(p, "QUAD")) sz = 8;
                else if (try_kw(p, "LONG")) sz = 4;
                else if (try_kw(p, "SHORT")) sz = 2;
                else { try_kw(p, "BYTE"); sz = 1; }
                expect_ch(p, '(');
                Expr *e = parse_expr(p);
                expect_ch(p, ')');
                accept_ch(p, ';');
                struct Action a; memset(&a, 0, sizeof a); a.kind = A_DATA; a.data_size = sz; a.expr = e;
                if (sec->nacts == sec->capacts) { sec->capacts = sec->capacts ? sec->capacts * 2 : 16; sec->acts = xrealloc(sec->acts, (size_t)sec->capacts * sizeof(struct Action)); }
                sec->acts[sec->nacts++] = a; continue;
            }
            if (try_kw(p, "ASSERT")) {
                Expr *cond; char *msg; parse_assert_call(p, &cond, &msg);
                add_global_assert(s, cond, msg); continue;
            }
            if (peek_kw(p, "FILL")) {
                try_kw(p, "FILL"); expect_ch(p, '('); sec->fill_expr = parse_expr(p); expect_ch(p, ')'); accept_ch(p, ';'); continue;
            }
            if (peek_ch(p) == '*' || peek_kw(p, "KEEP") || peek_kw(p, "SORT") ||
                peek_kw(p, "SORT_BY_NAME") || peek_kw(p, "SORT_BY_ALIGNMENT")) {
                parse_input_spec(p, sec);
                continue;
            }
            char *slhs = NULL; int sop = 0;
            if (parse_assign_head(p, &slhs, &sop)) {
                skip_ws(p);
                if (try_kw(p, "ASSERT")) {
                    Expr *cond; char *msg; parse_assert_call(p, &cond, &msg);
                    if (strcmp(slhs, ".") != 0) {
                        /* treat as symbol = 0? unusual; ignore */
                    }
                    add_global_assert(s, cond, msg); free(slhs); continue;
                }
                Expr *e = parse_expr(p);
                accept_ch(p, ';');
                struct Action a; memset(&a, 0, sizeof a); a.kind = A_ASSIGN; a.lhs = slhs; a.op = sop; a.expr = e;
                if (sec->nacts == sec->capacts) { sec->capacts = sec->capacts ? sec->capacts * 2 : 16; sec->acts = xrealloc(sec->acts, (size_t)sec->capacts * sizeof(struct Action)); }
                sec->acts[sec->nacts++] = a; continue;
            }
            sp_err(p, "unexpected token in output section body");
        }
        /* trailing modifiers after '}' */
        for (;;) {
            skip_ws(p);
            if (p->pos >= p->len) break;
            if (p->s[p->pos] == ':') {
                p->pos++;
                skip_ws(p);
                char *ph = read_ident(p);
                if (sec->nphdr_names >= 8) { fprintf(stderr, "ld: too many PHDRS on section\n"); exit(1); }
                sec->phdr_names[sec->nphdr_names++] = ph;
                continue;
            }
            if (p->s[p->pos] == '=') {
                p->pos++;
                sec->fill_expr = parse_expr(p);
                continue;
            }
            if (p->s[p->pos] == '>') {
                p->pos++; skip_ws(p);
                if (p->pos < p->len && p->s[p->pos] == 'A') { /* AT> */ }
                if (p->pos < p->len) { char *tmp = read_ident(p); free(tmp); }
                continue;
            }
            if (p->s[p->pos] == ';') { p->pos++; continue; }
            if (p->s[p->pos] == ',') { p->pos++; continue; }
            break;
        }
        struct SectItem it; memset(&it, 0, sizeof it);
        it.kind = sec->discard ? IT_DISCARD : IT_OUTSEC;
        it.sec = sec; it.lhs = secname;
        add_item(s, it);
    }
    accept_ch(p, ';');
}
/* We need phdr name storage on OutSec; patch parser's phdr name loop via a
   second pass is easier if we add a dedicated field.  See parse_script. */

static Script *parse_script_file(const char *path) {
    size_t len = 0;
    uint8_t *raw = read_file(path, &len);
    if (!raw) { fprintf(stderr, "ld: cannot open linker script '%s': %s\n", path, strerror(errno)); exit(1); }
    struct SP p; p.s = (const char *)raw; p.pos = 0; p.len = len; p.path = path;
    Script *s = xcalloc(1, sizeof(Script));
    s->path = xstrdup(path);
    for (;;) {
        skip_ws(&p);
        if (p.pos >= p.len) break;
        if (accept_ch(&p, ';')) continue;
        if (try_kw(&p, "OUTPUT_FORMAT") || try_kw(&p, "OUTPUT_ARCH") || try_kw(&p, "SEARCH_DIR") ||
            try_kw(&p, "STARTUP") || try_kw(&p, "GROUP") || try_kw(&p, "INPUT") || try_kw(&p, "TARGET")) {
            if (peek_ch(&p) == '(') {
                expect_ch(&p, '('); int depth = 1;
                while (p.pos < p.len && depth) {
                    char c = p.s[p.pos++];
                    if (c == '(') depth++;
                    else if (c == ')') depth--;
                    else if (c == '"') { p.pos--; free(parse_string(&p)); }
                }
            }
            accept_ch(&p, ';');
            continue;
        }
        if (try_kw(&p, "ENTRY")) {
            expect_ch(&p, '(');
            free(s->entry);
            s->entry = read_ident(&p);
            expect_ch(&p, ')');
            accept_ch(&p, ';');
            continue;
        }
        if (try_kw(&p, "PHDRS")) { parse_phdrs_block(&p, s); accept_ch(&p, ';'); continue; }
        if (try_kw(&p, "SECTIONS")) { parse_sections_block(&p, s); continue; }
        if (try_kw(&p, "VERSION")) { parse_version_block(&p, s); accept_ch(&p, ';'); continue; }
        if (try_kw(&p, "MEMORY")) {
            /* parse minimal MEMORY { name (attr) : ORIGIN = expr, LENGTH = expr; } */
            expect_ch(&p, '{');
            while (!accept_ch(&p, '}')) {
                skip_ws(&p);
                if (accept_ch(&p, ';')) continue;
                char *rn = read_ident(&p);
                if (peek_ch(&p) == '(') { expect_ch(&p, '('); while (p.pos < p.len && p.s[p.pos] != ')') p.pos++; expect_ch(&p, ')'); }
                expect_ch(&p, ':');
                for (;;) {
                    if (try_kw(&p, "ORIGIN") || try_kw(&p, "o")) { accept_ch(&p, '='); Expr *e = parse_expr(&p); (void)e; }
                    else if (try_kw(&p, "LENGTH") || try_kw(&p, "l")) { accept_ch(&p, '='); Expr *e = parse_expr(&p); (void)e; }
                    else break;
                    if (!accept_ch(&p, ',')) break;
                }
                accept_ch(&p, ';'); free(rn);
            }
            continue;
        }
        if (try_kw(&p, "PROVIDE") || try_kw(&p, "PROVIDE_HIDDEN") || try_kw(&p, "HIDDEN")) {
            expect_ch(&p, '(');
            char *name = read_ident(&p);
            accept_ch(&p, '=');
            Expr *e = parse_expr(&p);
            expect_ch(&p, ')');
            accept_ch(&p, ';');
            struct SectItem it; memset(&it, 0, sizeof it);
            it.kind = IT_ASSIGN; it.lhs = name; it.op = 0; it.expr = e; it.provide = 1;
            add_global_item(s, it);
            continue;
        }
        if (try_kw(&p, "ASSERT")) {
            Expr *cond; char *msg; parse_assert_call(&p, &cond, &msg);
            add_global_assert(s, cond, msg); continue;
        }
        {
            size_t ssave = p.pos;
            if (accept_ch(&p, '.')) {
                skip_ws(&p);
                if (p.pos < p.len && p.s[p.pos] == '=' && (p.pos + 1 >= p.len || p.s[p.pos+1] != '=')) {
                    p.pos++;
                    skip_ws(&p);
                    if (try_kw(&p, "ASSERT")) {
                        Expr *cond; char *msg; parse_assert_call(&p, &cond, &msg);
                        add_global_assert(s, cond, msg); continue;
                    }
                }
            }
            p.pos = ssave;
        }
        if (try_kw(&p, "FORCE_COMMON_ALLOCATION") || try_kw(&p, "INHIBIT_COMMON_ALLOCATION")) { accept_ch(&p, ';'); continue; }
        if (try_kw(&p, "NOCROSSREFS") || try_kw(&p, "EXTERN") || try_kw(&p, "INCLUDE")) {
            if (peek_ch(&p) == '(') { expect_ch(&p, '('); while (p.pos < p.len && p.s[p.pos] != ')') p.pos++; expect_ch(&p, ')'); }
            else { skip_ws(&p); while (p.pos < p.len && !isspace((unsigned char)p.s[p.pos]) && p.s[p.pos] != ';') p.pos++; }
            accept_ch(&p, ';'); continue;
        }
        char *lhs = NULL; int op = 0;
        if (parse_assign_head(&p, &lhs, &op)) {
            Expr *e = parse_expr(&p);
            accept_ch(&p, ';');
            struct SectItem it; memset(&it, 0, sizeof it);
            it.kind = IT_ASSIGN; it.lhs = lhs; it.op = op; it.expr = e;
            add_global_item(s, it);
            continue;
        }
        sp_err(&p, "unexpected top-level script token");
    }
    free(raw);
    return s;
}

/* ================= Input ELF objects and archives ================= */
static Obj *add_obj_struct(const char *name, uint8_t *data, size_t len) {
    Obj *o = xcalloc(1, sizeof(Obj));
    o->name = xstrdup(name);
    o->data = data; o->len = len;
    if (nobjs == capobjs) { capobjs = capobjs ? capobjs * 2 : 128; objs = xrealloc(objs, (size_t)capobjs * sizeof(Obj *)); }
    o->order = nobjs;
    objs[nobjs++] = o;
    return o;
}

static Obj *parse_object_bytes(const char *name, uint8_t *data, size_t len) {
    if (len < 52 || data[0] != 0x7f || data[1] != 'E' || data[2] != 'L' || data[3] != 'F' || data[5] != 1) {
        fprintf(stderr, "ld: %s: file format not recognized\n", name);
        return NULL;
    }
    int is64 = data[4] == ELFCLASS64;
    if (!is64 && data[4] != ELFCLASS32) return NULL;
    uint16_t machine = rd16(data + 18);
    uint64_t shoff = is64 ? rd64(data + 40) : rd32(data + 32);
    uint16_t shentsize = rd16(data + (is64 ? 58 : 46));
    uint32_t shnum = rd16(data + (is64 ? 60 : 48));
    uint16_t shstrndx = rd16(data + (is64 ? 62 : 50));
    if (!shoff || !shnum || shentsize < (is64 ? 64 : 40) || shoff + (uint64_t)shnum * shentsize > len) {
        fprintf(stderr, "ld: %s: bad section headers\n", name);
        return NULL;
    }
    Obj *o = add_obj_struct(name, data, len);
    o->is64 = is64; o->machine = machine;
    o->nsec = (int)shnum;
    o->secs = xcalloc(shnum, sizeof(InSec));
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t *sh = data + shoff + (uint64_t)i * shentsize;
        InSec *s = &o->secs[i];
        s->idx = (int)i;
        uint32_t nameoff = rd32(sh);
        s->type = rd32(sh + 4);
        if (is64) {
            s->flags = rd64(sh + 8); s->addr = rd64(sh + 16);
            s->offset = rd64(sh + 24); s->size = rd64(sh + 32);
            s->link = rd32(sh + 40); s->info = rd32(sh + 44);
            s->align = rd64(sh + 48); s->entsize = rd64(sh + 56);
        } else {
            s->flags = rd32(sh + 8); s->addr = rd32(sh + 12);
            s->offset = rd32(sh + 16); s->size = rd32(sh + 20);
            s->link = rd32(sh + 24); s->info = rd32(sh + 28);
            s->align = rd32(sh + 32); s->entsize = rd32(sh + 36);
        }
        s->name = (char *)"";
        if (i == shstrndx || s->type == SHT_SYMTAB || s->type == SHT_DYNSYM) {
            /* fill names below from shstrtab */
        }
        if (s->type == SHT_SYMTAB) {
            o->symtab_sec = i; o->symtab_off = s->offset; o->symtab_size = s->size;
            o->symtab_entsize = s->entsize ? s->entsize : (is64 ? 24 : 16);
        }
    }
    if (shstrndx < shnum) {
        InSec *ss = &o->secs[shstrndx];
        if (ss->offset + ss->size <= len) {
            for (uint32_t i = 0; i < shnum; i++) {
                const uint8_t *sh = data + shoff + (uint64_t)i * shentsize;
                uint32_t no = rd32(sh);
                if (no < ss->size) {
                    const char *nm = (const char *)(data + ss->offset + no);
                    if (memchr(nm, 0, (size_t)(ss->size - no))) o->secs[i].name = xstrdup(nm);
                }
            }
        }
    }
    if (o->symtab_sec) {
        InSec *ss = &o->secs[o->symtab_sec];
        if (ss->link < shnum) {
            InSec *st = &o->secs[ss->link];
            o->strtab_sec = ss->link;
            if (st->offset + st->size <= len) {
                o->strtab = (const char *)(data + st->offset);
                o->strtab_len = (size_t)st->size;
            }
            size_t esz = o->symtab_entsize ? (size_t)o->symtab_entsize : (is64 ? 24 : 16);
            int nsym = (int)(ss->size / esz);
            o->syms = xcalloc((size_t)(nsym ? nsym : 1), sizeof(struct InSym));
            o->nsym = nsym;
            for (int k = 0; k < nsym; k++) {
                const uint8_t *sp = data + ss->offset + (uint64_t)k * esz;
                struct InSym *sy = &o->syms[k];
                uint32_t nameoff = rd32(sp);
                if (is64) {
                    sy->info = sp[4]; sy->other = sp[5]; sy->shndx = rd16(sp + 6);
                    sy->value = rd64(sp + 8); sy->size = rd64(sp + 16);
                } else {
                    sy->value = rd32(sp + 4); sy->size = rd32(sp + 8);
                    sy->info = sp[12]; sy->other = sp[13]; sy->shndx = rd16(sp + 14);
                }
                sy->name = (char *)"";
                if (nameoff < o->strtab_len) {
                    const char *nm = o->strtab + nameoff;
                    if (memchr(nm, 0, o->strtab_len - nameoff)) sy->name = (char *)nm;
                }
                sy->gsym = -1; sy->out_sym = -1;
            }
        }
    }
    return o;
}

static void register_obj_syms(Obj *o) {
    if (!o || !o->syms) return;
    int oi = o->order;
    for (int k = 1; k < o->nsym; k++) {
        struct InSym *sy = &o->syms[k];
        if (!sy->name || !sy->name[0]) continue;
        unsigned bind = sy->info >> 4;
        unsigned type = sy->info & 0xf;
        if (bind == STB_LOCAL) continue;
        if (type == STT_SECTION || type == STT_FILE) continue;
        if (sy->shndx == SHN_UNDEF && strcmp(sy->name, "_GLOBAL_OFFSET_TABLE_") == 0) continue;
        int gi = find_or_add_gsym(sy->name);
        Gsym *g = &gsyms[gi];
        if (g->name != sy->name && strcmp(g->name, sy->name) != 0) {
            /* keep first allocated name pointer; both point to persistent data */
        }
        sy->gsym = gi;
        int new_state;
        if (sy->shndx == SHN_UNDEF) new_state = G_UNDEF;
        else if (sy->shndx == SHN_COMMON) new_state = G_COMMON;
        else new_state = G_DEF;
        if (new_state == G_UNDEF) {
            if (bind == STB_WEAK) g->weak_ref = 1;
            else g->strong_ref = 1;
            if (g->state == G_UNDEF && bind == STB_GLOBAL) g->bind = STB_GLOBAL;
            else if (g->state == G_UNDEF && g->bind != STB_GLOBAL && bind == STB_WEAK) g->bind = STB_WEAK;
            continue;
        }
        if (g->state == G_UNDEF) {
            g->state = new_state;
            g->bind = (uint8_t)bind; g->type = (uint8_t)type; g->other = sy->other;
            g->obj_idx = oi; g->sec_idx = sy->shndx; g->value = sy->value; g->size = sy->size;
            g->align = new_state == G_COMMON ? (sy->value ? sy->value : 1) : 0;
        } else if (g->state == G_COMMON && new_state == G_COMMON) {
            if (sy->size > g->size) g->size = sy->size;
            if (sy->value > g->align) g->align = sy->value;
            if (bind != STB_WEAK && g->bind == STB_WEAK) g->bind = (uint8_t)bind;
        } else if (g->state == G_COMMON && new_state == G_DEF) {
            if (bind != STB_WEAK) {
                g->state = G_DEF; g->bind = (uint8_t)bind; g->type = (uint8_t)type; g->other = sy->other;
                g->obj_idx = oi; g->sec_idx = sy->shndx; g->value = sy->value; g->size = sy->size;
            }
        } else if (g->state == G_DEF && new_state == G_DEF) {
            if (g->bind == STB_WEAK && bind != STB_WEAK) {
                g->bind = (uint8_t)bind; g->type = (uint8_t)type; g->other = sy->other;
                g->obj_idx = oi; g->sec_idx = sy->shndx; g->value = sy->value; g->size = sy->size;
            } else if (g->bind != STB_WEAK && bind == STB_WEAK) {
                /* keep strong */
            } else {
                /* duplicate strong/weak: keep first; existing kernel symbols are unique */
            }
        } else if (g->state == G_DEF && new_state == G_COMMON) {
            /* defined overrides common */
        }
    }
}

/* Lightweight check: does this object define a currently-needed strong undef? */
static int data_defines_needed(const uint8_t *data, size_t len) {
    if (len < 52 || data[0] != 0x7f || data[1] != 'E' || data[2] != 'L' || data[3] != 'F' || data[5] != 1) return 0;
    int is64 = data[4] == ELFCLASS64;
    uint64_t shoff = is64 ? rd64(data + 40) : rd32(data + 32);
    uint16_t shentsize = rd16(data + (is64 ? 58 : 46));
    uint32_t shnum = rd16(data + (is64 ? 60 : 48));
    if (!shoff || !shnum || shoff + (uint64_t)shnum * shentsize > len) return 0;
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t *sh = data + shoff + (uint64_t)i * shentsize;
        if (rd32(sh + 4) != SHT_SYMTAB) continue;
        uint64_t off = is64 ? rd64(sh + 24) : rd32(sh + 16);
        uint64_t size = is64 ? rd64(sh + 32) : rd32(sh + 20);
        uint32_t link = rd32(sh + (is64 ? 40 : 24));
        uint64_t entsz = is64 ? rd64(sh + 56) : rd32(sh + 36);
        if (!entsz) entsz = is64 ? 24 : 16;
        if (link >= shnum) return 0;
        const uint8_t *lsh = data + shoff + (uint64_t)link * shentsize;
        uint64_t str_off = is64 ? rd64(lsh + 24) : rd32(lsh + 16);
        uint64_t str_sz = is64 ? rd64(lsh + 32) : rd32(lsh + 20);
        if (off + size > len || str_off + str_sz > len) return 0;
        size_t n = (size_t)(size / entsz);
        for (size_t k = 1; k < n; k++) {
            const uint8_t *sp = data + off + k * entsz;
            uint32_t nameoff = rd32(sp);
            uint8_t info; uint16_t shndx;
            if (is64) { info = sp[4]; shndx = rd16(sp + 6); }
            else { info = sp[12]; shndx = rd16(sp + 14); }
            if ((info >> 4) == STB_LOCAL || shndx == SHN_UNDEF) continue;
            if (nameoff >= str_sz) continue;
            const char *nm = (const char *)(data + str_off + nameoff);
            if (!memchr(nm, 0, (size_t)(str_sz - nameoff))) continue;
            int gi = ghash_find(nm);
            if (gi >= 0 && gsyms[gi].state == G_UNDEF && gsyms[gi].strong_ref) return 1;
        }
        return 0;
    }
    return 0;
}

static void add_archive_ptr(struct Archive *a) {
    if (narchives == caparchives) { caparchives = caparchives ? caparchives * 2 : 16; archives = xrealloc(archives, (size_t)caparchives * sizeof(*archives)); }
    archives[narchives++] = a;
}

static int load_member_data(struct Archive *ar, struct ArMember *m, uint8_t **out, size_t *outlen) {
    if (m->loaded) { *out = m->data; *outlen = m->size; return 0; }
    uint8_t *d = NULL; size_t len = 0;
    d = read_file(m->name, &len);
    char *used = NULL;
    if (!d) {
        const char *slash = strrchr(ar->path, '/');
        if (slash) {
            size_t dl = (size_t)(slash - ar->path), nl = strlen(m->name);
            char *p = xmalloc(dl + 1 + nl + 1);
            memcpy(p, ar->path, dl); p[dl] = '/'; memcpy(p + dl + 1, m->name, nl + 1);
            d = read_file(p, &len);
            if (d) used = p; else free(p);
        }
    } else used = xstrdup(m->name);
    if (!d) return -1;
    m->data = d; m->size = len; m->loaded = 1; m->resolved_path = used;
    *out = d; *outlen = len;
    return 0;
}

static Archive *load_archive_file(const char *path) {
    size_t len = 0;
    uint8_t *data = read_file(path, &len);
    if (!data) { fprintf(stderr, "ld: cannot open '%s': %s\n", path, strerror(errno)); return NULL; }
    int thin;
    if (len >= 8 && memcmp(data, "!<arch>\n", 8) == 0) thin = 0;
    else if (len >= 8 && memcmp(data, "!<thin>\n", 8) == 0) thin = 1;
    else { free(data); return NULL; }
    Archive *ar = xcalloc(1, sizeof(Archive));
    ar->path = xstrdup(path); ar->thin = thin; ar->file = data; ar->len = len;
    char *ntab = NULL; size_t ntablen = 0;
    int cap = 0;
    size_t pos = 8;
    while (pos + 60 <= len) {
        const uint8_t *h = data + pos;
        if (h[58] != '`' || h[59] != '\n') break;
        char raw[17]; memcpy(raw, h, 16); raw[16] = 0;
        size_t rl = strlen(raw); while (rl && raw[rl-1] == ' ') raw[--rl] = 0;
        size_t msz = 0;
        for (size_t i = 0; i < 10 && h[48+i] != ' '; i++)
            if (isdigit(h[48+i])) msz = msz * 10 + (size_t)(h[48+i] - '0');
        size_t dataoff = pos + 60;
        if (strcmp(raw, "/") == 0 || strcmp(raw, "/SYM64/") == 0) {
            if (dataoff + msz > len) break;
            pos = dataoff + ((msz + 1) & ~(size_t)1); continue;
        }
        if (strcmp(raw, "//") == 0) {
            if (dataoff + msz > len) break;
            free(ntab); ntab = xmalloc(msz + 1); memcpy(ntab, data + dataoff, msz); ntab[msz] = 0; ntablen = msz;
            pos = dataoff + ((msz + 1) & ~(size_t)1); continue;
        }
        char *mname = NULL;
        const uint8_t *mdata = data + dataoff;
        size_t mlen = msz;
        if (raw[0] == '#' && raw[1] == '1' && raw[2] == '/') {
            size_t nl = 0; for (const char *q = raw + 3; isdigit((unsigned char)*q); q++) nl = nl * 10 + (size_t)(*q - '0');
            if (nl <= msz) { mname = xstrndup((const char *)mdata, nl); mdata += nl; mlen -= nl; }
        }
        if (!mname && raw[0] == '/' && isdigit((unsigned char)raw[1])) {
            size_t off = 0; for (const char *q = raw + 1; isdigit((unsigned char)*q); q++) off = off * 10 + (size_t)(*q - '0');
            if (ntab && off < ntablen) {
                size_t e = off; while (e < ntablen && ntab[e] != '\n') e++;
                size_t n = e - off; if (n && ntab[off + n - 1] == '/') n--;
                mname = xstrndup(ntab + off, n);
            }
        }
        if (!mname) {
            size_t n = rl; if (n && raw[n-1] == '/') n--;
            mname = xstrndup(raw, n);
        }
        if (ar->nmem == cap) { cap = cap ? cap * 2 : 32; ar->mems = xrealloc(ar->mems, (size_t)cap * sizeof(*ar->mems)); }
        struct ArMember *m = &ar->mems[ar->nmem++];
        memset(m, 0, sizeof(*m));
        m->name = mname;
        if (thin) {
            m->size = msz; m->loaded = 0;
            pos = dataoff;
        } else {
            if (dataoff + msz > len) { ar->nmem--; free(mname); break; }
            /* keep pointer into archive file (persistent) */
            m->data = (uint8_t *)mdata; m->size = mlen; m->loaded = 1;
            m->resolved_path = xstrdup(path);
            pos = dataoff + ((msz + 1) & ~(size_t)1);
        }
    }
    free(ntab);
    add_archive_ptr(ar);
    return ar;
}

static int extract_whole_archive(Archive *ar) {
    for (int i = 0; i < ar->nmem; i++) {
        uint8_t *d; size_t l;
        if (load_member_data(ar, &ar->mems[i], &d, &l) != 0) {
            fprintf(stderr, "ld: %s: cannot open member '%s'\n", ar->path, ar->mems[i].name);
            return -1;
        }
        Obj *o = parse_object_bytes(ar->mems[i].name, d, l);
        if (!o) return -1;
        o->included = 1;
        register_obj_syms(o);
        ar->mems[i].included = 1;
    }
    return 0;
}

static int extract_needed_archive(Archive *ar) {
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int i = 0; i < ar->nmem; i++) {
            if (ar->mems[i].included) continue;
            uint8_t *d; size_t l;
            if (load_member_data(ar, &ar->mems[i], &d, &l) != 0) continue;
            if (data_defines_needed(d, l)) {
                Obj *o = parse_object_bytes(ar->mems[i].name, d, l);
                if (!o) return -1;
                o->included = 1;
                register_obj_syms(o);
                ar->mems[i].included = 1;
                changed = 1;
            }
        }
    }
    return 0;
}

static int load_archive_or_object(const char *path, int whole) {
    size_t len = 0;
    uint8_t *data = read_file(path, &len);
    if (!data) { fprintf(stderr, "ld: cannot open '%s': %s\n", path, strerror(errno)); return -1; }
    if (len >= 8 && (memcmp(data, "!<arch>\n", 8) == 0 || memcmp(data, "!<thin>\n", 8) == 0)) {
        free(data);
        Archive *ar = load_archive_file(path);
        if (!ar) return -1;
        return whole ? extract_whole_archive(ar) : extract_needed_archive(ar);
    }
    Obj *o = parse_object_bytes(path, data, len);
    if (!o) { free(data); return -1; }
    o->included = 1;
    register_obj_syms(o);
    return 0;
}

/* ================= Synthetic dynamic / build-id sections ================= */
struct DynSym {
    char *name;
    int gsym_idx;       /* -1 for version symbol */
    int ver_idx;        /* 1.. */
    int is_version_sym;
    int str_off;
    uint32_t hash;      /* SysV */
};
struct DynInfo {
    int active;
    struct DynSym *syms; int nsyms, capsyms;
    uint8_t *dynstr; size_t dynstr_len, dynstr_cap;
    char *soname;
    int nverdefs;       /* including base */
    int with_ver;
    int n_hash_buckets;
    int hash_size, gnuhash_size, versym_size, verdef_size, dynamic_size, dynsym_size;
    int entries;
    int *ver_node_idx;  /* per vnode ver index (2+) */
    int base_name_stroff;
    int *ver_name_stroff;
} dyn;
static InSec *buildid_insec = NULL;

static int dynstr_add(const char *s) {
    if (!s) s = "";
    for (size_t off = 1; off < dyn.dynstr_len; ) {
        size_t l = strlen((const char *)dyn.dynstr + off);
        if (strcmp((const char *)dyn.dynstr + off, s) == 0) return (int)off;
        off += l + 1;
    }
    size_t l = strlen(s);
    if (dyn.dynstr_len + l + 2 > dyn.dynstr_cap) {
        dyn.dynstr_cap = (dyn.dynstr_len + l + 64) * 2;
        dyn.dynstr = xrealloc(dyn.dynstr, dyn.dynstr_cap);
    }
    int off = (int)dyn.dynstr_len;
    memcpy(dyn.dynstr + dyn.dynstr_len, s, l + 1);
    dyn.dynstr_len += l + 1;
    return off;
}
static int dyn_find_export(const char *name) {
    for (int i = 0; i < dyn.nsyms; i++)
        if (!dyn.syms[i].is_version_sym && strcmp(dyn.syms[i].name, name) == 0) return i;
    return -1;
}
static int dyn_add_sym(char *name, int gsym_idx, int ver_idx, int ver_sym) {
    if (!ver_sym) {
        int e = dyn_find_export(name);
        if (e >= 0) return e;
    }
    if (dyn.nsyms == dyn.capsyms) { dyn.capsyms = dyn.capsyms ? dyn.capsyms * 2 : 32; dyn.syms = xrealloc(dyn.syms, (size_t)dyn.capsyms * sizeof(struct DynSym)); }
    int i = dyn.nsyms++;
    memset(&dyn.syms[i], 0, sizeof(struct DynSym));
    dyn.syms[i].name = name;
    dyn.syms[i].gsym_idx = gsym_idx;
    dyn.syms[i].ver_idx = ver_idx;
    dyn.syms[i].is_version_sym = ver_sym;
    dyn.syms[i].str_off = dynstr_add(name);
    dyn.syms[i].hash = elf_hash(name);
    return i;
}

static int sym_exported_by_version(const char *name, int *ver_out) {
    if (!script || !script->has_version) return 1;
    for (int vi = 0; vi < script->nvnodes; vi++) {
        VersionNode *vn = &script->vnodes[vi];
        for (int k = 0; k < vn->nglobals; k++) {
            if (strcmp(vn->globals[k], name) == 0 || glob_match(vn->globals[k], name)) {
                if (ver_out) *ver_out = 2 + vi;
                return 1;
            }
        }
    }
    return 0;
}

static void setup_buildid_and_dynamic(void) {
    if (opt_shared) {
        dyn.active = 1;
        dyn.dynstr_cap = 256; dyn.dynstr = xcalloc(dyn.dynstr_cap, 1); dyn.dynstr_len = 1;
        dyn.soname = opt_soname;
        int use_ver = script && script->has_version;
        dyn.with_ver = use_ver;
        if (opt_soname) dynstr_add(opt_soname);
        if (use_ver) {
            dyn.nverdefs = 1 + script->nvnodes;
            dyn.ver_node_idx = xcalloc((size_t)script->nvnodes, sizeof(int));
            dyn.ver_name_stroff = xcalloc((size_t)script->nvnodes, sizeof(int));
            const char *bname = opt_soname ? opt_soname : opt_out;
            dyn.base_name_stroff = dynstr_add(bname);
            for (int vi = 0; vi < script->nvnodes; vi++) {
                dyn.ver_node_idx[vi] = 2 + vi;
                dyn.ver_name_stroff[vi] = dynstr_add(script->vnodes[vi].name);
            }
        }
        /* gather exported symbols from global table in definition order */
        for (int gi = 0; gi < ngsyms; gi++) {
            Gsym *g = &gsyms[gi];
            if (g->state == G_UNDEF || g->is_script) continue;
            if (g->bind == STB_LOCAL) continue;
            int ver = 1;
            if (use_ver && !sym_exported_by_version(g->name, &ver)) continue;
            if (!use_ver) ver = 0; /* no version section */
            dyn_add_sym(g->name, gi, ver, 0);
        }
        if (use_ver) {
            for (int vi = 0; vi < script->nvnodes; vi++)
                dyn_add_sym(script->vnodes[vi].name, -1, 2 + vi, 1);
        }
        size_t entsz = opt_64 ? 24 : 16;
        dyn.dynsym_size = (int)((1 + dyn.nsyms) * entsz);
        int nbuckets = dyn.nsyms > 0 ? dyn.nsyms : 1;
        dyn.n_hash_buckets = nbuckets;
        dyn.hash_size = (int)((2 + nbuckets + (1 + dyn.nsyms)) * 4);
        int nchain = 1 + dyn.nsyms;
        int bloom_size = 1;
        dyn.gnuhash_size = (int)(4 * 4 + bloom_size * (opt_64 ? 8 : 4) + 1 * 4 + (nchain - 1) * 4);
        dyn.versym_size = use_ver ? (1 + dyn.nsyms) * 2 : 0;
        dyn.verdef_size = use_ver ? (1 + (int)script->nvnodes) * 28 : 0;
        int entries = 0;
        if (opt_soname) entries++;
        if (opt_bsymbolic) entries++;
        if (opt_hash_sysv) entries++;
        if (opt_hash_gnu) entries++;
        entries += 4; /* STRTAB SYMTAB STRSZ SYMENT */
        if (use_ver) entries += 3; /* VERDEF VERDEFNUM VERSYM */
        if (opt_bsymbolic) entries++;
        entries++; /* NULL */
        dyn.entries = entries;
        dyn.dynamic_size = entries * (opt_64 ? 16 : 8);
        Obj *so = xcalloc(1, sizeof(Obj));
        so->name = xstrdup("<dynamic>"); so->is_synth = 1; so->is64 = opt_64; so->machine = opt_64 ? EM_X86_64 : EM_386;
        int nsec = 0;
        InSec *secs = xcalloc(8, sizeof(InSec));
        #define ADD_SYNTH_SEC(nm, tp, fl, al, sz, es, sk) do { \
            InSec *s = &secs[nsec]; s->idx = nsec; s->is_synth = 1; s->name = (char *)(nm); \
            s->type = (tp); s->flags = (fl); s->align = (al); s->size = (sz); s->entsize = (es); \
            s->synth_kind = (sk); nsec++; } while (0)
        if (opt_hash_sysv) ADD_SYNTH_SEC(".hash", SHT_HASH, SHF_ALLOC, opt_64 ? 8 : 4, (uint64_t)dyn.hash_size, 4, 1);
        if (opt_hash_gnu) ADD_SYNTH_SEC(".gnu.hash", SHT_GNU_HASH, SHF_ALLOC, opt_64 ? 8 : 4, (uint64_t)dyn.gnuhash_size, 0, 2);
        ADD_SYNTH_SEC(".dynsym", SHT_DYNSYM, SHF_ALLOC, opt_64 ? 8 : 4, (uint64_t)dyn.dynsym_size, opt_64 ? 24 : 16, 3);
        ADD_SYNTH_SEC(".dynstr", SHT_STRTAB, SHF_ALLOC, 1, dyn.dynstr_len, 0, 4);
        if (use_ver) {
            ADD_SYNTH_SEC(".gnu.version", SHT_GNU_VERSYM, SHF_ALLOC, 2, (uint64_t)dyn.versym_size, 2, 5);
            ADD_SYNTH_SEC(".gnu.version_d", SHT_GNU_VERDEF, SHF_ALLOC, opt_64 ? 8 : 4, (uint64_t)dyn.verdef_size, 0, 6);
        }
        ADD_SYNTH_SEC(".dynamic", SHT_DYNAMIC, SHF_ALLOC | SHF_WRITE, opt_64 ? 8 : 4, (uint64_t)dyn.dynamic_size, opt_64 ? 16 : 8, 7);
        #undef ADD_SYNTH_SEC
        so->secs = secs; so->nsec = nsec;
        so->order = nobjs;
        if (nobjs == capobjs) { capobjs = capobjs ? capobjs * 2 : 128; objs = xrealloc(objs, (size_t)capobjs * sizeof(Obj *)); }
        objs[nobjs++] = so;
    }
    if (opt_build_id) {
        Obj *so = xcalloc(1, sizeof(Obj));
        so->name = xstrdup("<build-id>"); so->is_synth = 1; so->is64 = opt_64; so->machine = opt_64 ? EM_X86_64 : EM_386;
        so->nsec = 1; so->secs = xcalloc(1, sizeof(InSec));
        InSec *s = &so->secs[0];
        s->idx = 0; s->is_synth = 1; s->name = xstrdup(".note.gnu.build-id");
        s->type = SHT_NOTE; s->flags = SHF_ALLOC; s->align = 4; s->size = 36; s->entsize = 0; s->synth_kind = 8;
        s->extra_data = xcalloc(36, 1);
        wr32(s->extra_data + 0, 4);
        wr32(s->extra_data + 4, 20);
        wr32(s->extra_data + 8, 3);
        memcpy(s->extra_data + 12, "GNU\0", 4);
        buildid_insec = s;
        so->order = nobjs;
        if (nobjs == capobjs) { capobjs = capobjs ? capobjs * 2 : 128; objs = xrealloc(objs, (size_t)capobjs * sizeof(Obj *)); }
        objs[nobjs++] = so;
    }
}

/* ================= Layout ================= */
struct Deferred { char *lhs; int op; Expr *expr; OutSec *sec; int provide; };
static struct Deferred *deferred = NULL; static int ndeferred = 0, capdeferred = 0;
static void add_deferred(char *lhs, int op, Expr *e, OutSec *sec, int provide) {
    if (ndeferred == capdeferred) { capdeferred = capdeferred ? capdeferred * 2 : 32; deferred = xrealloc(deferred, (size_t)capdeferred * sizeof(*deferred)); }
    deferred[ndeferred].lhs = lhs; deferred[ndeferred].op = op; deferred[ndeferred].expr = e;
    deferred[ndeferred].sec = sec; deferred[ndeferred].provide = provide; ndeferred++;
}

static int sec_name_is_debug(const char *nm) {
    return strncmp(nm, ".debug", 6) == 0 || strncmp(nm, ".zdebug", 7) == 0 ||
           strncmp(nm, ".stab", 5) == 0 || strcmp(nm, ".line") == 0;
}
static int insec_eligible(Obj *o, InSec *s) {
    if (s->type == SHT_NULL) return 0;
    if (!o->is_synth) {
        if (s->type == SHT_SYMTAB || s->type == SHT_STRTAB || s->type == SHT_REL ||
            s->type == SHT_RELA || s->type == SHT_GROUP) return 0;
    } else {
        if (s->type == SHT_NULL) return 0;
    }
    if (opt_strip_debug && sec_name_is_debug(s->name)) return 0;
    return 1;
}

static int pattern_matches_any(struct Action *a, const char *name) {
    if (strcmp(name, "COMMON") == 0) return 0;
    for (int i = 0; i < a->npats; i++)
        if (glob_match(a->pats[i].glob, name)) return 1;
    return 0;
}

static uint64_t max_section_input_align(OutSec *sec) {
    uint64_t al = 1;
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        for (int si = 0; si < o->nsec; si++) {
            InSec *s = &o->secs[si];
            if (s->placed != 0 || !insec_eligible(o, s)) continue;
            for (int ai = 0; ai < sec->nacts; ai++) {
                struct Action *a = &sec->acts[ai];
                if (a->kind == A_PATTERNS && pattern_matches_any(a, s->name)) {
                    if (s->align > al) al = s->align;
                    break;
                }
            }
        }
    }
    return al;
}

static void place_insec(InSec *s, Obj *o, OutSec *sec, uint64_t *dot, uint64_t start) {
    uint64_t al = s->align ? s->align : 1;
    *dot = align_up(*dot, al);
    s->placed = 1;
    s->out = sec;
    s->out_off = *dot - start;
    sec->matched++;
    sec->flags |= s->flags & (SHF_ALLOC | SHF_WRITE | SHF_EXECINSTR);
    if (s->entsize && !sec->entsize) sec->entsize = (uint32_t)s->entsize;
    if (!sec->has_type) { sec->type = s->type; sec->has_type = 1; }
    else if (sec->type != s->type) {
        if (sec->type == SHT_NOBITS && s->type == SHT_NOBITS) sec->type = SHT_NOBITS;
        else if (sec->type == SHT_NOBITS || s->type == SHT_NOBITS) sec->type = SHT_PROGBITS;
        else if (sec->type == SHT_PROGBITS || s->type == SHT_PROGBITS) sec->type = SHT_PROGBITS;
        else sec->type = SHT_PROGBITS;
    }
    if (al > sec->align) sec->align = al;
    *dot += s->size;
    if (*dot - start > sec->size) sec->size = *dot - start;
    (void)o;
}

struct PlaceCand { InSec *s; Obj *o; int order; };
static int cand_cmp_name(const void *a, const void *b) {
    const struct PlaceCand *x = a, *y = b;
    int c = strcmp(x->s->name, y->s->name);
    if (c) return c;
    return x->order - y->order;
}
static int cand_cmp_align(const void *a, const void *b) {
    const struct PlaceCand *x = a, *y = b;
    if (x->s->align > y->s->align) return -1;
    if (x->s->align < y->s->align) return 1;
    return x->order - y->order;
}

static void execute_pattern_action(struct Action *a, OutSec *sec, uint64_t *dot, uint64_t start) {
    int has_common = 0;
    for (int i = 0; i < a->npats; i++) if (strcmp(a->pats[i].glob, "COMMON") == 0) has_common = 1;
    struct PlaceCand *cands = NULL; int nc = 0, capc = 0;
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        for (int si = 0; si < o->nsec; si++) {
            InSec *s = &o->secs[si];
            if (s->placed != 0 || !insec_eligible(o, s)) continue;
            if (!pattern_matches_any(a, s->name)) continue;
            if (nc == capc) { capc = capc ? capc * 2 : 64; cands = xrealloc(cands, (size_t)capc * sizeof(*cands)); }
            cands[nc].s = s; cands[nc].o = o; cands[nc].order = nc; nc++;
        }
    }
    if (a->sort_mode && nc > 1)
        qsort(cands, (size_t)nc, sizeof(*cands), a->sort_mode == 2 ? cand_cmp_align : cand_cmp_name);
    for (int i = 0; i < nc; i++) place_insec(cands[i].s, cands[i].o, sec, dot, start);
    free(cands);
    if (has_common) {
        for (int gi = 0; gi < ngsyms; gi++) {
            Gsym *g = &gsyms[gi];
            if (g->state != G_COMMON || g->common_placed || g->drop) continue;
            uint64_t al = g->align ? g->align : 1;
            *dot = align_up(*dot, al);
            g->common_placed = 1;
            g->common_sec = sec;
            g->common_off = *dot - start;
            *dot += g->size ? g->size : 1;
            if (al > sec->align) sec->align = al;
            sec->matched++;
            if (*dot - start > sec->size) sec->size = *dot - start;
            if (!sec->has_type) { sec->type = SHT_NOBITS; sec->has_type = 1; }
        }
    }
}

static OutSec *cur_section_for_assign = NULL;

static int apply_assignment(const char *lhs, int op, Expr *e, uint64_t *dot, OutSec *sec, int after_layout, int provide, int dot_is_outer) {
    struct EvalCtx ctx; memset(&ctx, 0, sizeof ctx);
    ctx.dot = *dot; ctx.after_layout = after_layout;
    if (script && script->nphdrs) ctx.sizeof_headers = (uint64_t)(opt_64 ? 64 : 52) + (uint64_t)script->nphdrs * (opt_64 ? 56 : 32);
    else ctx.sizeof_headers = (uint64_t)(opt_64 ? 64 : 52) + 8 * (opt_64 ? 56 : 32);
    uint64_t val = 0;
    if (!eval_expr(e, &ctx, &val) || ctx.unresolved) {
        if (strcmp(lhs, ".") == 0) {
            fprintf(stderr, "ld: unresolved expression in '.' assignment\n");
            exit(1);
        }
        add_deferred(xstrdup(lhs), op, e, sec, provide);
        return 0;
    }
    if (strcmp(lhs, ".") == 0) {
        uint64_t curval = ctx.dot;
        uint64_t nv = val;
        if (op == 1) nv = curval + val;
        else if (op == 2) nv = curval - val;
        else if (op == 3) nv = curval * val;
        else if (op == 4) nv = val ? curval / val : curval;
        else if (op == 5) nv = curval | val;
        else if (op == 6) nv = curval & val;
        *dot = nv;
        return 1;
    }
    if (provide) {
        int gi = ghash_find(lhs);
        if (ssym_lookup(lhs, NULL, NULL)) return 1;
        if (gi >= 0 && gsyms[gi].state != G_UNDEF) return 1;
    }
    uint64_t cur = 0;
    if (op != 0) {
        if (ssym_lookup(lhs, &cur, NULL)) {}
        else val = 0; /* op on undefined symbol unusual */
    }
    if (op == 1) val = cur + val;
    else if (op == 2) val = cur - val;
    else if (op == 3) val = cur * val;
    else if (op == 4) val = val ? cur / val : cur;
    else if (op == 5) val = cur | val;
    else if (op == 6) val = cur & val;
    ssym_set(lhs, val, sec);
    return 1;
}

static void resolve_phdr_names(OutSec *sec) {
    sec->nphdr = sec->nphdr_names;
    for (int i = 0; i < sec->nphdr_names; i++) {
        int found = -1;
        for (int j = 0; script && j < script->nphdrs; j++)
            if (strcmp(script->phdrs[j].name, sec->phdr_names[i]) == 0) { found = j; break; }
        if (found < 0) { fprintf(stderr, "ld: unknown PHDR '%s' on section %s\n", sec->phdr_names[i], sec->name); exit(1); }
        sec->phdr_idx[i] = found;
    }
}

static void layout_output_sections(uint64_t *cur_out) {
    uint64_t cur = 0;
    OutSec *last_sec = NULL;
    if (!script) return;
    for (int ii = 0; ii < script->nitems; ii++) {
        struct SectItem *it = &script->items[ii];
        if (it->kind == IT_ASSERT) continue;
        if (it->kind == IT_ASSIGN) {
            uint64_t dot = cur;
            if (apply_assignment(it->lhs, it->op, it->expr, &dot, last_sec, 0, it->provide, 1))
                cur = dot;
            continue;
        }
        if (it->kind == IT_DISCARD || !it->sec || it->sec->discard) {
            OutSec *dsec = it->sec;
            if (!dsec) continue;
            for (int ai = 0; ai < dsec->nacts; ai++) {
                struct Action *a = &dsec->acts[ai];
                if (a->kind != A_PATTERNS) continue;
                for (int oi = 0; oi < nobjs; oi++) {
                    Obj *o = objs[oi];
                    for (int si = 0; si < o->nsec; si++) {
                        InSec *s = &o->secs[si];
                        if (s->placed != 0 || !insec_eligible(o, s)) continue;
                        if (pattern_matches_any(a, s->name)) s->placed = -1;
                    }
                }
            }
            continue;
        }
        OutSec *sec = it->sec;
        uint64_t start;
        uint64_t pre_al = 1;
        struct EvalCtx ctx; memset(&ctx, 0, sizeof ctx); ctx.dot = cur;
        if (script->nphdrs) ctx.sizeof_headers = (uint64_t)(opt_64 ? 64 : 52) + (uint64_t)script->nphdrs * (opt_64 ? 56 : 32);
        else ctx.sizeof_headers = (uint64_t)(opt_64 ? 64 : 52) + 8 * (opt_64 ? 56 : 32);
        if (sec->pre_align_expr) {
            uint64_t pv; ctx.unresolved = 0;
            if (eval_expr(sec->pre_align_expr, &ctx, &pv) && !ctx.unresolved && pv > pre_al) pre_al = pv;
        }
        if (sec->addr_expr) {
            uint64_t v; ctx.dot = cur; ctx.unresolved = 0;
            if (!eval_expr(sec->addr_expr, &ctx, &v) || ctx.unresolved) { fprintf(stderr, "ld: cannot evaluate address of %s\n", sec->name); exit(1); }
            start = v;
        } else {
            uint64_t al = max_section_input_align(sec);
            if (pre_al > al) al = pre_al;
            start = align_up(cur, al ? al : 1);
        }
        sec->vaddr = start;
        sec->align = 1;
        sec->flags = 0; sec->has_type = 0; sec->type = SHT_PROGBITS; sec->matched = 0; sec->size = 0;
        sec->is_script_sec = 1;
        add_outsec_ptr(sec);
        /* evaluate AT after registering sec so ADDR(sec) works */
        if (sec->at_expr) {
            uint64_t v; ctx.dot = start; ctx.unresolved = 0;
            if (!eval_expr(sec->at_expr, &ctx, &v) || ctx.unresolved) {
                /* AT may reference ADDR of a later section? retry after layout below */
                sec->has_lma = 0;
            } else { sec->lma = v; sec->has_lma = 1; }
        } else { sec->lma = start; sec->has_lma = 1; }
        if (sec->fill_expr) {
            uint64_t v; ctx.dot = start; ctx.unresolved = 0;
            if (eval_expr(sec->fill_expr, &ctx, &v) && !ctx.unresolved) sec->fill_byte = (int)(v & 0xff);
        }
        uint64_t dot = start;
        for (int ai = 0; ai < sec->nacts; ai++) {
            struct Action *a = &sec->acts[ai];
            if (a->kind == A_ASSIGN) {
                apply_assignment(a->lhs, a->op, a->expr, &dot, sec, 0, 0, 0);
            } else if (a->kind == A_DATA) {
                struct EvalCtx dctx; memset(&dctx, 0, sizeof dctx);
                dctx.dot = dot; dctx.after_layout = 0;
                uint64_t v = 0; int ok = eval_expr(a->expr, &dctx, &v);
                if (!ok || dctx.unresolved) { fprintf(stderr, "ld: cannot evaluate data statement in %s\n", sec->name); exit(1); }
                a->data_off = dot - start;
                a->data_val = v;
                dot += (uint64_t)a->data_size;
                if (dot - start > sec->size) sec->size = dot - start;
            } else if (a->kind == A_PATTERNS) {
                execute_pattern_action(a, sec, &dot, start);
            }
        }
        sec->size = dot > start ? dot - start : sec->size;
        if (!sec->has_type && sec->size > 0) {
            sec->has_type = 1; sec->type = SHT_PROGBITS;
            sec->flags |= SHF_ALLOC | SHF_WRITE;
        }
        if (sec->size == 0 && sec->matched == 0) {
            /* may still be kept if data/actions? size covers; else omit later */
        }
        if (sec->type_info) {
            sec->type = SHT_PROGBITS;
            /* (INFO) output sections (e.g. 7.4 .modinfo) are not part of
               the loaded kernel image and must not join a PT_LOAD. */
            sec->flags &= ~SHF_ALLOC;
            sec->nphdr = 0;
        }
        if (sec->type_noload) sec->type = SHT_NOBITS;
        if (pre_al > sec->align) sec->align = pre_al;
        if (sec->align == 0 || sec->align < 1) sec->align = 1;
        /* resolve phdr assignments or inherit */
        if (sec->type_info) {
            sec->nphdr = 0;
        } else if (sec->nphdr_names > 0) resolve_phdr_names(sec);
        else if (last_sec && last_sec->nphdr > 0) {
            sec->nphdr = last_sec->nphdr;
            for (int k = 0; k < sec->nphdr; k++) sec->phdr_idx[k] = last_sec->phdr_idx[k];
        } else if (script->nphdrs > 0) {
            sec->nphdr = 0;
        }
        cur = dot;
        last_sec = sec;
    }
    /* orphans */
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        for (int si = 0; si < o->nsec; si++) {
            InSec *s = &o->secs[si];
            if (s->placed != 0) continue;
            if (!insec_eligible(o, s)) { s->placed = -1; continue; }
            OutSec *cand = NULL;
            for (int k = 0; k < noutsecs; k++) {
                OutSec *os = outsecs[k];
                if (os->is_script_sec) continue;
                if (strcmp(os->name, s->name) == 0) { cand = os; break; }
            }
            if (!cand) {
                cand = xcalloc(1, sizeof(OutSec));
                cand->name = xstrdup(s->name);
                cand->is_script_sec = 0;
                uint64_t al = s->align ? s->align : 1;
                if (s->flags & SHF_ALLOC) {
                    cur = align_up(cur, al);
                    cand->vaddr = cur; cand->lma = cur; cand->has_lma = 1;
                } else { cand->vaddr = 0; cand->lma = 0; cand->has_lma = 1; }
                add_outsec_ptr(cand);
                if (opt_orphan_warn)
                    fprintf(stderr, "ld: warning: orphan section `%s' being placed in section `%s'\n", s->name, s->name);
            }
            uint64_t dot = (s->flags & SHF_ALLOC) ? cur : cand->vaddr + cand->size;
            uint64_t start = (s->flags & SHF_ALLOC) ? cand->vaddr : 0;
            /* for non-alloc orphan, place sequentially at vaddr 0 offset cand->size */
            if (!(s->flags & SHF_ALLOC)) { dot = cand->size; start = 0; }
            place_insec(s, o, cand, &dot, start);
            if (s->flags & SHF_ALLOC) { cur = dot; cand->vaddr = start; }
            else cand->vaddr = 0;
        }
    }
    /* handle remaining commons: append to .bss if possible */
    for (int gi = 0; gi < ngsyms; gi++) {
        Gsym *g = &gsyms[gi];
        if (g->state != G_COMMON || g->common_placed) continue;
        OutSec *bs = find_outsec(".bss");
        if (bs && !bs->omit) {
            uint64_t al = g->align ? g->align : 1;
            bs->size = align_up(bs->size, al);
            g->common_placed = 1; g->common_sec = bs; g->common_off = bs->size;
            bs->size += g->size ? g->size : 1;
        }
    }
    *cur_out = cur;
}

/* Resolve global symbols to output addresses and decide omitted sections. */
static OutSec *find_outsec_for_value(uint64_t val) {
    for (int i = 0; i < noutsecs; i++) {
        OutSec *s = outsecs[i];
        if (s->omit || s->size == 0) continue;
        if (!(s->flags & SHF_ALLOC)) continue;
        if (val >= s->vaddr && val < s->vaddr + s->size) return s;
    }
    return NULL;
}

static void resolve_gsyms_after_layout(int *had_error) {
    /* omit empty output sections that had no matching input */
    for (int i = 0; i < noutsecs; i++) {
        OutSec *s = outsecs[i];
        if (s->size == 0 && s->matched == 0) s->omit = 1;
    }
    for (int gi = 0; gi < ngsyms; gi++) {
        Gsym *g = &gsyms[gi];
        if (g->state == G_UNDEF) continue;
        if (g->state == G_DEF) {
            if (g->obj_idx < 0) { g->resolved = g->value; g->resolved_sec = NULL; continue; }
            Obj *o = objs[g->obj_idx];
            if (g->sec_idx == SHN_ABS) {
                g->resolved = g->value; g->resolved_sec = NULL;
            } else if (g->sec_idx < (uint32_t)o->nsec) {
                InSec *s = &o->secs[g->sec_idx];
                if (s->placed == 1 && s->out && !s->out->omit) {
                    g->resolved_sec = s->out;
                    g->resolved = s->out->vaddr + s->out_off + g->value;
                } else {
                    g->drop = 1; g->resolved = 0; g->resolved_sec = NULL;
                }
            } else { g->drop = 1; g->resolved = 0; }
        } else if (g->state == G_COMMON) {
            if (g->common_placed && g->common_sec && !g->common_sec->omit) {
                g->resolved = g->common_sec->vaddr + g->common_off;
                g->resolved_sec = g->common_sec;
            }
        }
    }
    (void)had_error;
}

static OutSec *expr_alias_section(Expr *e) {
    if (!e) return NULL;
    if (e->kind == E_CALL && e->nargs == 1 && strcmp(e->str, "ABSOLUTE") == 0)
        return expr_alias_section(e->args[0]);
    if (e->kind != E_SYM) return NULL;
    uint64_t v; OutSec *sec = NULL;
    if (ssym_lookup(e->str, &v, &sec)) return sec;
    int gi = ghash_find(e->str);
    if (gi >= 0 && gsyms[gi].state == G_DEF) return gsyms[gi].resolved_sec;
    return NULL;
}

static void fix_ssym_sections_and_eval_deferred(void) {
    /* fix up ssym section pointers for omitted sections and top-level boundaries */
    for (int i = 0; i < nssyms; i++) {
        OutSec *s = ssyms[i].sec;
        if (!s) continue;
        if (s->omit) { ssyms[i].sec = find_outsec_for_value(ssyms[i].val); continue; }
        int inside = (ssyms[i].val >= s->vaddr && ssyms[i].val < s->vaddr + s->size);
        int at_end = (s->size > 0 && ssyms[i].val == s->vaddr + s->size);
        if (!inside && !at_end) {
            OutSec *alt = find_outsec_for_value(ssyms[i].val);
            if (alt) ssyms[i].sec = alt;
        }
    }
    for (int i = 0; i < ndeferred; i++) {
        struct Deferred *d = &deferred[i];
        if (d->provide) {
            int gi = ghash_find(d->lhs);
            if (ssym_lookup(d->lhs, NULL, NULL)) continue;
            if (gi >= 0 && gsyms[gi].state != G_UNDEF) continue;
        }
        uint64_t val = 0;
        struct EvalCtx ctx; memset(&ctx, 0, sizeof ctx);
        ctx.dot = 0; ctx.after_layout = 1; ctx.sizeof_headers = 0;
        if (!eval_expr(d->expr, &ctx, &val) || ctx.unresolved) {
            if (d->provide) continue;
            fprintf(stderr, "ld: cannot evaluate assignment to '%s'\n", d->lhs);
            exit(1);
        }
        OutSec *sec = d->sec;
        OutSec *alias = expr_alias_section(d->expr);
        if (alias && !alias->omit) sec = alias;
        if (sec && sec->omit) sec = find_outsec_for_value(val);
        if (d->op == 1) { uint64_t cur = 0; if (ssym_lookup(d->lhs, &cur, NULL)) val = cur + val; }
        if (!alias) {
            if (!sec) sec = find_outsec_for_value(val);
            else {
                int inside = (val >= sec->vaddr && val < sec->vaddr + sec->size);
                int at_end = (sec->size > 0 && val == sec->vaddr + sec->size);
                if (!inside && !at_end) {
                    OutSec *alt = find_outsec_for_value(val);
                    if (alt) sec = alt;
                }
            }
        }
        ssym_set(d->lhs, val, sec);
    }
    /* install script symbols into the global symbol table */
    for (int i = 0; i < nssyms; i++) {
        struct Ssym *s = &ssyms[i];
        if (!s->defined) continue;
        int gi = find_or_add_gsym(s->name);
        Gsym *g = &gsyms[gi];
        if (g->state != G_UNDEF) {
            /* script assignment overrides input symbol */
        }
        g->state = G_DEF; g->bind = STB_GLOBAL; g->type = STT_NOTYPE; g->other = 0;
        g->is_script = 1; g->script_sec = s->sec; g->script_val = s->val;
        g->resolved = s->val; g->resolved_sec = s->sec; g->value = s->val;
        g->obj_idx = -1; g->sec_idx = SHN_ABS; g->drop = 0;
    }
}

static void evaluate_assertions(void) {
    if (!script) return;
    for (int i = 0; i < script->nasserts; i++) {
        struct EvalCtx ctx; memset(&ctx, 0, sizeof ctx);
        ctx.dot = 0; ctx.after_layout = 1;
        uint64_t v = 0;
        if (!eval_expr(script->asserts[i], &ctx, &v) || ctx.unresolved) {
            fprintf(stderr, "ld: %s: failed to evaluate ASSERT\n", script->path);
            exit(1);
        }
        if (!v) {
            fprintf(stderr, "ld: %s: ASSERT failed: %s\n", script->path, script->assert_msgs[i] ? script->assert_msgs[i] : "");
            exit(1);
        }
    }
}

/* ================= Output materialization / symbol table ================= */
struct StrBuf { uint8_t *b; size_t len, cap; };
static void sb_init(struct StrBuf *s) { s->cap = 256; s->b = xmalloc(s->cap); s->b[0] = 0; s->len = 1; }
static uint32_t sb_add(struct StrBuf *s, const char *str) {
    if (!str) str = "";
    size_t l = strlen(str);
    if (s->len + l + 1 > s->cap) {
        while (s->len + l + 1 > s->cap) s->cap *= 2;
        s->b = xrealloc(s->b, s->cap);
    }
    uint32_t off = (uint32_t)s->len;
    memcpy(s->b + s->len, str, l + 1);
    s->len += l + 1;
    return off;
}

struct OutSym {
    char *name;
    uint32_t name_off;
    uint64_t value, size;
    uint8_t info, other;
    uint16_t shndx;
};
static struct OutSym *ousyms = NULL; static int n_ousyms = 0, cap_ousyms = 0;
static struct StrBuf out_strtab;
static int first_global_sym = 0;

static void add_outsym(const char *name, uint64_t value, uint64_t size, uint8_t info, uint8_t other, uint16_t shndx) {
    if (n_ousyms == cap_ousyms) { cap_ousyms = cap_ousyms ? cap_ousyms * 2 : 1024; ousyms = xrealloc(ousyms, (size_t)cap_ousyms * sizeof(*ousyms)); }
    struct OutSym *o = &ousyms[n_ousyms];
    memset(o, 0, sizeof(*o));
    o->name = (char *)(name ? name : "");
    o->name_off = sb_add(&out_strtab, o->name);
    o->value = value; o->size = size; o->info = info; o->other = other; o->shndx = shndx;
    n_ousyms++;
}

static void ensure_sec_buf(OutSec *sec) {
    if (sec->buf) return;
    sec->bufsz = (size_t)(sec->size ? sec->size : 1);
    sec->buf = xmalloc(sec->bufsz);
    memset(sec->buf, sec->fill_byte & 0xff, sec->bufsz);
}

static void nop_fill(uint8_t *p, uint64_t n, int is64) {
    if (!is64) {
        while (n >= 2) { p[0] = 0x66; p[1] = 0x90; p += 2; n -= 2; }
        if (n) p[0] = 0x90;
        return;
    }
    static const uint8_t nop_tab[11][10] = {
        {0},
        {0x90},
        {0x66,0x90},
        {0x0f,0x1f,0x00},
        {0x0f,0x1f,0x40,0x00},
        {0x0f,0x1f,0x44,0x00,0x00},
        {0x66,0x0f,0x1f,0x44,0x00,0x00},
        {0x0f,0x1f,0x80,0x00,0x00,0x00,0x00},
        {0x0f,0x1f,0x84,0x00,0x00,0x00,0x00,0x00},
        {0x66,0x0f,0x1f,0x84,0x00,0x00,0x00,0x00,0x00},
        {0x66,0x2e,0x0f,0x1f,0x84,0x00,0x00,0x00,0x00,0x00}
    };
    while (n > 0) {
        int k = n > 10 ? 10 : (int)n;
        memcpy(p, nop_tab[k], (size_t)k);
        p += k; n -= (uint64_t)k;
    }
}

static void materialize_section(OutSec *sec) {
    ensure_sec_buf(sec);
    if (sec->size == 0) return;
    uint8_t *covered = NULL;
    if ((sec->flags & SHF_EXECINSTR) && !sec->fill_expr)
        covered = xcalloc((size_t)sec->size, 1);
    /* copy matched input sections */
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        for (int si = 0; si < o->nsec; si++) {
            InSec *s = &o->secs[si];
            if (s->placed != 1 || s->out != sec) continue;
            if (s->size == 0 || s->type == SHT_NOBITS) continue;
            if (s->out_off + s->size > sec->size) continue;
            const uint8_t *src = NULL;
            if (s->extra_data) src = s->extra_data;
            else if (o->data && s->offset + s->size <= o->len) src = o->data + s->offset;
            if (src) memcpy(sec->buf + s->out_off, src, (size_t)s->size);
            if (covered) memset(covered + s->out_off, 1, (size_t)s->size);
        }
    }
    /* data statements */
    for (int ai = 0; ai < sec->nacts; ai++) {
        struct Action *a = &sec->acts[ai];
        if (a->kind != A_DATA) continue;
        if (a->data_off + (uint64_t)a->data_size > sec->size) continue;
        uint8_t *p = sec->buf + a->data_off;
        if (a->data_size == 1) p[0] = (uint8_t)a->data_val;
        else if (a->data_size == 2) wr16(p, (uint16_t)a->data_val);
        else if (a->data_size == 4) wr32(p, (uint32_t)a->data_val);
        else if (a->data_size == 8) wr64(p, a->data_val);
        if (covered && a->data_off + (uint64_t)a->data_size <= sec->size)
            memset(covered + a->data_off, 1, (size_t)a->data_size);
    }
    if (covered) {
        uint64_t i = 0;
        while (i < sec->size) {
            if (covered[i]) { i++; continue; }
            uint64_t j = i;
            while (j < sec->size && !covered[j]) j++;
            nop_fill(sec->buf + i, j - i, opt_64);
            i = j;
        }
        free(covered);
    }
}

static void fill_dynamic_sections(void) {
    if (!dyn.active) return;
    OutSec *sh = opt_hash_sysv ? find_outsec(".hash") : NULL;
    OutSec *sg = opt_hash_gnu ? find_outsec(".gnu.hash") : NULL;
    OutSec *sd = find_outsec(".dynsym");
    OutSec *ss = find_outsec(".dynstr");
    OutSec *sv = find_outsec(".gnu.version");
    OutSec *sver = find_outsec(".gnu.version_d");
    OutSec *sdyn = find_outsec(".dynamic");
    size_t esz = opt_64 ? 24 : 16;
    int ndyn = 1 + dyn.nsyms;
    if (sd) {
        memset(sd->buf, 0, (size_t)sd->size);
        for (int k = 0; k < dyn.nsyms; k++) {
            struct DynSym *ds = &dyn.syms[k];
            uint8_t *p = sd->buf + (uint64_t)(k + 1) * esz;
            uint32_t st_name = (uint32_t)ds->str_off;
            uint64_t st_value = 0, st_size = 0;
            uint8_t st_info, st_other = 0;
            uint16_t st_shndx = SHN_ABS;
            if (ds->is_version_sym) {
                st_info = (uint8_t)((STB_GLOBAL << 4) | STT_OBJECT);
            } else {
                Gsym *g = &gsyms[ds->gsym_idx];
                st_info = (uint8_t)(((g->bind == STB_WEAK ? STB_WEAK : STB_GLOBAL) << 4) | (g->type & 0xf));
                st_other = g->other;
                st_value = g->resolved;
                st_size = g->size;
                if (g->resolved_sec) st_shndx = (uint16_t)g->resolved_sec->index;
                else st_shndx = SHN_ABS;
            }
            if (opt_64) {
                wr32(p, st_name); p[4] = st_info; p[5] = st_other; wr16(p + 6, st_shndx);
                wr64(p + 8, st_value); wr64(p + 16, st_size);
            } else {
                wr32(p, st_name); wr32(p + 4, (uint32_t)st_value); wr32(p + 8, (uint32_t)st_size);
                p[12] = st_info; p[13] = st_other; wr16(p + 14, st_shndx);
            }
        }
    }
    if (ss) memcpy(ss->buf, dyn.dynstr, dyn.dynstr_len);
    if (sh) {
        memset(sh->buf, 0, (size_t)sh->size);
        uint32_t nb = (uint32_t)dyn.n_hash_buckets;
        uint32_t *buckets = xcalloc(nb, sizeof(uint32_t));
        uint32_t *chain = xcalloc((size_t)(1 + dyn.nsyms), sizeof(uint32_t));
        wr32(sh->buf, nb); wr32(sh->buf + 4, (uint32_t)(1 + dyn.nsyms));
        for (int k = 0; k < dyn.nsyms; k++) {
            uint32_t idx = (uint32_t)(k + 1);
            uint32_t h = dyn.syms[k].hash;
            uint32_t b = h % nb;
            chain[idx] = buckets[b];
            buckets[b] = idx;
        }
        uint8_t *bp = sh->buf + 8;
        for (uint32_t i = 0; i < nb; i++) { wr32(bp + i * 4, buckets[i]); }
        uint8_t *cp = bp + nb * 4;
        for (int i = 0; i < 1 + dyn.nsyms; i++) wr32(cp + i * 4, chain[i]);
        free(buckets); free(chain);
    }
    if (sg) {
        memset(sg->buf, 0, (size_t)sg->size);
        size_t wsize = opt_64 ? 8 : 4;
        wr32(sg->buf, 1);            /* nbuckets */
        wr32(sg->buf + 4, 1);        /* symoffset */
        wr32(sg->buf + 8, 1);        /* bloom_size */
        wr32(sg->buf + 12, 6);       /* bloom_shift */
        uint8_t *bloom = sg->buf + 16;
        uint64_t bl = 0;
        for (int k = 0; k < dyn.nsyms; k++) {
            uint32_t h = gnu_hash(dyn.syms[k].name);
            if (opt_64) {
                bl |= 1ULL << (h % 64);
                bl |= 1ULL << ((h >> 6) % 64);
            } else {
                uint32_t hh = h;
                uint32_t *b32 = (uint32_t *)bloom;
                b32[0] |= 1u << (hh % 32);
                b32[0] |= 1u << ((hh >> 6) % 32);
            }
        }
        if (opt_64) wr64(bloom, bl); else wr32(bloom, (uint32_t)bl);
        (void)wsize;
        uint8_t *bk = bloom + wsize;
        wr32(bk, dyn.nsyms > 0 ? 1 : 0);
        uint8_t *ch = bk + 4;
        for (int k = 0; k < dyn.nsyms; k++) {
            uint32_t h = gnu_hash(dyn.syms[k].name);
            uint32_t v = h & ~1u;
            if (k == dyn.nsyms - 1) v |= 1u;
            wr32(ch + k * 4, v);
        }
    }
    if (sv && dyn.with_ver) {
        memset(sv->buf, 0, (size_t)sv->size);
        wr16(sv->buf, 0);
        for (int k = 0; k < dyn.nsyms; k++)
            wr16(sv->buf + (uint64_t)(k + 1) * 2, (uint16_t)dyn.syms[k].ver_idx);
    }
    if (sver && dyn.with_ver) {
        memset(sver->buf, 0, (size_t)sver->size);
        int nnodes = 1 + script->nvnodes;
        for (int ni = 0; ni < nnodes; ni++) {
            uint8_t *p = sver->buf + (uint64_t)ni * 28;
            int ver_idx = ni + 1;
            const char *nm = (ni == 0) ? (opt_soname ? opt_soname : opt_out) : script->vnodes[ni - 1].name;
            int nameoff = (ni == 0) ? dyn.base_name_stroff : dyn.ver_name_stroff[ni - 1];
            wr16(p, 1); /* version */
            wr16(p + 2, ni == 0 ? 1 /* VER_FLG_BASE */ : 0);
            wr16(p + 4, (uint16_t)ver_idx);
            wr16(p + 6, 1); /* cnt */
            wr32(p + 8, elf_hash(nm));
            wr32(p + 12, 20); /* aux */
            wr32(p + 16, ni == nnodes - 1 ? 0 : 28); /* next */
            wr32(p + 20, (uint32_t)nameoff);
            wr32(p + 24, 0);
        }
    }
    if (sdyn) {
        memset(sdyn->buf, 0, (size_t)sdyn->size);
        uint8_t *p = sdyn->buf;
        int idx = 0;
        #define DT_PUT(tag, val) do { \
            if (opt_64) { wr64(p + (uint64_t)idx * 16, (uint64_t)(tag)); wr64(p + (uint64_t)idx * 16 + 8, (uint64_t)(val)); } \
            else { wr32(p + (uint64_t)idx * 8, (uint32_t)(tag)); wr32(p + (uint64_t)idx * 8 + 4, (uint32_t)(val)); } \
            idx++; } while (0)
        if (opt_soname) DT_PUT(14, (uint32_t)dynstr_add(opt_soname));
        if (opt_bsymbolic) DT_PUT(16, 0);
        if (opt_hash_sysv && sh) DT_PUT(4, sh->vaddr);
        if (opt_hash_gnu && sg) DT_PUT(0x6ffffef5, sg->vaddr);
        if (ss) DT_PUT(5, ss->vaddr);
        if (sd) DT_PUT(6, sd->vaddr);
        DT_PUT(10, dyn.dynstr_len);
        DT_PUT(11, opt_64 ? 24 : 16);
        if (dyn.with_ver && sver && sv) {
            DT_PUT(0x6ffffffc, sver->vaddr);
            DT_PUT(0x6ffffffd, 1 + script->nvnodes);
            DT_PUT(0x6ffffff0, sv->vaddr);
        }
        if (opt_bsymbolic) DT_PUT(30, 2);
        DT_PUT(0, 0);
        #undef DT_PUT
    }
}

/* Build output symbol table; sym_map on objects; globals' out_sym_idx. */
static int build_output_symbols(int is_rel, int *had_undef) {
    int is64 = opt_64;
    size_t esz = is64 ? 24 : 16;
    (void)esz;
    /* index 0 null */
    add_outsym("", 0, 0, 0, 0, SHN_UNDEF);
    /* section symbols for all content sections */
    /* content list is stored in final_secs initially; we use global content_list */
    for (int i = 0; i < ncontent_list; i++) {
        OutSec *s = content_list[i];
        add_outsym("", is_rel ? 0 : s->vaddr, 0, (uint8_t)((STB_LOCAL << 4) | STT_SECTION), 0, (uint16_t)s->index);
        s->sec_sym_index = n_ousyms - 1;
    }
    /* local named/input symbols */
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        if (!o->syms || o->nsym <= 0) continue;
        o->sym_map = xmalloc((size_t)o->nsym * sizeof(int));
        for (int k = 0; k < o->nsym; k++) o->sym_map[k] = -1;
        for (int k = 1; k < o->nsym; k++) {
            struct InSym *sy = &o->syms[k];
            unsigned bind = sy->info >> 4, type = sy->info & 0xf;
            if (bind != STB_LOCAL) continue;
            if (type == STT_SECTION) {
                if (sy->shndx < (uint16_t)o->nsec) {
                    InSec *is = &o->secs[sy->shndx];
                    if (is->placed == 1 && is->out && !is->out->omit) o->sym_map[k] = is->out->sec_sym_index;
                }
                continue;
            }
            if (type == STT_FILE) {
                if (!sy->name || !sy->name[0]) continue;
                add_outsym(sy->name, 0, 0, (uint8_t)((STB_LOCAL << 4) | STT_FILE), sy->other, SHN_ABS);
                o->sym_map[k] = n_ousyms - 1;
                continue;
            }
            if (!sy->name || !sy->name[0]) continue;
            if (!is_rel && strncmp(sy->name, ".L", 2) == 0) {
                /* Local labels vanish from the output symbol table; emitted
                   relocations reference the containing output section symbol
                   (the relocated field already holds the final value). */
                if (sy->shndx < (uint16_t)o->nsec) {
                    InSec *is = &o->secs[sy->shndx];
                    if (is->placed == 1 && is->out && !is->out->omit)
                        o->sym_map[k] = is->out->sec_sym_index;
                }
                continue;
            }
            uint64_t value = 0; uint16_t shndx = SHN_ABS; int ok = 1;
            if (sy->shndx == SHN_ABS) { value = sy->value; shndx = SHN_ABS; }
            else if (sy->shndx == SHN_UNDEF) { ok = 0; }
            else if (sy->shndx < (uint16_t)o->nsec) {
                InSec *is = &o->secs[sy->shndx];
                if (is->placed == 1 && is->out && !is->out->omit) {
                    value = is_rel ? (is->out_off + sy->value) : (is->out->vaddr + is->out_off + sy->value);
                    shndx = (uint16_t)is->out->index;
                } else ok = 0;
            } else ok = 0;
            if (!ok) continue;
            add_outsym(sy->name, value, sy->size, (uint8_t)((STB_LOCAL << 4) | type), sy->other, shndx);
            o->sym_map[k] = n_ousyms - 1;
        }
    }
    /* localize version-script non-exported globals/script symbols in shared links */
    int ver_localize = opt_shared && script && script->has_version;
    /* first pass globals that become local */
    if (ver_localize) {
        for (int gi = 0; gi < ngsyms; gi++) {
            Gsym *g = &gsyms[gi];
            if (g->state == G_UNDEF || g->drop) continue;
            if (sym_exported_by_version(g->name, NULL)) continue;
            if (g->state == G_DEF) {
                uint64_t value = 0; uint16_t shndx = SHN_ABS;
                if (g->is_script) {
                    value = g->resolved;
                    shndx = (g->resolved_sec && !g->resolved_sec->omit) ? (uint16_t)g->resolved_sec->index : SHN_ABS;
                } else if (g->sec_idx == SHN_ABS) { value = g->value; shndx = SHN_ABS; }
                else if (g->resolved_sec && !g->drop) {
                    value = g->resolved;
                    shndx = (uint16_t)g->resolved_sec->index;
                } else continue;
                add_outsym(g->name, value, g->size, (uint8_t)((STB_LOCAL << 4) | (g->type & 0xf)), g->other, shndx);
                g->out_sym_idx = n_ousyms - 1;
            } else if (g->state == G_COMMON && g->common_placed) {
                add_outsym(g->name, g->resolved, g->size, (uint8_t)((STB_LOCAL << 4) | STT_OBJECT), g->other, (uint16_t)g->common_sec->index);
                g->out_sym_idx = n_ousyms - 1;
            }
        }
    }
    first_global_sym = n_ousyms;
    /* global symbols */
    for (int gi = 0; gi < ngsyms; gi++) {
        Gsym *g = &gsyms[gi];
        if (g->drop) continue;
        if (ver_localize && g->state != G_UNDEF && !sym_exported_by_version(g->name, NULL)) continue;
        uint8_t bind = (g->bind == STB_WEAK) ? STB_WEAK : STB_GLOBAL;
        if (g->state == G_UNDEF) {
            if (!is_rel) {
                if (g->strong_ref) { (*had_undef)++; fprintf(stderr, "ld: undefined reference to '%s'\n", g->name); }
            }
            add_outsym(g->name, 0, g->size, (uint8_t)((bind << 4) | (g->type & 0xf)), g->other, SHN_UNDEF);
            g->out_sym_idx = n_ousyms - 1;
            continue;
        }
        uint64_t value = 0; uint16_t shndx = SHN_ABS;
        if (g->state == G_DEF) {
            if (g->is_script) {
                value = g->resolved;
                shndx = (g->resolved_sec && !g->resolved_sec->omit) ? (uint16_t)g->resolved_sec->index : SHN_ABS;
            } else if (g->sec_idx == SHN_ABS) {
                value = g->value; shndx = SHN_ABS;
            } else if (!g->drop && g->resolved_sec) {
                if (is_rel) {
                    Obj *o = objs[g->obj_idx];
                    InSec *is = &o->secs[g->sec_idx];
                    value = is->out_off + g->value;
                } else value = g->resolved;
                shndx = (uint16_t)g->resolved_sec->index;
            } else continue;
        } else if (g->state == G_COMMON) {
            if (is_rel) { value = g->align; shndx = SHN_COMMON; }
            else if (g->common_placed && g->common_sec) {
                value = g->resolved; shndx = (uint16_t)g->common_sec->index;
            } else continue;
        }
        add_outsym(g->name, value, g->size, (uint8_t)((bind << 4) | (g->type & 0xf)), g->other, shndx);
        g->out_sym_idx = n_ousyms - 1;
    }
    /* version node symbols in symtab (e.g. LINUX_2.6) */
    if (script && script->has_version) {
        for (int vi = 0; vi < script->nvnodes; vi++) {
            VersionNode *vn = &script->vnodes[vi];
            add_outsym(vn->name, 0, 0, (uint8_t)((STB_GLOBAL << 4) | STT_OBJECT), 0, SHN_ABS);
        }
    }
    /* map global input symbols to output symbol indices */
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        if (!o->syms || !o->sym_map) continue;
        for (int k = 1; k < o->nsym; k++) {
            struct InSym *sy = &o->syms[k];
            if (sy->gsym >= 0) {
                Gsym *g = &gsyms[sy->gsym];
                if (g->out_sym_idx >= 0) o->sym_map[k] = g->out_sym_idx;
            }
        }
    }
    return 0;
}

/* ================= Relocations ================= */
struct RelOut { OutSec *rs; OutSec *target; uint8_t *buf; size_t len, cap; };
static struct RelOut *relouts = NULL; static int nrelouts = 0, caprelouts = 0;
static int reloc_errors = 0;

static struct RelOut *find_relout(OutSec *target) {
    for (int i = 0; i < nrelouts; i++) if (relouts[i].target == target) return &relouts[i];
    return NULL;
}
static struct RelOut *add_relout(OutSec *target) {
    struct RelOut *r = find_relout(target);
    if (r) return r;
    if (nrelouts == caprelouts) { caprelouts = caprelouts ? caprelouts * 2 : 16; relouts = xrealloc(relouts, (size_t)caprelouts * sizeof(*relouts)); }
    r = &relouts[nrelouts++];
    memset(r, 0, sizeof(*r));
    r->target = target;
    OutSec *rs = xcalloc(1, sizeof(OutSec));
    size_t nl = strlen(target->name) + 8;
    rs->name = xmalloc(nl);
    snprintf(rs->name, nl, "%s%s", opt_64 ? ".rela" : ".rel", target->name);
    rs->is_reloc_sec = 1;
    rs->type = opt_64 ? SHT_RELA : SHT_REL;
    rs->flags = SHF_INFO_LINK;
    rs->align = opt_64 ? 8 : 4;
    rs->entsize = opt_64 ? 24 : 8;
    rs->size = 0;
    r->rs = rs;
    return r;
}

static size_t in_reloc_entsize(int is64, int rela) {
    if (is64) return rela ? 24 : 16;
    return rela ? 12 : 8;
}

static int create_reloc_outputs(void) {
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        for (int si = 0; si < o->nsec; si++) {
            InSec *rs = &o->secs[si];
            if (rs->type != SHT_REL && rs->type != SHT_RELA) continue;
            if (rs->info >= (uint32_t)o->nsec) continue;
            InSec *ts = &o->secs[rs->info];
            if (ts->placed != 1 || !ts->out || ts->out->omit) continue;
            /* only create if section has entries or -r; GNU creates reloc section if input has one */
            add_relout(ts->out);
        }
    }
    return 0;
}

static int read_reloc_entry(Obj *o, InSec *rs, size_t idx, uint64_t *r_off, uint64_t *r_info, int64_t *r_add) {
    int is64 = o->is64;
    int rela = rs->type == SHT_RELA;
    size_t esz = in_reloc_entsize(is64, rela);
    uint64_t off = rs->offset + (uint64_t)idx * esz;
    if (off + esz > o->len) return 0;
    const uint8_t *p = o->data + off;
    if (is64) {
        *r_off = rd64(p);
        *r_info = rd64(p + 8);
        if (rela) *r_add = (int64_t)rd64(p + 16);
        else *r_add = 0;
    } else {
        *r_off = rd32(p);
        *r_info = rd32(p + 4);
        if (rela) *r_add = (int32_t)rd32(p + 8);
        else *r_add = 0;
    }
    return 1;
}

static int resolve_reloc_symbol(Obj *o, uint32_t symi, uint64_t *S, int *is_weak) {
    if (symi >= (uint32_t)o->nsym) { fprintf(stderr, "ld: bad symbol index in relocation\n"); return 0; }
    struct InSym *sy = &o->syms[symi];
    unsigned bind = sy->info >> 4;
    *is_weak = 0;
    if (bind == STB_LOCAL || sy->gsym < 0) {
        if (sy->shndx == SHN_ABS) { *S = sy->value; return 1; }
        if (sy->shndx == SHN_UNDEF) { *S = 0; return 1; }
        if (sy->shndx < (uint16_t)o->nsec) {
            InSec *is = &o->secs[sy->shndx];
            if (is->placed == 1 && is->out && !is->out->omit) {
                *S = is->out->vaddr + is->out_off + sy->value;
                return 1;
            }
        }
        *S = 0; return 1;
    }
    Gsym *g = &gsyms[sy->gsym];
    if (g->state == G_UNDEF) {
        if (bind == STB_WEAK || g->bind == STB_WEAK) { *is_weak = 1; *S = 0; return 1; }
        fprintf(stderr, "ld: undefined reference to '%s'\n", g->name);
        return 0;
    }
    if (g->state == G_COMMON) { *S = g->resolved; return 1; }
    if (g->drop) {
        if (bind == STB_WEAK) { *is_weak = 1; *S = 0; return 1; }
        fprintf(stderr, "ld: reference to '%s' in discarded section\n", g->name);
        return 0;
    }
    *S = g->resolved;
    return 1;
}

static void apply_relocations_final(void) {
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        for (int si = 0; si < o->nsec; si++) {
            InSec *rs = &o->secs[si];
            if (rs->type != SHT_REL && rs->type != SHT_RELA) continue;
            if (rs->info >= (uint32_t)o->nsec) continue;
            InSec *is = &o->secs[rs->info];
            if (is->placed != 1 || !is->out || is->out->omit) continue;
            OutSec *os = is->out;
            if (os->type == SHT_NOBITS) continue;
            int rela = rs->type == SHT_RELA;
            size_t esz = in_reloc_entsize(o->is64, rela);
            size_t n = (size_t)(rs->size / esz);
            for (size_t k = 0; k < n; k++) {
                uint64_t r_off, r_info; int64_t A = 0;
                if (!read_reloc_entry(o, rs, k, &r_off, &r_info, &A)) break;
                uint32_t symi = o->is64 ? (uint32_t)(r_info >> 32) : (uint32_t)(r_info >> 8);
                uint32_t rtype = o->is64 ? (uint32_t)(r_info & 0xffffffffU) : (uint32_t)(r_info & 0xffU);
                uint64_t S = 0; int weak = 0;
                if (!resolve_reloc_symbol(o, symi, &S, &weak)) { reloc_errors++; continue; }
                uint64_t loc_off = is->out_off + r_off;
                if (loc_off > os->size || os->buf == NULL) { reloc_errors++; continue; }
                uint8_t *loc = os->buf + loc_off;
                uint64_t P = os->vaddr + loc_off;
                if (o->is64) {
                    if (!rela) {
                        /* x86-64 REL rare; implicit addend width 4 for PC32/32 */
                        if (rtype == R_X86_64_64) A = (int64_t)rd64(loc);
                        else if (rtype == R_X86_64_32 || rtype == R_X86_64_32S ||
                                 rtype == R_X86_64_PC32 || rtype == R_X86_64_PLT32 ||
                                 rtype == R_X86_64_GOTPCREL || rtype == R_X86_64_GOTPCRELX ||
                                 rtype == R_X86_64_REX_GOTPCRELX) A = (int32_t)rd32(loc);
                        else A = 0;
                    }
                    if (rtype == R_X86_64_NONE) continue;
                    else if (rtype == R_X86_64_64) { wr64(loc, (uint64_t)((int64_t)S + A)); }
                    else if (rtype == R_X86_64_PC32 || rtype == R_X86_64_PLT32) {
                        int64_t v = (int64_t)S + A - (int64_t)P;
                        wr32(loc, (uint32_t)(int32_t)v);
                    } else if (rtype == R_X86_64_32 || rtype == R_X86_64_32S) {
                        int64_t v = (int64_t)S + A;
                        wr32(loc, (uint32_t)v);
                    } else if (rtype == R_X86_64_GOTPCREL || rtype == R_X86_64_GOTPCRELX || rtype == R_X86_64_REX_GOTPCRELX) {
                        /* Relax `movq sym@GOTPCREL(%rip), %reg` -> `leaq sym+A(%rip), %reg` */
                        if (loc_off >= 3 && (loc[-3] & 0xf0) == 0x40 && (loc[-3] & 0x08) &&
                            loc[-2] == 0x8b && (loc[-1] & 0xc7) == 0x05) {
                            loc[-2] = 0x8d;
                            int64_t v = (int64_t)S + A - (int64_t)P;
                            wr32(loc, (uint32_t)(int32_t)v);
                        } else {
                            fprintf(stderr, "ld: unsupported GOTPCREL instruction shape at %s+0x%llx\n",
                                    os->name, (unsigned long long)loc_off);
                            reloc_errors++;
                        }
                    } else if (rtype == R_X86_64_PC64) {
                        int64_t v = (int64_t)S + A - (int64_t)P;
                        wr64(loc, (uint64_t)v);
                    } else if (rtype == R_X86_64_16) wr16(loc, (uint16_t)(S + A));
                    else if (rtype == R_X86_64_PC16) wr16(loc, (uint16_t)(S + A - P));
                    else if (rtype == R_X86_64_8) loc[0] = (uint8_t)(S + A);
                    else if (rtype == R_X86_64_PC8) loc[0] = (uint8_t)(S + A - P);
                    else {
                        fprintf(stderr, "ld: unsupported x86_64 relocation type %u in %s\n", rtype, o->name);
                        reloc_errors++;
                    }
                } else {
                    if (!rela) {
                        if (rtype == R_386_16 || rtype == R_386_PC16) A = rd16(loc);
                        else if (rtype == R_386_8 || rtype == R_386_PC8) A = loc[0];
                        else A = (int32_t)rd32(loc);
                    }
                    if (rtype == R_386_NONE) continue;
                    else if (rtype == R_386_32) wr32(loc, (uint32_t)(S + A));
                    else if (rtype == R_386_PC32 || rtype == R_386_PLT32) wr32(loc, (uint32_t)(S + A - P));
                    else if (rtype == R_386_16) wr16(loc, (uint16_t)(S + A));
                    else if (rtype == R_386_PC16) wr16(loc, (uint16_t)(S + A - P));
                    else if (rtype == R_386_8) loc[0] = (uint8_t)(S + A);
                    else if (rtype == R_386_PC8) loc[0] = (uint8_t)(S + A - P);
                    else {
                        fprintf(stderr, "ld: unsupported i386 relocation type %u in %s\n", rtype, o->name);
                        reloc_errors++;
                    }
                }
            }
        }
    }
}

static void relout_append(struct RelOut *r, const uint8_t *data, size_t n) {
    if (r->len + n > r->cap) {
        size_t nc = r->cap ? r->cap : 256;
        while (nc < r->len + n) nc *= 2;
        r->buf = xrealloc(r->buf, nc);
        r->cap = nc;
    }
    memcpy(r->buf + r->len, data, n);
    r->len += n;
}

static void fill_reloc_outputs(int emit_exec) {
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        for (int si = 0; si < o->nsec; si++) {
            InSec *rs = &o->secs[si];
            if (rs->type != SHT_REL && rs->type != SHT_RELA) continue;
            if (rs->info >= (uint32_t)o->nsec) continue;
            InSec *is = &o->secs[rs->info];
            if (is->placed != 1 || !is->out || is->out->omit) continue;
            struct RelOut *ro = find_relout(is->out);
            if (!ro) continue;
            int rela_in = rs->type == SHT_RELA;
            size_t esz_in = in_reloc_entsize(o->is64, rela_in);
            size_t n = (size_t)(rs->size / esz_in);
            for (size_t k = 0; k < n; k++) {
                uint64_t r_off, r_info; int64_t A = 0;
                if (!read_reloc_entry(o, rs, k, &r_off, &r_info, &A)) break;
                uint32_t symi = o->is64 ? (uint32_t)(r_info >> 32) : (uint32_t)(r_info >> 8);
                uint32_t rtype = o->is64 ? (uint32_t)(r_info & 0xffffffffU) : (uint32_t)(r_info & 0xffU);
                int new_sym = (o->sym_map && symi < (uint32_t)o->nsym) ? o->sym_map[symi] : -1;
                if (new_sym < 0) {
                    fprintf(stderr, "ld: relocation against unmapped symbol in %s\n", o->name);
                    reloc_errors++;
                    continue;
                }
                /* adjust RELA addend for section-symbol references merged into output */
                if (rela_in && symi < (uint32_t)o->nsym) {
                    struct InSym *sy = &o->syms[symi];
                    if ((sy->info >> 4) == STB_LOCAL && (sy->info & 0xf) == STT_SECTION && sy->shndx < (uint16_t)o->nsec) {
                        InSec *ss = &o->secs[sy->shndx];
                        if (ss->out) A += (int64_t)ss->out_off;
                    }
                }
                uint64_t out_off = emit_exec ? (is->out->vaddr + is->out_off + r_off) : (is->out_off + r_off);
                if (opt_64) {
                    uint8_t entry[24];
                    if (rela_in) {
                        wr64(entry, out_off);
                        wr64(entry + 8, ((uint64_t)(uint32_t)new_sym << 32) | rtype);
                        wr64(entry + 16, (uint64_t)A);
                        relout_append(ro, entry, 24);
                    } else {
                        wr64(entry, out_off);
                        wr64(entry + 8, ((uint64_t)(uint32_t)new_sym << 32) | rtype);
                        relout_append(ro, entry, 16);
                    }
                } else {
                    uint8_t entry[12];
                    if (rela_in) {
                        wr32(entry, (uint32_t)out_off);
                        wr32(entry + 4, ((uint32_t)new_sym << 8) | rtype);
                        wr32(entry + 8, (uint32_t)A);
                        relout_append(ro, entry, 12);
                    } else {
                        wr32(entry, (uint32_t)out_off);
                        wr32(entry + 4, ((uint32_t)new_sym << 8) | rtype);
                        relout_append(ro, entry, 8);
                    }
                }
            }
        }
    }
    for (int i = 0; i < nrelouts; i++) {
        OutSec *rs = relouts[i].rs;
        rs->buf = relouts[i].buf ? relouts[i].buf : xcalloc(1, 1);
        rs->size = relouts[i].len;
        rs->bufsz = relouts[i].len ? relouts[i].len : 1;
    }
}

/* ================= Final section list and output writer ================= */
OutSec **content_list = NULL; int ncontent_list = 0; static int capcontent_list = 0;
static OutSec **final_secs = NULL; static int nfinal = 0, capfinal = 0;
static OutSec *symtab_os = NULL, *strtab_os = NULL, *shstrtab_os = NULL;

static void add_final(OutSec *s) {
    if (nfinal == capfinal) { capfinal = capfinal ? capfinal * 2 : 64; final_secs = xrealloc(final_secs, (size_t)capfinal * sizeof(*final_secs)); }
    final_secs[nfinal++] = s;
}
static OutSec *new_generated_outsec(const char *name, uint32_t type, uint64_t align, uint32_t entsize) {
    OutSec *s = xcalloc(1, sizeof(OutSec)); s->name = xstrdup(name); s->type = type;
    s->align = align ? align : 1; s->entsize = entsize; s->has_type = 1; s->is_script_sec = 1;
    return s;
}

static void build_content_list(void) {
    content_list = NULL; ncontent_list = 0; capcontent_list = 0;
    for (int i = 0; i < noutsecs; i++) {
        OutSec *s = outsecs[i];
        if (s->discard || s->omit) continue;
        if (ncontent_list == capcontent_list) { capcontent_list = capcontent_list ? capcontent_list * 2 : 64; content_list = xrealloc(content_list, (size_t)capcontent_list * sizeof(*content_list)); }
        content_list[ncontent_list++] = s;
    }
}

static void assign_final_indices(void) {
    for (int i = 0; i < nfinal; i++) final_secs[i]->index = i + 1;
}

static void build_shstrtab(void) {
    struct StrBuf sh; sb_init(&sh);
    for (int i = 0; i < nfinal; i++) {
        OutSec *s = final_secs[i];
        s->shstr_off = sb_add(&sh, s->name);
    }
    shstrtab_os->buf = sh.b; shstrtab_os->size = sh.len; shstrtab_os->bufsz = sh.cap;
}

static void build_symtab_content(void) {
    int is64 = opt_64;
    size_t esz = is64 ? 24 : 16;
    size_t size = (size_t)n_ousyms * esz;
    symtab_os->buf = xcalloc(size ? size : 1, 1);
    symtab_os->bufsz = size ? size : 1;
    symtab_os->size = size;
    symtab_os->entsize = (uint32_t)esz;
    for (int i = 0; i < n_ousyms; i++) {
        uint8_t *p = symtab_os->buf + (uint64_t)i * esz;
        struct OutSym *o = &ousyms[i];
        if (is64) {
            wr32(p, o->name_off); p[4] = o->info; p[5] = o->other; wr16(p + 6, o->shndx);
            wr64(p + 8, o->value); wr64(p + 16, o->size);
        } else {
            wr32(p, o->name_off); wr32(p + 4, (uint32_t)o->value); wr32(p + 8, (uint32_t)o->size);
            p[12] = o->info; p[13] = o->other; wr16(p + 14, o->shndx);
        }
    }
    strtab_os->buf = out_strtab.b; strtab_os->size = out_strtab.len; strtab_os->bufsz = out_strtab.cap;
}

struct OutPhdr { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };

static int sec_assigned_to_phdr(OutSec *s, int pi) {
    for (int k = 0; k < s->nphdr; k++) if (s->phdr_idx[k] == pi) return 1;
    return 0;
}

static void set_dynamic_section_links(void) {
    if (!dyn.active) return;
    OutSec *sd = find_outsec(".dynsym"), *ss = find_outsec(".dynstr");
    OutSec *sh = opt_hash_sysv ? find_outsec(".hash") : NULL;
    OutSec *sg = opt_hash_gnu ? find_outsec(".gnu.hash") : NULL;
    OutSec *sv = find_outsec(".gnu.version");
    OutSec *sver = find_outsec(".gnu.version_d");
    OutSec *sdyn = find_outsec(".dynamic");
    if (sd && ss) { sd->sh_link = ss->index; sd->sh_info = 1; }
    if (sh && sd) sh->sh_link = sd->index;
    if (sg && sd) sg->sh_link = sd->index;
    if (sv && sd) sv->sh_link = sd->index;
    if (sver && ss) { sver->sh_link = ss->index; sver->sh_info = 1 + (uint32_t)script->nvnodes; }
    if (sdyn && ss) sdyn->sh_link = ss->index;
}

static int write_output_file(void) {
    uint64_t ehsize = opt_64 ? 64 : 52;
    uint64_t phentsize = opt_64 ? 56 : 32;
    uint64_t shentsize = opt_64 ? 64 : 40;

    /* Build program headers list (explicit script PHDRS or auto segments). */
    struct OutPhdr *ph = NULL; int nph = 0, capph = 0;
    int has_filehdr = 0;
    if (!opt_r) {
        if (script && script->nphdrs > 0) {
            nph = script->nphdrs; ph = xcalloc((size_t)nph, sizeof(*ph));
            for (int i = 0; i < nph; i++) {
                PhdrDef *d = &script->phdrs[i];
                ph[i].type = d->type;
                if (d->filehdr) has_filehdr = 1;
                if (d->flags_expr) {
                    struct EvalCtx ctx; memset(&ctx, 0, sizeof ctx); ctx.after_layout = 1;
                    uint64_t v = 0;
                    if (eval_expr(d->flags_expr, &ctx, &v) && !ctx.unresolved) ph[i].flags = (uint32_t)v;
                }
                if (d->type == 4) ph[i].align = 4;
                else if (d->type == 2) ph[i].align = opt_64 ? 8 : 4;
                else if (d->type == 0x6474e550) ph[i].align = 8;
                else if (d->type == 1) ph[i].align = opt_max_page;
                else ph[i].align = 1;
            }
        } else {
            /* auto PT_LOAD grouping over allocated content sections */
            int ngroups = 0; int cur_group = -1; uint64_t cur_bits = 0;
            int *alloc_ph = xcalloc((size_t)(ncontent_list ? ncontent_list : 1), sizeof(int));
            for (int i = 0; i < ncontent_list; i++) {
                OutSec *s = content_list[i];
                if (!(s->flags & SHF_ALLOC)) { alloc_ph[i] = -1; continue; }
                uint64_t bits = s->flags & (SHF_WRITE | SHF_EXECINSTR);
                if (cur_group < 0) { cur_group = ngroups++; cur_bits = bits; }
                else if ((s->vaddr % opt_max_page) == 0 && bits != cur_bits) {
                    cur_group = ngroups++; cur_bits = bits;
                } else if (bits & ~cur_bits) {
                    cur_bits |= bits;
                }
                alloc_ph[i] = cur_group;
                s->nphdr = 1; s->phdr_idx[0] = cur_group;
            }
            int add_stack = opt_noexecstack ? 1 : 0;
            nph = ngroups + add_stack;
            ph = xcalloc((size_t)(nph ? nph : 1), sizeof(*ph));
            for (int g = 0; g < ngroups; g++) {
                ph[g].type = 1; /* PT_LOAD */
                ph[g].flags = 4; /* PF_R */
                ph[g].align = opt_max_page;
            }
            for (int i = 0; i < ncontent_list; i++) {
                OutSec *s = content_list[i];
                if (alloc_ph[i] < 0) continue;
                int g = alloc_ph[i];
                if (s->flags & SHF_WRITE) ph[g].flags |= 2;
                if (s->flags & SHF_EXECINSTR) ph[g].flags |= 1;
            }
            if (add_stack) {
                ph[ngroups].type = 0x6474e551; ph[ngroups].flags = 6; ph[ngroups].align = 0x10;
            }
            free(alloc_ph);
        }
    }
    uint64_t header_size = ehsize + (uint64_t)nph * phentsize;

    if (!opt_r) {
        /* assign file offsets */
        OutSec *first_alloc = NULL;
        for (int i = 0; i < ncontent_list; i++)
            if (content_list[i]->flags & SHF_ALLOC) { first_alloc = content_list[i]; break; }
        uint64_t bias = 0;
        if (first_alloc && !has_filehdr) {
            uint64_t p = opt_max_page ? opt_max_page : 0x1000;
            uint64_t rem = first_alloc->vaddr & (p - 1);
            uint64_t off0 = rem;
            if (off0 < header_size) off0 += ((header_size - off0 + p - 1) / p) * p;
            bias = off0 - first_alloc->vaddr;
        }
        uint64_t max_file_end = header_size;
        for (int i = 0; i < ncontent_list; i++) {
            OutSec *s = content_list[i];
            if (!(s->flags & SHF_ALLOC)) continue;
            if (s->type == SHT_NOBITS) {
                s->file_off = max_file_end;
            } else {
                s->file_off = s->vaddr + bias;
                if (s->file_off + s->size > max_file_end) max_file_end = s->file_off + s->size;
            }
        }
        for (int i = 0; i < nfinal; i++) {
            OutSec *s = final_secs[i];
            if (s->flags & SHF_ALLOC) continue;
            uint64_t al = s->align ? s->align : 1;
            if (al > 0x1000) al = 0x1000;
            max_file_end = align_up(max_file_end, al);
            s->file_off = max_file_end;
            if (s->type != SHT_NOBITS) max_file_end += s->size;
        }
        if (max_file_end < header_size) max_file_end = header_size;
        /* fill phdr fields */
        if (script && script->nphdrs > 0) {
            for (int pi = 0; pi < nph; pi++) {
                PhdrDef *d = &script->phdrs[pi];
                uint64_t min_off = UINT64_MAX, min_va = UINT64_MAX, min_pa = UINT64_MAX;
                uint64_t max_fend = 0, max_mend = 0;
                int found = 0;
                for (int i = 0; i < ncontent_list; i++) {
                    OutSec *s = content_list[i];
                    if (!(s->flags & SHF_ALLOC)) continue;
                    if (!sec_assigned_to_phdr(s, pi)) continue;
                    found = 1;
                    if (s->type != SHT_NOBITS) {
                        if (s->file_off < min_off) min_off = s->file_off;
                        if (s->file_off + s->size > max_fend) max_fend = s->file_off + s->size;
                    }
                    if (s->vaddr < min_va) min_va = s->vaddr;
                    if (s->lma < min_pa) min_pa = s->lma;
                    if (s->vaddr + s->size > max_mend) max_mend = s->vaddr + s->size;
                }
                if (!found) {
                    min_off = 0; min_va = 0; min_pa = 0; max_fend = 0; max_mend = 0;
                } else {
                    if (min_off == UINT64_MAX) min_off = 0;
                    if (min_va == UINT64_MAX) min_va = 0;
                    if (min_pa == UINT64_MAX) min_pa = 0;
                }
                if (d->type == 1 && d->filehdr) {
                    ph[pi].offset = 0; ph[pi].vaddr = 0; ph[pi].paddr = 0;
                    ph[pi].filesz = max_fend;
                    ph[pi].memsz = max_mend;
                    ph[pi].align = opt_max_page;
                } else {
                    ph[pi].offset = min_off;
                    ph[pi].vaddr = min_va;
                    ph[pi].paddr = min_pa;
                    ph[pi].filesz = max_fend ? max_fend - min_off : 0;
                    ph[pi].memsz = max_mend ? max_mend - min_va : 0;
                }
            }
        } else {
            for (int pi = 0; pi < nph; pi++) {
                if (ph[pi].type != 1) continue;
                uint64_t min_off = UINT64_MAX, min_va = UINT64_MAX, min_pa = UINT64_MAX;
                uint64_t max_fend = 0, max_mend = 0;
                int found = 0;
                for (int i = 0; i < ncontent_list; i++) {
                    OutSec *s = content_list[i];
                    if (!(s->flags & SHF_ALLOC) || !sec_assigned_to_phdr(s, pi)) continue;
                    found = 1;
                    if (s->type != SHT_NOBITS) {
                        if (s->file_off < min_off) min_off = s->file_off;
                        if (s->file_off + s->size > max_fend) max_fend = s->file_off + s->size;
                    }
                    if (s->vaddr < min_va) min_va = s->vaddr;
                    if (s->lma < min_pa) min_pa = s->lma;
                    if (s->vaddr + s->size > max_mend) max_mend = s->vaddr + s->size;
                }
                if (!found) continue;
                if (min_off == UINT64_MAX) min_off = 0;
                if (min_va == UINT64_MAX) min_va = 0;
                if (min_pa == UINT64_MAX) min_pa = 0;
                ph[pi].offset = min_off;
                ph[pi].vaddr = min_va;
                ph[pi].paddr = min_pa;
                ph[pi].filesz = max_fend ? max_fend - min_off : 0;
                ph[pi].memsz = max_mend ? max_mend - min_va : 0;
                ph[pi].align = opt_max_page;
            }
        }
        uint64_t shoff = align_up(max_file_end, opt_64 ? 8 : 4);
        size_t outlen = (size_t)(shoff + (uint64_t)(1 + nfinal) * shentsize);
        uint8_t *out = xcalloc(outlen, 1);
        /* ELF header */
        out[0] = 0x7f; out[1] = 'E'; out[2] = 'L'; out[3] = 'F';
        out[4] = opt_64 ? ELFCLASS64 : ELFCLASS32; out[5] = ELFDATA2LSB; out[6] = 1;
        wr16(out + 16, (opt_shared || opt_pie) ? ET_DYN : ET_EXEC);
        wr16(out + 18, opt_64 ? EM_X86_64 : EM_386);
        wr32(out + 20, 1);
        uint64_t entry = 0;
        const char *ename = opt_entry ? opt_entry : "_start";
        uint64_t sv; OutSec *ss;
        if (ssym_lookup(ename, &sv, &ss)) entry = sv;
        else { int gi = ghash_find(ename); if (gi >= 0 && gsyms[gi].state == G_DEF) entry = gsyms[gi].resolved; }
        if (opt_64) {
            wr64(out + 24, entry); wr64(out + 32, nph ? ehsize : 0); wr64(out + 40, shoff);
            wr16(out + 52, (uint16_t)ehsize); wr16(out + 54, (uint16_t)phentsize);
            wr16(out + 56, (uint16_t)nph); wr16(out + 58, (uint16_t)shentsize);
            wr16(out + 60, (uint16_t)(1 + nfinal)); wr16(out + 62, 0);
        } else {
            wr32(out + 24, (uint32_t)entry); wr32(out + 28, nph ? (uint32_t)ehsize : 0); wr32(out + 32, (uint32_t)shoff);
            wr16(out + 40, (uint16_t)ehsize); wr16(out + 42, (uint16_t)phentsize);
            wr16(out + 44, (uint16_t)nph); wr16(out + 46, (uint16_t)shentsize);
            wr16(out + 48, (uint16_t)(1 + nfinal)); wr16(out + 50, 0);
        }
        /* program headers */
        for (int i = 0; i < nph; i++) {
            uint8_t *p = out + ehsize + (uint64_t)i * phentsize;
            if (opt_64) {
                wr32(p, ph[i].type); wr32(p + 4, ph[i].flags);
                wr64(p + 8, ph[i].offset); wr64(p + 16, ph[i].vaddr); wr64(p + 24, ph[i].paddr);
                wr64(p + 32, ph[i].filesz); wr64(p + 40, ph[i].memsz); wr64(p + 48, ph[i].align);
            } else {
                wr32(p, ph[i].type); wr32(p + 4, (uint32_t)ph[i].offset);
                wr32(p + 8, (uint32_t)ph[i].vaddr); wr32(p + 12, (uint32_t)ph[i].paddr);
                wr32(p + 16, (uint32_t)ph[i].filesz); wr32(p + 20, (uint32_t)ph[i].memsz);
                wr32(p + 24, ph[i].flags); wr32(p + 28, (uint32_t)ph[i].align);
            }
        }
        /* copy section contents */
        for (int i = 0; i < nfinal; i++) {
            OutSec *s = final_secs[i];
            if (s->type == SHT_NOBITS || s->size == 0) continue;
            if (s->buf && s->file_off + s->size <= outlen)
                memcpy(out + s->file_off, s->buf, (size_t)s->size);
        }
        /* shstrtab index and section headers */
        for (int i = 0; i < nfinal; i++) if (final_secs[i] == shstrtab_os) {
            if (opt_64) wr16(out + 62, (uint16_t)final_secs[i]->index);
            else wr16(out + 50, (uint16_t)final_secs[i]->index);
        }
        uint8_t *shp = out + shoff;
        for (int i = 0; i < nfinal; i++) {
            OutSec *s = final_secs[i];
            uint8_t *sh = shp + (uint64_t)(i + 1) * shentsize;
            uint64_t addr = opt_r ? 0 : s->vaddr;
            if (s->is_reloc_sec || s == symtab_os || s == strtab_os || s == shstrtab_os) addr = 0;
            if (opt_64) {
                wr32(sh, s->shstr_off); wr32(sh + 4, s->type);
                wr64(sh + 8, s->flags); wr64(sh + 16, addr);
                wr64(sh + 24, s->file_off); wr64(sh + 32, s->size);
                wr32(sh + 40, s->sh_link); wr32(sh + 44, s->sh_info);
                wr64(sh + 48, s->align ? s->align : 1); wr64(sh + 56, s->entsize);
            } else {
                wr32(sh, s->shstr_off); wr32(sh + 4, s->type);
                wr32(sh + 8, (uint32_t)s->flags); wr32(sh + 12, (uint32_t)addr);
                wr32(sh + 16, (uint32_t)s->file_off); wr32(sh + 20, (uint32_t)s->size);
                wr32(sh + 24, s->sh_link); wr32(sh + 28, s->sh_info);
                wr32(sh + 32, (uint32_t)(s->align ? s->align : 1)); wr32(sh + 36, s->entsize);
            }
        }
        if (buildid_insec && buildid_insec->out && buildid_insec->out->buf) {
            uint64_t bid_off = buildid_insec->out->file_off + buildid_insec->out_off + 16;
            if (bid_off + 20 <= outlen) {
                struct sha1 ss1; sha1_init(&ss1); sha1_update(&ss1, out, outlen);
                uint8_t digest[20]; sha1_final(&ss1, digest);
                memcpy(out + bid_off, digest, 20);
            }
        }
        int fd = open(opt_out, O_WRONLY | O_CREAT | O_TRUNC, 0755);
        if (fd < 0) { fprintf(stderr, "ld: cannot create '%s': %s\n", opt_out, strerror(errno)); return 1; }
        size_t off = 0;
        while (off < outlen) {
            ssize_t w = write(fd, out + off, outlen - off);
            if (w <= 0) { if (w < 0 && errno == EINTR) continue; close(fd); return 1; }
            off += (size_t)w;
        }
        close(fd); chmod(opt_out, 0755);
        free(ph);
        return 0;
    } else {
        /* ET_REL layout */
        uint64_t cur = ehsize;
        uint64_t max_end = ehsize;
        for (int i = 0; i < nfinal; i++) {
            OutSec *s = final_secs[i];
            uint64_t al = s->align ? s->align : 1;
            if (al > 0x1000) al = 0x1000;
            cur = align_up(cur, al);
            s->file_off = cur;
            if (s->type != SHT_NOBITS) cur += s->size;
            if (s->type == SHT_NOBITS) max_end = cur > max_end ? cur : max_end;
            else max_end = cur;
        }
        uint64_t shoff = align_up(cur, opt_64 ? 8 : 4);
        size_t outlen = (size_t)(shoff + (uint64_t)(1 + nfinal) * shentsize);
        uint8_t *out = xcalloc(outlen, 1);
        out[0] = 0x7f; out[1] = 'E'; out[2] = 'L'; out[3] = 'F';
        out[4] = opt_64 ? ELFCLASS64 : ELFCLASS32; out[5] = ELFDATA2LSB; out[6] = 1;
        wr16(out + 16, ET_REL); wr16(out + 18, opt_64 ? EM_X86_64 : EM_386); wr32(out + 20, 1);
        if (opt_64) {
            wr64(out + 40, shoff);
            wr16(out + 52, (uint16_t)ehsize); wr16(out + 54, (uint16_t)phentsize);
            wr16(out + 56, 0); wr16(out + 58, (uint16_t)shentsize);
            wr16(out + 60, (uint16_t)(1 + nfinal));
        } else {
            wr32(out + 32, (uint32_t)shoff);
            wr16(out + 40, (uint16_t)ehsize); wr16(out + 42, (uint16_t)phentsize);
            wr16(out + 44, 0); wr16(out + 46, (uint16_t)shentsize);
            wr16(out + 48, (uint16_t)(1 + nfinal));
        }
        for (int i = 0; i < nfinal; i++) {
            OutSec *s = final_secs[i];
            if (s->type == SHT_NOBITS || s->size == 0) continue;
            if (s->buf && s->file_off + s->size <= outlen)
                memcpy(out + s->file_off, s->buf, (size_t)s->size);
        }
        for (int i = 0; i < nfinal; i++) if (final_secs[i] == shstrtab_os) {
            if (opt_64) wr16(out + 62, (uint16_t)final_secs[i]->index);
            else wr16(out + 50, (uint16_t)final_secs[i]->index);
        }
        uint8_t *shp = out + shoff;
        for (int i = 0; i < nfinal; i++) {
            OutSec *s = final_secs[i];
            uint8_t *sh = shp + (uint64_t)(i + 1) * shentsize;
            if (opt_64) {
                wr32(sh, s->shstr_off); wr32(sh + 4, s->type);
                wr64(sh + 8, s->flags); wr64(sh + 16, 0);
                wr64(sh + 24, s->file_off); wr64(sh + 32, s->size);
                wr32(sh + 40, s->sh_link); wr32(sh + 44, s->sh_info);
                wr64(sh + 48, s->align ? s->align : 1); wr64(sh + 56, s->entsize);
            } else {
                wr32(sh, s->shstr_off); wr32(sh + 4, s->type);
                wr32(sh + 8, (uint32_t)s->flags); wr32(sh + 12, 0);
                wr32(sh + 16, (uint32_t)s->file_off); wr32(sh + 20, (uint32_t)s->size);
                wr32(sh + 24, s->sh_link); wr32(sh + 28, s->sh_info);
                wr32(sh + 32, (uint32_t)(s->align ? s->align : 1)); wr32(sh + 36, s->entsize);
            }
        }
        (void)max_end;
        int fd = open(opt_out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) { fprintf(stderr, "ld: cannot create '%s': %s\n", opt_out, strerror(errno)); return 1; }
        size_t off = 0;
        while (off < outlen) {
            ssize_t w = write(fd, out + off, outlen - off);
            if (w <= 0) { if (w < 0 && errno == EINTR) continue; close(fd); return 1; }
            off += (size_t)w;
        }
        close(fd); chmod(opt_out, 0644);
        free(ph);
        return 0;
    }
}

/* ================= -r relocatable layout ================= */
static void layout_relocatable(void) {
    for (int oi = 0; oi < nobjs; oi++) {
        Obj *o = objs[oi];
        if (!o->included) continue;
        for (int si = 0; si < o->nsec; si++) {
            InSec *s = &o->secs[si];
            if (!insec_eligible(o, s)) { s->placed = -1; continue; }
            int is_nobits = s->type == SHT_NOBITS;
            OutSec *sec = NULL;
            for (int k = 0; k < noutsecs; k++) {
                OutSec *c = outsecs[k];
                if (strcmp(c->name, s->name) == 0 &&
                    ((c->type == SHT_NOBITS) == is_nobits)) { sec = c; break; }
            }
            if (!sec) {
                sec = xcalloc(1, sizeof(OutSec));
                sec->name = xstrdup(s->name);
                sec->type = s->type; sec->has_type = 1;
                sec->is_script_sec = 1;
                sec->align = 1;
                sec->flags = 0;
                add_outsec_ptr(sec);
            }
            uint64_t al = s->align ? s->align : 1;
            sec->size = align_up(sec->size, al);
            s->placed = 1; s->out = sec; s->out_off = sec->size;
            sec->matched++;
            sec->flags |= s->flags;
            if (al > sec->align) sec->align = al;
            if (s->type != SHT_NOBITS) {
                if (sec->type == SHT_NOBITS) sec->type = SHT_PROGBITS;
            }
            if (s->entsize && !sec->entsize) sec->entsize = (uint32_t)s->entsize;
            sec->size += s->size;
        }
    }
}

/* ================= Global script assignments after layout ================= */
static void eval_script_global_assignments(void) {
    if (!script) return;
    for (int i = 0; i < script->nglobals; i++) {
        struct SectItem *it = &script->globals[i];
        if (it->kind != IT_ASSIGN) continue;
        if (it->provide) {
            int gi = ghash_find(it->lhs);
            if (ssym_lookup(it->lhs, NULL, NULL)) continue;
            if (gi >= 0 && gsyms[gi].state != G_UNDEF) continue;
        }
        struct EvalCtx ctx; memset(&ctx, 0, sizeof ctx); ctx.after_layout = 1;
        uint64_t val = 0;
        if (!eval_expr(it->expr, &ctx, &val) || ctx.unresolved) {
            if (it->provide) continue;
            fprintf(stderr, "ld: cannot evaluate assignment to '%s'\n", it->lhs);
            exit(1);
        }
        uint64_t cur = 0;
        if (it->op != 0 && ssym_lookup(it->lhs, &cur, NULL)) {
            if (it->op == 1) val = cur + val;
            else if (it->op == 2) val = cur - val;
            else if (it->op == 3) val = cur * val;
            else if (it->op == 4) val = val ? cur / val : cur;
            else if (it->op == 5) val = cur | val;
            else if (it->op == 6) val = cur & val;
        }
        OutSec *sec = expr_alias_section(it->expr);
        if (!sec) {
            for (int k = 0; k < noutsecs; k++) {
                OutSec *s = outsecs[k];
                if (s->omit || !(s->flags & SHF_ALLOC) || s->size == 0) continue;
                if (val >= s->vaddr && val < s->vaddr + s->size) { sec = s; break; }
            }
        }
        ssym_set(it->lhs, val, sec);
    }
}

/* fix build_output_symbols extern conflict by providing non-static alias */
/* (Handled by making content_list/ncontent_list file-scope static and using a helper.) */

struct InItem {
    int is_group;
    char *path;
    int whole;
    struct InItem **subs;
    int nsubs, capsubs;
};
static struct InItem **root_items = NULL;
static int nroot_items = 0, caproot_items = 0;
static void root_add(struct InItem *it) {
    if (nroot_items == caproot_items) { caproot_items = caproot_items ? caproot_items * 2 : 16; root_items = xrealloc(root_items, (size_t)caproot_items * sizeof(*root_items)); }
    root_items[nroot_items++] = it;
}
static void group_add(struct InItem *g, struct InItem *it) {
    if (g->nsubs == g->capsubs) { g->capsubs = g->capsubs ? g->capsubs * 2 : 8; g->subs = xrealloc(g->subs, (size_t)g->capsubs * sizeof(*g->subs)); }
    g->subs[g->nsubs++] = it;
}

static int is_archive_file_path(const char *path) {
    size_t len = 0;
    uint8_t *d = read_file(path, &len);
    if (!d) return 0;
    int yes = len >= 8 && (memcmp(d, "!<arch>\n", 8) == 0 || memcmp(d, "!<thin>\n", 8) == 0);
    free(d);
    return yes;
}

static int process_item(struct InItem *it);
static int process_group(struct InItem *g) {
    /* Load all archive/object entries once, then iterate archives to a fixed point. */
    Archive **ars = xcalloc((size_t)(g->nsubs ? g->nsubs : 1), sizeof(Archive *));
    int *ar_whole = xcalloc((size_t)(g->nsubs ? g->nsubs : 1), sizeof(int));
    int nars = 0;
    for (int i = 0; i < g->nsubs; i++) {
        struct InItem *it = g->subs[i];
        if (it->is_group) { if (process_group(it) != 0) return -1; continue; }
        if (is_archive_file_path(it->path)) {
            Archive *ar = load_archive_file(it->path);
            if (!ar) return -1;
            ars[nars] = ar; ar_whole[nars] = it->whole; nars++;
            if (it->whole) { if (extract_whole_archive(ar) != 0) return -1; }
        } else {
            if (load_archive_or_object(it->path, 0) != 0) return -1;
        }
    }
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int i = 0; i < nars; i++) {
            if (ar_whole[i]) continue;
            int before = 0, after = 0;
            for (int m = 0; m < ars[i]->nmem; m++) if (ars[i]->mems[m].included) before++;
            if (extract_needed_archive(ars[i]) != 0) return -1;
            for (int m = 0; m < ars[i]->nmem; m++) if (ars[i]->mems[m].included) after++;
            if (after > before) changed = 1;
        }
    }
    free(ars); free(ar_whole);
    return 0;
}
static int process_item(struct InItem *it) {
    if (it->is_group) return process_group(it);
    return load_archive_or_object(it->path, it->whole);
}

/* Pull in declaration for content_list used in build_output_symbols */
static OutSec **pipeline_content_list; static int pipeline_ncontent;
/* Redefine access for build_output_symbols by shadowing through wrapper not possible;
   we will adjust build_output_symbols below via aliasing: it referenced content_list/ncontent_list.
   For now define the file-scope names it expects. */

/* ================= Main ================= */
int main(int argc, char **argv) {
    ghash_init();
    int whole = 0;
    struct InItem *gstack[8]; int gd = 0;
    int endopts = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!endopts && a[0] == '-' && a[1]) {
            if (strcmp(a, "--") == 0) { endopts = 1; continue; }
            if (strcmp(a, "-r") == 0 || strcmp(a, "--relocatable") == 0) { opt_r = 1; continue; }
            if (strcmp(a, "-shared") == 0 || strcmp(a, "-Bshareable") == 0) { opt_shared = 1; continue; }
            if (strcmp(a, "-pie") == 0) { opt_pie = 1; continue; }
            if (strcmp(a, "-static") == 0 || strcmp(a, "-nostdlib") == 0 ||
                strcmp(a, "-Bstatic") == 0 || strcmp(a, "-Bdynamic") == 0 ||
                strcmp(a, "--no-ld-generated-unwind-info") == 0 ||
                strcmp(a, "--no-dynamic-linker") == 0 ||
                strcmp(a, "--no-warn-rwx-segments") == 0) continue;
            if (strcmp(a, "--build-id") == 0) { opt_build_id = 1; continue; }
            if (strncmp(a, "--build-id=", 11) == 0) { opt_build_id = strcmp(a + 11, "none") != 0; continue; }
            if (strcmp(a, "--eh-frame-hdr") == 0) { opt_eh_frame_hdr = 1; continue; }
            if (strcmp(a, "-Bsymbolic") == 0) { opt_bsymbolic = 1; continue; }
            if (strcmp(a, "--no-undefined") == 0) { opt_no_undefined = 1; continue; }
            if (strcmp(a, "--strip-debug") == 0) { opt_strip_debug = 1; continue; }
            if (strcmp(a, "--emit-relocs") == 0) { opt_emit_relocs = 1; continue; }
            if (strcmp(a, "--whole-archive") == 0) { whole = 1; continue; }
            if (strcmp(a, "--no-whole-archive") == 0) { whole = 0; continue; }
            if (strcmp(a, "--start-group") == 0 || strcmp(a, "-(") == 0) {
                struct InItem *g = xcalloc(1, sizeof(*g)); g->is_group = 1;
                if (gd > 0) group_add(gstack[gd - 1], g); else root_add(g);
                if (gd >= 8) die("group nesting too deep");
                gstack[gd++] = g;
                continue;
            }
            if (strcmp(a, "--end-group") == 0 || strcmp(a, "-)") == 0) {
                if (gd <= 0) die("unmatched --end-group");
                gd--; continue;
            }
            if (strcmp(a, "-o") == 0) { if (++i >= argc) die("missing -o arg"); opt_out = argv[i]; continue; }
            if (strncmp(a, "-o", 2) == 0 && a[2]) { opt_out = (char *)(a + 2); continue; }
            if (strcmp(a, "-m") == 0) {
                if (++i >= argc) die("missing -m arg");
                const char *m = argv[i];
                if (strcmp(m, "elf_x86_64") == 0) opt_64 = 1;
                else if (strcmp(m, "elf_i386") == 0) opt_64 = 0;
                else { fprintf(stderr, "ld: unsupported emulation '%s'\n", m); return 1; }
                continue;
            }
            if (strcmp(a, "-m64") == 0) { opt_64 = 1; continue; }
            if (strcmp(a, "-m32") == 0) { opt_64 = 0; continue; }
            if (strcmp(a, "-T") == 0 || strcmp(a, "--script") == 0) {
                if (++i >= argc) die("missing script arg");
                opt_script_path = argv[i]; continue;
            }
            if (strncmp(a, "--script=", 9) == 0) { opt_script_path = (char *)(a + 9); continue; }
            if (strncmp(a, "-T", 2) == 0 && a[2]) { opt_script_path = (char *)(a + 2); continue; }
            if (strcmp(a, "-e") == 0 || strcmp(a, "--entry") == 0) { if (++i >= argc) die("missing entry"); opt_entry = argv[i]; continue; }
            if (strncmp(a, "--entry=", 8) == 0) { opt_entry = (char *)(a + 8); continue; }
            if (strcmp(a, "-soname") == 0 || strcmp(a, "-h") == 0) { if (++i >= argc) die("missing soname"); opt_soname = argv[i]; continue; }
            if (strncmp(a, "--soname=", 9) == 0) { opt_soname = (char *)(a + 9); continue; }
            if (strncmp(a, "--hash-style=", 13) == 0) {
                const char *v = a + 13;
                if (strcmp(v, "both") == 0) { opt_hash_gnu = 1; opt_hash_sysv = 1; }
                else if (strcmp(v, "gnu") == 0) { opt_hash_gnu = 1; opt_hash_sysv = 0; }
                else { opt_hash_sysv = 1; opt_hash_gnu = 0; }
                continue;
            }
            if (strncmp(a, "--orphan-handling=", 18) == 0) {
                opt_orphan_warn = strncmp(a + 18, "warn", 4) == 0 || strncmp(a + 18, "error", 5) == 0;
                continue;
            }
            if (strcmp(a, "-z") == 0 || (a[0] == '-' && a[1] == 'z' && a[2])) {
                const char *z;
                if (a[2]) z = a + 2;
                else { if (++i >= argc) die("missing -z arg"); z = argv[i]; }
                if (strcmp(z, "noexecstack") == 0) opt_noexecstack = 1;
                else if (strncmp(z, "max-page-size=", 14) == 0) {
                    opt_max_page = strtoull(z + 14, NULL, 0);
                    if (!opt_max_page) opt_max_page = 0x1000;
                } else if (strncmp(z, "common-page-size=", 17) == 0) { }
                else if (strcmp(z, "execstack") == 0) opt_noexecstack = 0;
                else if (strcmp(z, "defs") == 0) opt_no_undefined = 1;
                /* ignore other -z options (relro, now, etc.) */
                continue;
            }
            if (strcmp(a, "--version") == 0 || strcmp(a, "-v") == 0) { printf("GNU ld (GNU Binutils) 2.44\n"); return 0; }
            if (strncmp(a, "-Map=", 5) == 0 || strncmp(a, "--Map=", 6) == 0) continue;
            if (strcmp(a, "-Map") == 0) { if (++i >= argc) die("missing Map"); continue; }
            if (strcmp(a, "-u") == 0 || strcmp(a, "--undefined") == 0) { if (++i >= argc) die("missing -u"); continue; }
            if (strncmp(a, "--undefined=", 12) == 0) continue;
            if (strcmp(a, "-L") == 0) { if (++i >= argc) die("missing -L"); continue; }
            if (strncmp(a, "-L", 2) == 0) continue;
            if (strcmp(a, "-l") == 0) { if (++i >= argc) die("missing -l"); continue; }
            if (a[1] == 'l') continue;
            if (strcmp(a, "--oformat") == 0 || strcmp(a, "--oformat=binary") == 0) {
                fprintf(stderr, "ld: --oformat binary not supported\n"); return 1;
            }
            fprintf(stderr, "ld: unknown option '%s'\n", a);
            return 1;
        } else {
            struct InItem *it = xcalloc(1, sizeof(*it));
            it->path = xstrdup(a); it->whole = whole;
            if (gd > 0) group_add(gstack[gd - 1], it); else root_add(it);
        }
    }
    if (gd != 0) die("unterminated --start-group");
    if (!opt_r && !opt_shared && !opt_hash_gnu && !opt_hash_sysv) {
        opt_hash_sysv = 1; opt_hash_gnu = 0;
    }
    if (opt_shared && !opt_hash_gnu && !opt_hash_sysv) opt_hash_sysv = 1;
    if (opt_build_id && opt_max_page == 0) opt_max_page = 0x1000;

    /* load inputs in command-line order */
    for (int i = 0; i < nroot_items; i++) {
        if (process_item(root_items[i]) != 0) return 1;
    }
    if (opt_script_path) {
        script = parse_script_file(opt_script_path);
        if (script->entry && !opt_entry) opt_entry = script->entry;
    }
    setup_buildid_and_dynamic();

    if (opt_r) {
        layout_relocatable();
    } else {
        if (!script) die("no linker script specified for non-relocatable link");
        uint64_t cur = 0;
        layout_output_sections(&cur);
    }
    int dummy_err = 0;
    resolve_gsyms_after_layout(&dummy_err);
    if (!opt_r && script) {
        eval_script_global_assignments();
        fix_ssym_sections_and_eval_deferred();
        evaluate_assertions();
    }

    build_content_list();
    if (opt_r || opt_emit_relocs) create_reloc_outputs();
    nfinal = 0;
    for (int i = 0; i < ncontent_list; i++) add_final(content_list[i]);
    for (int i = 0; i < nrelouts; i++) add_final(relouts[i].rs);
    symtab_os = new_generated_outsec(".symtab", SHT_SYMTAB, opt_64 ? 8 : 4, opt_64 ? 24 : 16);
    strtab_os = new_generated_outsec(".strtab", SHT_STRTAB, 1, 0);
    shstrtab_os = new_generated_outsec(".shstrtab", SHT_STRTAB, 1, 0);
    add_final(symtab_os); add_final(strtab_os); add_final(shstrtab_os);
    assign_final_indices();
    symtab_os->sh_link = strtab_os->index;
    symtab_os->sh_info = 0;
    for (int i = 0; i < nrelouts; i++) {
        relouts[i].rs->sh_link = symtab_os->index;
        relouts[i].rs->sh_info = relouts[i].target->index;
    }
    set_dynamic_section_links();

    n_ousyms = 0;
    sb_init(&out_strtab);
    int had_undef = 0;
    build_output_symbols(opt_r, &had_undef);
    symtab_os->sh_info = first_global_sym;
    if (!opt_r && had_undef > 0) return 1;
    build_symtab_content();

    for (int i = 0; i < ncontent_list; i++) materialize_section(content_list[i]);
    fill_dynamic_sections();
    if (!opt_r) apply_relocations_final();
    if (nrelouts > 0) fill_reloc_outputs(!opt_r);
    if (reloc_errors > 0) return 1;
    build_shstrtab();
    return write_output_file();
}
