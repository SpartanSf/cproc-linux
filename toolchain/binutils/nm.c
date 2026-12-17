/*
 * Self-contained minimal nm(1) replacement for ELF32/ELF64 objects,
 * executables, shared objects and ar archives (normal and thin).
 * Supports the options used by the Linux kernel build:
 *   -n/-v numeric sort, -S print size, -u undefined only,
 *   -D dynamic symbols, -p no sort, -r reverse sort, -g extern only,
 *   --defined-only, -t radix, -A/-o filename prefix.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EI_NIDENT 16
#define ELFCLASS32 1
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define ET_REL 1
#define ET_EXEC 2
#define ET_DYN 3
#define EM_386 3
#define EM_X86_64 62
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_DYNSYM 11
#define SHF_WRITE 0x1
#define SHF_ALLOC 0x2
#define SHF_EXECINSTR 0x4
#define SHT_NOBITS 8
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

typedef struct __attribute__((packed)) {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Eh64;

typedef struct __attribute__((packed)) {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type, e_machine;
    uint32_t e_version, e_entry, e_phoff, e_shoff, e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Eh32;

typedef struct __attribute__((packed)) {
    uint32_t sh_name, sh_type;
    uint64_t sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info;
    uint64_t sh_addralign, sh_entsize;
} Sh64;

typedef struct __attribute__((packed)) {
    uint32_t sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info, sh_addralign, sh_entsize;
} Sh32;

typedef struct __attribute__((packed)) {
    uint32_t st_name;
    uint8_t  st_info, st_other;
    uint16_t st_shndx;
    uint64_t st_value, st_size;
} Sym64;

typedef struct __attribute__((packed)) {
    uint32_t st_name, st_value, st_size;
    uint8_t  st_info, st_other;
    uint16_t st_shndx;
} Sym32;

static uint16_t le16(const void *p) { const uint8_t *b = p; return (uint16_t)(b[0] | (b[1] << 8)); }
static uint32_t le32(const void *p) { const uint8_t *b = p; return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24); }
static uint64_t le64(const void *p) { return (uint64_t)le32(p) | ((uint64_t)le32((const uint8_t *)p + 4) << 32); }

static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) { perror("nm"); exit(1); } return p; }
static char *xstrdup(const char *s) { char *d = xmalloc(strlen(s) + 1); strcpy(d, s); return d; }

static uint8_t *read_file(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 8192, n = 0;
    uint8_t *buf = xmalloc(cap);
    for (;;) {
        if (n == cap) { cap *= 2; buf = realloc(buf, cap); if (!buf) { close(fd); return NULL; } }
        ssize_t r = read(fd, buf + n, cap - n);
        if (r < 0) { if (errno == EINTR) continue; close(fd); free(buf); return NULL; }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    *len = n;
    return buf;
}

struct opts {
    int numeric, size, undef_only, defined_only, no_sort, reverse, extern_only;
    int dynsym, print_filename, radix; /* radix: 16, 10, 8 */
    int sort_size; /* --size-sort: sort by size; the size takes the value
                      column unless --print-size adds the second one */
};

struct sym {
    char *name;
    uint64_t value, size;
    int typechar;
    int cls; /* 0 local, 1 global, 2 weak, 3 unique */
    size_t order;
};

static int sym_cmp(const void *a, const void *b, const struct opts *o) {
    const struct sym *x = a, *y = b;
    if (!o->no_sort) {
        if (o->sort_size) {
            /* --size-sort: ascending by size, ties broken by name. */
            if (x->size < y->size) return o->reverse ? 1 : -1;
            if (x->size > y->size) return o->reverse ? -1 : 1;
            int c = strcoll(x->name, y->name);
            return o->reverse ? -c : c;
        }
        if (o->numeric) {
            if (x->value < y->value) return o->reverse ? 1 : -1;
            if (x->value > y->value) return o->reverse ? -1 : 1;
        }
        int c = strcoll(x->name, y->name);
        if (c != 0) return o->reverse ? -c : c;
    }
    if (x->order < y->order) return -1;
    if (x->order > y->order) return 1;
    return 0;
}

static const struct opts *g_sort_opts;
static int qcmp(const void *a, const void *b) { return sym_cmp(a, b, g_sort_opts); }

static int is_elf(const uint8_t *d, size_t len) {
    return len >= 16 && d[0] == 0x7f && d[1] == 'E' && d[2] == 'L' && d[3] == 'F';
}

static void print_one(const struct sym *s, const struct opts *o, int width) {
    char vbuf[32] = "";
    /* --size-sort shows the size in the value column (GNU nm does the
       same) unless --print-size adds the second column. */
    uint64_t shown = (o->sort_size && !o->size) ? s->size : s->value;
    if (s->typechar == 'U' || s->typechar == 'w' || s->typechar == 'v') {
        /* undefined prints blank address column */
    } else if (o->radix == 10) snprintf(vbuf, sizeof vbuf, "%0*llu", width, (unsigned long long)shown);
    else if (o->radix == 8) snprintf(vbuf, sizeof vbuf, "%0*llo", width, (unsigned long long)shown);
    else snprintf(vbuf, sizeof vbuf, "%0*llx", width, (unsigned long long)shown);

    if (vbuf[0]) printf("%-*s", width, vbuf);
    else printf("%*s", width, "");
    if (o->size && s->size != 0 && !(s->typechar == 'U' || s->typechar == 'w' || s->typechar == 'v')) {
        char sbuf[32];
        if (o->radix == 10) snprintf(sbuf, sizeof sbuf, "%0*llu", width, (unsigned long long)s->size);
        else if (o->radix == 8) snprintf(sbuf, sizeof sbuf, "%0*llo", width, (unsigned long long)s->size);
        else snprintf(sbuf, sizeof sbuf, "%0*llx", width, (unsigned long long)s->size);
        printf(" %s", sbuf);
    }
    printf(" %c %s\n", (char)s->typechar, s->name);
}

static int nm_elf(const char *label, const uint8_t *d, size_t len, const struct opts *o, int show_header) {
    if (!is_elf(d, len) || d[5] != ELFDATA2LSB) {
        fprintf(stderr, "nm: %s: file format not recognized\n", label);
        return 1;
    }
    int is64 = d[4] == ELFCLASS64;
    uint64_t shoff = 0;
    uint32_t shentsize = 0, shnum = 0;
    if (is64) {
        if (len < sizeof(Eh64)) return 1;
        const Eh64 *e = (const Eh64 *)d;
        shoff = le64(&e->e_shoff); shentsize = le16(&e->e_shentsize);
        shnum = le16(&e->e_shnum);
    } else {
        if (len < sizeof(Eh32)) return 1;
        const Eh32 *e = (const Eh32 *)d;
        shoff = le32(&e->e_shoff); shentsize = le16(&e->e_shentsize);
        shnum = le16(&e->e_shnum);
    }
    if (shnum == 0 || shoff + (uint64_t)shnum * shentsize > len) {
        if (show_header) printf("\n%s: no symbols\n", label);
        return 0;
    }
    /* locate section headers on demand */
    #define SHDR(i) ((i) < shnum ? (const uint8_t *)(d + shoff + (uint64_t)(i) * shentsize) : NULL)
    struct sym *syms = NULL;
    size_t nsym = 0, cap = 0;
    uint32_t want = o->dynsym ? SHT_DYNSYM : SHT_SYMTAB;
    int found = 0;
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t *sh = SHDR(i);
        uint32_t sh_type = is64 ? le32(sh + 4) : le32(sh + 4);
        uint32_t sh_link = is64 ? le32(sh + 40) : le32(sh + 24);
        uint64_t sh_offset = is64 ? le64(sh + 24) : le32(sh + 16);
        uint64_t sh_size = is64 ? le64(sh + 32) : le32(sh + 20);
        uint64_t sh_entsize = is64 ? le64(sh + 56) : le32(sh + 36);
        if (sh_type != want) continue;
        if (sh_link >= shnum) continue;
        const uint8_t *ssh = SHDR(sh_link);
        uint64_t str_off = is64 ? le64(ssh + 24) : le32(ssh + 16);
        uint64_t str_size = is64 ? le64(ssh + 32) : le32(ssh + 20);
        size_t esz = is64 ? sizeof(Sym64) : sizeof(Sym32);
        if (sh_entsize) esz = (size_t)sh_entsize;
        if (sh_offset + sh_size > len || str_off + str_size > len) continue;
        size_t count = (size_t)(sh_size / esz);
        found = 1;
        for (size_t k = 0; k < count; k++) {
            const uint8_t *sp = d + sh_offset + k * esz;
            uint32_t st_name, st_value32, st_size32;
            uint64_t st_value, st_size;
            uint8_t st_info, st_other;
            uint16_t st_shndx;
            if (is64) {
                const Sym64 *sy = (const Sym64 *)sp;
                st_name = le32(&sy->st_name);
                st_info = sy->st_info; st_other = sy->st_other; st_shndx = le16(&sy->st_shndx);
                st_value = le64(&sy->st_value); st_size = le64(&sy->st_size);
            } else {
                const Sym32 *sy = (const Sym32 *)sp;
                st_name = le32(&sy->st_name);
                st_value32 = le32(&sy->st_value); st_size32 = le32(&sy->st_size);
                st_info = sy->st_info; st_other = sy->st_other; st_shndx = le16(&sy->st_shndx);
                st_value = st_value32; st_size = st_size32;
            }
            (void)st_other;
            if (k == 0 || st_name == 0) continue;
            if (st_name >= (uint32_t)str_size) continue;
            const char *name = (const char *)(d + str_off + st_name);
            if (!memchr(name, 0, (size_t)(str_size - st_name))) continue;
            unsigned bind = st_info >> 4;
            unsigned type = st_info & 0xf;
            if (type == STT_SECTION || type == STT_FILE) continue;
            if (o->extern_only && bind == STB_LOCAL) continue;
            int undef = (st_shndx == SHN_UNDEF);
            if (o->undef_only && !undef) continue;
            if (o->defined_only && undef) continue;
            /* --size-sort hides symbols without a size (undefined ones
               and zero-sized aliases), matching GNU nm. */
            if (o->sort_size && st_size == 0) continue;
            char tc;
            int cls = bind == STB_WEAK ? 2 : (bind == STB_GNU_UNIQUE ? 3 : (bind == STB_LOCAL ? 0 : 1));
            if (undef) {
                if (bind == STB_WEAK) tc = 'w';
                else if (bind == STB_LOCAL) tc = 'u';
                else tc = 'U';
            } else if (st_shndx == SHN_ABS) {
                tc = 'A';
            } else if (st_shndx == SHN_COMMON) {
                tc = 'C';
            } else if (st_shndx >= 0xff00) {
                tc = 'N';
            } else if (st_shndx < shnum) {
                const uint8_t *sec = SHDR(st_shndx);
                uint64_t flags = is64 ? le64(sec + 8) : le32(sec + 8);
                uint32_t stype = le32(sec + 4);
                if (type == STT_FUNC) tc = 'T';
                else if (stype == SHT_NOBITS && (flags & SHF_ALLOC)) tc = 'B';
                else if (flags & SHF_EXECINSTR) tc = 'T';
                else if (flags & SHF_ALLOC) tc = (flags & SHF_WRITE) ? 'D' : 'R';
                else if (flags == 0) tc = 'N';
                else tc = '?';
            } else {
                tc = '?';
            }
            if (cls == 2) {
                if (tc == 'T') tc = 'W';
                else if (tc == 'D' || tc == 'B' || tc == 'R') tc = 'V';
                else if (tc == 'A') tc = 'A';
                else if (tc == 'U') tc = 'w';
            } else if (cls == 3) {
                tc = 'u';
            } else if (cls == 0) {
                tc = (char)tolower((unsigned char)tc);
            }
            if (nsym == cap) { cap = cap ? cap * 2 : 256; syms = realloc(syms, cap * sizeof(*syms)); if (!syms) exit(1); }
            syms[nsym].name = (char *)name;
            syms[nsym].value = st_value;
            syms[nsym].size = st_size;
            syms[nsym].typechar = tc;
            syms[nsym].cls = cls;
            syms[nsym].order = nsym;
            nsym++;
        }
        break;
    }
    if (!found) {
        if (show_header) printf("\n%s:\n", label);
        else fprintf(stderr, "nm: %s: no symbols\n", label);
        free(syms);
        return 0;
    }
    if (show_header) printf("\n%s:\n", label);
    if (!o->no_sort) {
        g_sort_opts = o;
        qsort(syms, nsym, sizeof(*syms), qcmp);
    }
    int width = is64 ? 16 : 8;
    for (size_t i = 0; i < nsym; i++) {
        if (o->print_filename) printf("%s:", label);
        print_one(&syms[i], o, width);
    }
    free(syms);
    return 0;
    #undef SHDR
}

static char *resolve_thin_member(const char *archive, const char *name, uint8_t **out, size_t *outlen) {
    uint8_t *d = read_file(name, outlen);
    if (d) { *out = d; return xstrdup(name); }
    const char *slash = strrchr(archive, '/');
    if (slash) {
        size_t dl = (size_t)(slash - archive);
        size_t nl = strlen(name);
        char *p = xmalloc(dl + 1 + nl + 1);
        memcpy(p, archive, dl);
        p[dl] = '/';
        memcpy(p + dl + 1, name, nl + 1);
        d = read_file(p, outlen);
        if (d) { *out = d; return p; }
        free(p);
    }
    *out = NULL;
    return NULL;
}

static int nm_archive(const char *path, const uint8_t *d, size_t len, const struct opts *o, int *errors) {
    int thin = memcmp(d, "!<thin>\n", 8) == 0;
    char *ntab = NULL;
    size_t ntablen = 0;
    size_t pos = 8;
    while (pos + 60 <= len) {
        const uint8_t *h = d + pos;
        if (h[58] != '`' || h[59] != '\n') break;
        char raw[17];
        memcpy(raw, h, 16); raw[16] = 0;
        size_t rl = strlen(raw);
        while (rl && raw[rl-1] == ' ') raw[--rl] = 0;
        size_t msz = 0;
        for (size_t i = 0; i < 10 && h[48+i] != ' '; i++)
            if (isdigit(h[48+i])) msz = msz * 10 + (size_t)(h[48+i] - '0');
        size_t dataoff = pos + 60;
        int special = (strcmp(raw, "/") == 0 || strcmp(raw, "/SYM64/") == 0 || strcmp(raw, "//") == 0);
        if (special) {
            if (dataoff + msz > len) break;
            if (strcmp(raw, "//") == 0) {
                free(ntab);
                ntab = xmalloc(msz + 1);
                memcpy(ntab, d + dataoff, msz);
                ntab[msz] = 0;
                ntablen = msz;
            }
            pos = dataoff + ((msz + 1) & ~(size_t)1);
            continue;
        }
        char namebuf[4096];
        const char *mname = NULL;
        if (raw[0] == '/' && isdigit((unsigned char)raw[1])) {
            size_t off = 0;
            for (const char *p = raw + 1; isdigit((unsigned char)*p); p++) off = off * 10 + (size_t)(*p - '0');
            if (ntab && off < ntablen) {
                size_t e = off;
                while (e < ntablen && ntab[e] != '\n') e++;
                size_t n = e - off;
                if (n > 0 && ntab[off + n - 1] == '/') n--;
                if (n >= sizeof namebuf) n = sizeof namebuf - 1;
                memcpy(namebuf, ntab + off, n); namebuf[n] = 0;
                mname = namebuf;
            }
        }
        if (!mname) {
            size_t n = rl;
            if (n && raw[n-1] == '/') n--;
            if (n >= sizeof namebuf) n = sizeof namebuf - 1;
            memcpy(namebuf, raw, n); namebuf[n] = 0;
            mname = namebuf;
        }
        const uint8_t *mdata = NULL;
        size_t mlen = 0;
        uint8_t *owned = NULL;
        char *resolved = NULL;
        if (thin) {
            resolved = resolve_thin_member(path, mname, &owned, &mlen);
            if (!resolved) {
                fprintf(stderr, "nm: %s: cannot open member '%s'\n", path, mname);
                (*errors)++;
                pos += 60;
                continue;
            }
            mdata = owned;
            mname = resolved;
            pos += 60;
        } else {
            if (dataoff + msz > len) break;
            mdata = d + dataoff;
            mlen = msz;
            pos = dataoff + ((msz + 1) & ~(size_t)1);
        }
        if (is_elf(mdata, mlen)) {
            if (nm_elf(mname, mdata, mlen, o, 1) != 0) (*errors)++;
        }
        free(owned);
        free(resolved);
    }
    free(ntab);
    return 0;
}

static int nm_file(const char *path, const struct opts *o) {
    size_t len = 0;
    uint8_t *d = read_file(path, &len);
    if (!d) {
        fprintf(stderr, "nm: '%s': %s\n", path, strerror(errno));
        return 1;
    }
    int rc = 0;
    if (len >= 8 && memcmp(d, "!<arch>\n", 8) == 0) {
        int errors = 0;
        nm_archive(path, d, len, o, &errors);
        rc = errors ? 1 : 0;
    } else if (len >= 8 && memcmp(d, "!<thin>\n", 8) == 0) {
        int errors = 0;
        nm_archive(path, d, len, o, &errors);
        rc = errors ? 1 : 0;
    } else {
        rc = nm_elf(path, d, len, o, 0);
    }
    free(d);
    return rc;
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    struct opts o;
    memset(&o, 0, sizeof o);
    o.radix = 16;
    char **files = xmalloc((size_t)argc * sizeof(char *));
    int nfiles = 0;
    int endopts = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--version") == 0 || strcmp(a, "-V") == 0) {
            printf("GNU nm (GNU Binutils) 2.44\n");
            return 0;
        }
        if (!endopts && a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "--") == 0) { endopts = 1; continue; }
            if (strcmp(a, "--numeric-sort") == 0) { o.numeric = 1; continue; }
            if (strcmp(a, "--size-sort") == 0) { o.sort_size = 1; continue; }
            if (strcmp(a, "--undefined-only") == 0) { o.undef_only = 1; continue; }
            if (strcmp(a, "--defined-only") == 0) { o.defined_only = 1; continue; }
            if (strcmp(a, "--extern-only") == 0) { o.extern_only = 1; continue; }
            if (strcmp(a, "--dynamic") == 0) { o.dynsym = 1; continue; }
            if (strcmp(a, "--print-file-name") == 0) { o.print_filename = 1; continue; }
            if (strcmp(a, "--no-sort") == 0) { o.no_sort = 1; continue; }
            if (strcmp(a, "--reverse-sort") == 0) { o.reverse = 1; continue; }
            if (strncmp(a, "--radix=", 8) == 0) {
                const char *r = a + 8;
                o.radix = (r[0] == 'd') ? 10 : (r[0] == 'o' ? 8 : 16);
                continue;
            }
            if (a[0] == '-' && a[1] == '-') continue; /* ignore unknown long opts */
            for (const char *p = a + 1; *p; p++) {
                switch (*p) {
                case 'n': case 'v': o.numeric = 1; break;
                case 'S': o.size = 1; break;
                case 'u': o.undef_only = 1; break;
                case 'U': o.defined_only = 1; break;
                case 'g': o.extern_only = 1; break;
                case 'D': o.dynsym = 1; break;
                case 'A': case 'o': o.print_filename = 1; break;
                case 'p': o.no_sort = 1; break;
                case 'r': o.reverse = 1; break;
                case 't': {
                    const char *r = p[1] ? p + 1 : (i + 1 < argc ? argv[++i] : "x");
                    o.radix = (r[0] == 'd') ? 10 : (r[0] == 'o' ? 8 : 16);
                    /* Jump to the last character so the enclosing for()
                       advances onto the terminator and stops; walking past
                       it reads neighbouring argv bytes. */
                    p += strlen(p) - 1;
                    break;
                }
                case 'C': case 'l': case 'a': case 'P': break;
                default: break;
                }
            }
        } else {
            files[nfiles++] = argv[i];
        }
    }
    if (nfiles == 0) files[nfiles++] = (char *)"a.out";
    int rc = 0;
    for (int i = 0; i < nfiles; i++) {
        if (nm_file(files[i], &o) != 0) rc = 1;
    }
    free(files);
    return rc;
}
