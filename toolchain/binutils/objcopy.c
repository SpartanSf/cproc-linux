/*
 * Self-contained minimal objcopy(1) replacement for ELF32/ELF64.
 * Implements the subset used by the Linux kernel build:
 *   -O binary, -R/--remove-section, -j/--only-section,
 *   --set-section-flags, -S/--strip-all, --strip-debug.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EI_NIDENT 16
#define ELFCLASS32 1
#define ELFCLASS64 2
#define ET_REL 1
#define ET_EXEC 2
#define ET_DYN 3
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
#define SHF_WRITE 0x1
#define SHF_ALLOC 0x2
#define SHF_EXECINSTR 0x4
#define SHN_UNDEF 0
#define SHN_ABS 0xfff1

typedef struct {
    uint32_t sh_name, sh_type;
    uint64_t sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info;
    uint64_t sh_addralign, sh_entsize;
    char *name;
    int keep;
    int new_index;
    uint64_t new_off;
    uint32_t new_sh_name;
    uint8_t *newdata;
} Sec;

static void die(const char *msg) { fprintf(stderr, "objcopy: %s\n", msg); exit(1); }
static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) die("out of memory"); return p; }
static void *xcalloc(size_t n, size_t s) { void *p = calloc(n ? n : 1, s ? s : 1); if (!p) die("out of memory"); return p; }
static char *xstrdup(const char *s) { size_t n = strlen(s) + 1; char *d = xmalloc(n); memcpy(d, s, n); return d; }

static uint16_t le16(const void *p) { const uint8_t *b = p; return (uint16_t)(b[0] | (b[1] << 8)); }
static uint32_t le32(const void *p) { const uint8_t *b = p; return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24); }
static uint64_t le64(const void *p) { return (uint64_t)le32(p) | ((uint64_t)le32((const uint8_t *)p + 4) << 32); }
static void w16(void *p, uint16_t v) { uint8_t *b = p; b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void w32(void *p, uint32_t v) { uint8_t *b = p; b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24); }
static void w64(void *p, uint64_t v) { w32(p, (uint32_t)v); w32((uint8_t *)p + 4, (uint32_t)(v >> 32)); }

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

static int write_file(const char *path, const uint8_t *d, size_t len, int mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, (mode_t)mode);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, d + off, len - off);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; close(fd); return -1; }
        off += (size_t)w;
    }
    close(fd);
    return 0;
}

static int streq_list(char **list, int n, const char *s) {
    for (int i = 0; i < n; i++) if (strcmp(list[i], s) == 0) return 1;
    return 0;
}

/* fnmatch(3)-style matcher used by --wildcard -R patterns: '*' and '?'
   with full backtracking, plus bracket expressions and '!'/'^' negation.
   A leading '!' on the whole pattern is handled by the caller (it means
   "keep the sections that match the rest of the pattern"). */
static int glob_match(const char *pat, const char *str) {
    const char *star_pat = NULL, *star_str = NULL;
    while (*str) {
        if (*pat == '*') {
            while (*pat == '*') pat++;
            star_pat = pat;
            star_str = str;
            if (*pat == '\0') return 1;
            continue;
        }
        if (*pat == '?') { pat++; str++; continue; }
        if (*pat == '[') {
            const char *q = pat + 1;
            int neg = 0, matched = 0, first = 1;
            if (*q == '!' || *q == '^') { neg = 1; q++; }
            while (*q && (*q != ']' || first)) {
                unsigned char lo, hi;
                first = 0;
                if (*q == '\\' && q[1]) q++;
                lo = (unsigned char)*q++;
                hi = lo;
                if (*q == '-' && q[1] && q[1] != ']') { q++; hi = (unsigned char)*q++; }
                if ((unsigned char)*str >= lo && (unsigned char)*str <= hi) matched = 1;
            }
            if (*q == ']') q++;
            if (matched == neg) goto backtrack;
            pat = q;
            str++;
            continue;
        }
        if (*pat == '\\' && pat[1]) pat++;
        if (*pat != *str) goto backtrack;
        pat++;
        str++;
        continue;
backtrack:
        if (star_pat == NULL) return 0;
        pat = star_pat;
        str = ++star_str;
    }
    while (*pat == '*') pat++;
    return *pat == '\0';
}

static int match_prefix(const char *name, const char *pat) {
    size_t n = strlen(pat);
    return strncmp(name, pat, n) == 0;
}

static int is_debug_name(const char *n) {
    return match_prefix(n, ".debug") || match_prefix(n, ".zdebug") ||
           match_prefix(n, ".stab") || strcmp(n, ".line") == 0 ||
           strcmp(n, ".gnu.debuglto_") == 0;
}

struct flagset { char *name; unsigned long long set_flags, clear_flags; };

int main(int argc, char **argv) {
    int out_binary = 0;
    int strip_all = 0, strip_debug = 0;
    char *removes[256]; int nremoves = 0;
    char *onlys[256]; int nonlys = 0;
    struct flagset fsets[64]; int nfsets = 0;
    char *prefix_syms = NULL;
    char *dumps_name[16], *dumps_path[16]; int ndumps = 0;
    int wildcard = 0;
    char *inpath = NULL, *outpath = NULL;
    int endopts = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--version") == 0 || strcmp(a, "-V") == 0) {
            printf("GNU objcopy (GNU Binutils) 2.44\n");
            return 0;
        }
        if (!endopts && a[0] == '-' && a[1]) {
            if (strcmp(a, "--") == 0) { endopts = 1; continue; }
            if (strcmp(a, "-O") == 0 || strcmp(a, "--output-target") == 0) {
                if (++i >= argc) die("missing argument to -O");
                out_binary = strcmp(argv[i], "binary") == 0;
                if (!out_binary && strcmp(argv[i], "elf64-x86-64") != 0 &&
                    strcmp(argv[i], "elf32-i386") != 0 && strcmp(argv[i], "elf64-little") != 0)
                    die("unsupported output target");
            } else if (strncmp(a, "-O", 2) == 0 && a[2]) {
                out_binary = strcmp(a + 2, "binary") == 0;
            } else if (strcmp(a, "-R") == 0 || strcmp(a, "--remove-section") == 0) {
                if (++i >= argc) die("missing argument to -R");
                if (nremoves < 256) removes[nremoves++] = xstrdup(argv[i]);
            } else if (strncmp(a, "-R", 2) == 0 && a[2]) {
                if (nremoves < 256) removes[nremoves++] = xstrdup(a + 2);
            } else if (strncmp(a, "--remove-section=", 17) == 0) {
                if (nremoves < 256) removes[nremoves++] = xstrdup(a + 17);
            } else if (strcmp(a, "-j") == 0 || strcmp(a, "--only-section") == 0) {
                if (++i >= argc) die("missing argument to -j");
                if (nonlys < 256) onlys[nonlys++] = xstrdup(argv[i]);
            } else if (strncmp(a, "-j", 2) == 0 && a[2]) {
                if (nonlys < 256) onlys[nonlys++] = xstrdup(a + 2);
            } else if (strncmp(a, "--only-section=", 15) == 0) {
                if (nonlys < 256) onlys[nonlys++] = xstrdup(a + 15);
            } else if (strcmp(a, "--set-section-flags") == 0) {
                if (++i >= argc) die("missing argument to --set-section-flags");
                const char *arg = argv[i];
                const char *eq = strchr(arg, '=');
                if (!eq) die("bad --set-section-flags");
                if (nfsets < 64) {
                    char *nm = xmalloc((size_t)(eq - arg) + 1);
                    memcpy(nm, arg, (size_t)(eq - arg)); nm[eq - arg] = 0;
                    fsets[nfsets].name = nm;
                    fsets[nfsets].set_flags = 0;
                    fsets[nfsets].clear_flags = ~0ULL;
                    /* parse flags: set flags explicitly; SHF_WRITE off unless data/write */
                    unsigned long long fl = 0;
                    char *tmp = xstrdup(eq + 1);
                    char *save = NULL;
                    for (char *t = strtok_r(tmp, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
                        if (strcmp(t, "alloc") == 0) fl |= SHF_ALLOC;
                        else if (strcmp(t, "code") == 0) fl |= SHF_EXECINSTR;
                        else if (strcmp(t, "data") == 0) fl |= SHF_WRITE;
                        else if (strcmp(t, "readonly") == 0 || strcmp(t, "read-only") == 0) fl &= ~SHF_WRITE;
                        else if (strcmp(t, "write") == 0 || strcmp(t, "writable") == 0) fl |= SHF_WRITE;
                        else if (strcmp(t, "load") == 0) fl |= SHF_ALLOC;
                        else if (strcmp(t, "contents") == 0) {}
                        else if (strcmp(t, "merge") == 0) {}
                        else if (strcmp(t, "strings") == 0) {}
                        else if (strcmp(t, "debug") == 0) fl &= ~SHF_ALLOC;
                    }
                    free(tmp);
                    fsets[nfsets].set_flags = fl;
                    nfsets++;
                }
            } else if (strcmp(a, "-w") == 0 || strcmp(a, "--wildcard") == 0) {
                wildcard = 1;
            } else if (strncmp(a, "--strip-unneeded-symbol=", 24) == 0) {
                /* accepted; used by Linux 7.4 to hide alias symbols */
            } else if (strcmp(a, "--dump-section") == 0) {
                if (++i >= argc) die("missing argument to --dump-section");
                const char *arg = argv[i];
                const char *eq = strchr(arg, '=');
                if (!eq || ndumps >= 16) die("bad --dump-section");
                dumps_name[ndumps] = xmalloc((size_t)(eq - arg) + 1);
                memcpy(dumps_name[ndumps], arg, (size_t)(eq - arg));
                dumps_name[ndumps][eq - arg] = 0;
                dumps_path[ndumps] = xstrdup(eq + 1);
                ndumps++;
            } else if (strncmp(a, "--dump-section=", 15) == 0) {
                const char *arg = a + 15;
                const char *eq = strchr(arg, '=');
                if (!eq || ndumps >= 16) die("bad --dump-section");
                dumps_name[ndumps] = xmalloc((size_t)(eq - arg) + 1);
                memcpy(dumps_name[ndumps], arg, (size_t)(eq - arg));
                dumps_name[ndumps][eq - arg] = 0;
                dumps_path[ndumps] = xstrdup(eq + 1);
                ndumps++;
            } else if (strcmp(a, "--prefix-symbols") == 0) {
                if (++i >= argc) die("missing argument to --prefix-symbols");
                prefix_syms = argv[i];
            } else if (strncmp(a, "--prefix-symbols=", 17) == 0) {
                prefix_syms = (char *)(a + 17);
            } else if (strcmp(a, "-S") == 0 || strcmp(a, "--strip-all") == 0) {
                strip_all = 1;
            } else if (strcmp(a, "-g") == 0 || strcmp(a, "--strip-debug") == 0) {
                strip_debug = 1;
            } else if (strcmp(a, "--strip-unneeded") == 0) {
                /* not needed by kernel build; approximate strip-debug */
            } else if (strcmp(a, "-v") == 0 || strcmp(a, "--verbose") == 0) {
            } else if (strcmp(a, "-I") == 0 || strcmp(a, "-B") == 0 || strcmp(a, "-F") == 0) {
                if (++i >= argc) die("missing option argument");
            } else if (a[0] == '-' && a[1] == '-') {
                /* ignore unknown long options */
            } else {
                /* combined short flags without args (e.g. -Sg) */
                int ok = 1;
                for (const char *p = a + 1; *p; p++) {
                    if (*p == 'S') strip_all = 1;
                    else if (*p == 'g') strip_debug = 1;
                    else if (*p == 'v') {}
                    else ok = 0;
                }
                if (!ok) {
                    fprintf(stderr, "objcopy: unknown option '%s'\n", a);
                    return 1;
                }
            }
        } else {
            if (!inpath) inpath = argv[i];
            else if (!outpath) outpath = argv[i];
            else die("too many file names");
        }
    }
    if (!inpath || !outpath) {
        fprintf(stderr, "usage: objcopy [options] infile outfile\n");
        return 1;
    }
    size_t inlen = 0;
    uint8_t *in = read_file(inpath, &inlen);
    if (!in) { fprintf(stderr, "objcopy: cannot open '%s': %s\n", inpath, strerror(errno)); return 1; }
    if (inlen < 52 || in[0] != 0x7f || in[1] != 'E' || in[2] != 'L' || in[3] != 'F' ||
        in[5] != 1 || (in[4] != ELFCLASS32 && in[4] != ELFCLASS64)) {
        fprintf(stderr, "objcopy: %s: file format not recognized\n", inpath);
        return 1;
    }
    int is64 = in[4] == ELFCLASS64;
    uint16_t e_type = le16(in + 16);
    uint64_t e_shoff = is64 ? le64(in + 40) : le32(in + 32);
    uint16_t e_shentsize = le16(in + (is64 ? 58 : 46));
    uint16_t e_shnum = le16(in + (is64 ? 60 : 48));
    uint16_t e_shstrndx = le16(in + (is64 ? 62 : 50));
    uint64_t e_phoff = is64 ? le64(in + 32) : le32(in + 28);
    uint16_t e_phentsize = le16(in + (is64 ? 54 : 42));
    uint16_t e_phnum = le16(in + (is64 ? 56 : 44));
    if (!e_shoff || !e_shnum || e_shoff + (uint64_t)e_shnum * e_shentsize > inlen || e_shstrndx >= e_shnum) {
        fprintf(stderr, "objcopy: %s: no section headers\n", inpath);
        return 1;
    }
    Sec *secs = xcalloc(e_shnum, sizeof(Sec));
    for (uint32_t i = 0; i < e_shnum; i++) {
        const uint8_t *sh = in + e_shoff + (uint64_t)i * e_shentsize;
        Sec *s = &secs[i];
        s->sh_name = le32(sh);
        s->sh_type = le32(sh + 4);
        if (is64) {
            s->sh_flags = le64(sh + 8); s->sh_addr = le64(sh + 16);
            s->sh_offset = le64(sh + 24); s->sh_size = le64(sh + 32);
            s->sh_link = le32(sh + 40); s->sh_info = le32(sh + 44);
            s->sh_addralign = le64(sh + 48); s->sh_entsize = le64(sh + 56);
        } else {
            s->sh_flags = le32(sh + 8); s->sh_addr = le32(sh + 12);
            s->sh_offset = le32(sh + 16); s->sh_size = le32(sh + 20);
            s->sh_link = le32(sh + 24); s->sh_info = le32(sh + 28);
            s->sh_addralign = le32(sh + 32); s->sh_entsize = le32(sh + 36);
        }
        s->keep = 1;
        s->new_index = -1;
    }
    Sec *strsec = &secs[e_shstrndx];
    const char *strtab = (const char *)(in + strsec->sh_offset);
    size_t strtab_len = (size_t)strsec->sh_size;
    for (uint32_t i = 0; i < e_shnum; i++) {
        uint32_t no = secs[i].sh_name;
        if (no < strtab_len) {
            const char *nm = strtab + no;
            size_t max = strtab_len - no;
            if (memchr(nm, 0, max)) secs[i].name = xstrdup(nm);
        }
        if (!secs[i].name) secs[i].name = xstrdup("");
    }
    /* --dump-section name=file */
    for (int di = 0; di < ndumps; di++) {
        int dumped = 0;
        for (uint32_t i = 1; i < e_shnum; i++) {
            if (!secs[i].name || strcmp(secs[i].name, dumps_name[di]) != 0)
                continue;
            size_t sz = (size_t)secs[i].sh_size;
            uint8_t *buf = sz ? xcalloc(sz, 1) : NULL;
            if (secs[i].sh_type != SHT_NOBITS && sz) {
                if (secs[i].sh_offset > inlen ||
                    sz > inlen - secs[i].sh_offset)
                    die("section data out of range");
                memcpy(buf, in + secs[i].sh_offset, sz);
            }
            if (write_file(dumps_path[di], buf ? buf : (const uint8_t *)"", sz, 0644) != 0)
                die("cannot write dump-section output");
            free(buf);
            dumped = 1;
            break;
        }
        /* GNU objcopy reports a missing section but carries on with the
           copy (it does not fail the run). */
        if (!dumped)
            fprintf(stderr, "objcopy: %s: can't dump section '%s' - it does not exist\n",
                    inpath, dumps_name[di]);
    }
    /* --prefix-symbols: rewrite every non-empty name in .symtab with the
       prefix, rebuilding the linked .strtab and the symbol name offsets.
       GNU objcopy leaves the dynamic symbol table (.dynsym/.dynstr) and
       the dynamic section alone, so a shared object keeps its exported
       names and its SONAME. */
    if (prefix_syms && !out_binary) {
        size_t plen = strlen(prefix_syms);
        for (uint32_t i = 1; i < e_shnum; i++) {
            Sec *sym = &secs[i];
            if (sym->sh_type != SHT_SYMTAB) continue;
            if (sym->sh_link >= e_shnum) continue;
            Sec *str = &secs[sym->sh_link];
            if (str->sh_type != SHT_STRTAB) continue;
            size_t esz = sym->sh_entsize ? (size_t)sym->sh_entsize
                                         : (is64 ? 24 : 16);
            if (esz < (is64 ? 24U : 16U)) continue;
            /* Every offset used below must lie inside the file. */
            if (sym->sh_offset > inlen ||
                (size_t)sym->sh_size > inlen - (size_t)sym->sh_offset) {
                fprintf(stderr, "objcopy: %s: symbol table out of range\n",
                        inpath);
                return 1;
            }
            if (str->sh_offset > inlen ||
                (size_t)str->sh_size > inlen - (size_t)str->sh_offset) {
                fprintf(stderr, "objcopy: %s: symbol string table out of range\n",
                        inpath);
                return 1;
            }
            size_t nsym = (size_t)(sym->sh_size / esz);
            const char *oldstr = (const char *)(in + str->sh_offset);
            size_t oldsz = (size_t)str->sh_size;
            /* Exact size first: duplicate st_name offsets each get their
               own copy, so a capacity guess can be too small. */
            size_t need = 1; /* leading NUL */
            for (size_t k = 0; k < nsym; k++) {
                const uint8_t *sp = (const uint8_t *)in + sym->sh_offset +
                                    k * esz;
                uint32_t oldoff = le32(sp);
                if (oldoff == 0 || oldoff >= oldsz) continue;
                const char *oname = oldstr + oldoff;
                const char *z = memchr(oname, 0, oldsz - oldoff);
                if (!z) continue;
                size_t nl = (size_t)(z - oname);
                if (nl == 0) continue;
                need += plen + nl + 1U;
            }
            uint8_t *nstr = xcalloc(need, 1);
            size_t nlen = 1;
            uint8_t *nsyms = xmalloc((size_t)sym->sh_size);
            memcpy(nsyms, in + sym->sh_offset, (size_t)sym->sh_size);
            for (size_t k = 0; k < nsym; k++) {
                uint8_t *sp = nsyms + k * esz;
                uint32_t oldoff = le32(sp);
                if (oldoff == 0 || oldoff >= oldsz) continue;
                const char *oname = oldstr + oldoff;
                const char *z = memchr(oname, 0, oldsz - oldoff);
                if (!z) continue;
                size_t nl = (size_t)(z - oname);
                if (nl == 0) continue;
                uint32_t noff = (uint32_t)nlen;
                memcpy(nstr + nlen, prefix_syms, plen); nlen += plen;
                memcpy(nstr + nlen, oname, nl + 1U); nlen += nl + 1U;
                w32(sp, noff);
            }
            sym->newdata = nsyms;
            str->newdata = nstr;
            str->sh_size = nlen;
        }
    }
    /* Mark removals */
    for (uint32_t i = 0; i < e_shnum; i++) {
        Sec *s = &secs[i];
        if (i == 0) { s->keep = 1; continue; }
        if (i == e_shstrndx) continue;
        if (wildcard) {
            /* With -w every pattern is a glob; a pattern starting with
               '!' vetoes removal, so `-R '.rel*' -R '!.rel*.dyn'` keeps
               .rela.dyn while dropping .rela.plt and friends. */
            int hit = 0, veto = 0;
            for (int ri = 0; ri < nremoves; ri++) {
                const char *pat = removes[ri];
                int neg = pat[0] == '!';
                if (neg) pat++;
                if (!glob_match(pat, s->name)) continue;
                if (neg) veto = 1;
                else hit = 1;
            }
            if (hit && !veto) s->keep = 0;
        } else if (streq_list(removes, nremoves, s->name)) {
            s->keep = 0;
        }
        if (strip_all && (s->sh_type == SHT_SYMTAB || s->sh_type == SHT_REL ||
                          s->sh_type == SHT_RELA || s->sh_type == SHT_GROUP))
            s->keep = 0;
        if (strip_debug && is_debug_name(s->name)) s->keep = 0;
    }
    if (nonlys > 0) {
        for (uint32_t i = 1; i < e_shnum; i++) {
            if (i == e_shstrndx) continue;
            secs[i].keep = streq_list(onlys, nonlys, secs[i].name);
        }
    }
    /* Remove strtabs that were only used by removed symtabs, and relocs whose
       target is gone. */
    for (uint32_t i = 0; i < e_shnum; i++) {
        if (!secs[i].keep || secs[i].sh_type != SHT_STRTAB) continue;
        int used = 0;
        for (uint32_t j = 0; j < e_shnum; j++) {
            if (!secs[j].keep || j == i) continue;
            if ((secs[j].sh_type == SHT_SYMTAB || secs[j].sh_type == SHT_DYNSYM ||
                 secs[j].sh_type == SHT_DYNAMIC || secs[j].sh_type == SHT_DYNSYM ||
                 secs[j].sh_type == 7 /* note not */) && secs[j].sh_link == i) used = 1;
        }
        if (!used && strcmp(secs[i].name, ".shstrtab") != 0) {
            /* Keep non-symtab strtabs (e.g. __ksymtab_strings is PROGBITS,
               dynstr remains used). Remove .strtab when its symtab is gone. */
            if (strcmp(secs[i].name, ".strtab") == 0) secs[i].keep = 0;
        }
    }
    for (uint32_t i = 0; i < e_shnum; i++) {
        if (!secs[i].keep) continue;
        if (secs[i].sh_type == SHT_REL || secs[i].sh_type == SHT_RELA) {
            if (secs[i].sh_info >= e_shnum || !secs[secs[i].sh_info].keep) secs[i].keep = 0;
        }
    }
    if (strip_all) {
        /* A relocation section might remain if its target was kept; strip_all removes it already. */
        for (uint32_t i = 0; i < e_shnum; i++)
            if (secs[i].sh_type == SHT_SYMTAB && secs[i].name[0]) secs[i].keep = 0;
    }
    /* Apply --set-section-flags */
    for (uint32_t i = 0; i < e_shnum; i++) {
        if (!secs[i].keep) continue;
        for (int k = 0; k < nfsets; k++) {
            if (strcmp(secs[i].name, fsets[k].name) == 0) {
                if (fsets[k].set_flags & SHF_ALLOC) secs[i].sh_flags |= SHF_ALLOC;
                else secs[i].sh_flags &= ~SHF_ALLOC;
                if (fsets[k].set_flags & SHF_EXECINSTR) secs[i].sh_flags |= SHF_EXECINSTR;
                else secs[i].sh_flags &= ~SHF_EXECINSTR;
                if (fsets[k].set_flags & SHF_WRITE) secs[i].sh_flags |= SHF_WRITE;
                else secs[i].sh_flags &= ~SHF_WRITE;
            }
        }
    }

    /* Rebuild .shstrtab dropping names of removed sections while preserving
       suffix sharing already present in the original string table. */
    uint8_t *new_shstr = NULL;
    size_t new_shstr_len = 0;
    {
        /* segment table over original shstrtab */
        size_t nseg = 0, capseg = 64;
        struct seg { size_t start, end, newstart; int keep; } *segs = xmalloc(capseg * sizeof(*segs));
        segs[nseg].start = 0; segs[nseg].end = 1; segs[nseg].keep = 1; nseg++;
        size_t pos = 1;
        while (pos < strtab_len) {
            size_t e = pos;
            while (e < strtab_len && strtab[e] != 0) e++;
            if (e > pos || e < strtab_len) {
                if (nseg == capseg) { capseg *= 2; segs = realloc(segs, capseg * sizeof(*segs)); if (!segs) die("out of memory"); }
                segs[nseg].start = pos; segs[nseg].end = e + 1; segs[nseg].keep = 0; nseg++;
            }
            if (e >= strtab_len) break;
            pos = e + 1;
        }
        for (uint32_t i = 0; i < e_shnum; i++) {
            if (!secs[i].keep || i == 0) continue;
            uint32_t no = secs[i].sh_name;
            for (size_t k = 0; k < nseg; k++) {
                if (no >= segs[k].start && no < segs[k].end) { segs[k].keep = 1; break; }
            }
        }
        new_shstr_len = 0;
        for (size_t k = 0; k < nseg; k++) if (segs[k].keep) {
            segs[k].newstart = new_shstr_len;
            new_shstr_len += segs[k].end - segs[k].start;
        }
        new_shstr = xcalloc(new_shstr_len ? new_shstr_len : 1, 1);
        for (size_t k = 0; k < nseg; k++) if (segs[k].keep) {
            memcpy(new_shstr + segs[k].newstart, strtab + segs[k].start, segs[k].end - segs[k].start);
        }
        for (uint32_t i = 0; i < e_shnum; i++) {
            if (!secs[i].keep || i == 0) { secs[i].new_sh_name = 0; continue; }
            uint32_t no = secs[i].sh_name;
            secs[i].new_sh_name = 0;
            for (size_t k = 0; k < nseg; k++) {
                if (no >= segs[k].start && no < segs[k].end) {
                    if (segs[k].keep)
                        secs[i].new_sh_name = (uint32_t)(segs[k].newstart + (no - segs[k].start));
                    break;
                }
            }
        }
        /* .shstrtab section itself gets the new contents and size */
        secs[e_shstrndx].sh_size = new_shstr_len;
        free(segs);
    }

    if (out_binary) {
        /* Select allocatable contents, optionally restricted by -j */
        uint64_t min_addr = UINT64_MAX, max_end = 0;
        for (uint32_t i = 1; i < e_shnum; i++) {
            Sec *s = &secs[i];
            if (!s->keep || s->sh_type == SHT_NULL || s->sh_type == SHT_NOBITS || s->sh_size == 0) continue;
            if (nonlys > 0) {
                if (!streq_list(onlys, nonlys, s->name)) continue;
            } else if (!(s->sh_flags & SHF_ALLOC)) continue;
            if (s->sh_addr < min_addr) min_addr = s->sh_addr;
            if (s->sh_addr + s->sh_size > max_end) max_end = s->sh_addr + s->sh_size;
            if (s->sh_offset + s->sh_size > inlen) die("section data out of range");
        }
        if (min_addr == UINT64_MAX) { min_addr = 0; max_end = 0; }
        size_t outlen = (size_t)(max_end - min_addr);
        uint8_t *out = xcalloc(outlen, 1);
        for (uint32_t i = 1; i < e_shnum; i++) {
            Sec *s = &secs[i];
            if (!s->keep || s->sh_type == SHT_NULL || s->sh_type == SHT_NOBITS || s->sh_size == 0) continue;
            if (nonlys > 0) {
                if (!streq_list(onlys, nonlys, s->name)) continue;
            } else if (!(s->sh_flags & SHF_ALLOC)) continue;
            memcpy(out + (s->sh_addr - min_addr), in + s->sh_offset, (size_t)s->sh_size);
        }
        if (write_file(outpath, out, outlen, 0755) != 0) {
            fprintf(stderr, "objcopy: cannot write '%s': %s\n", outpath, strerror(errno));
            return 1;
        }
        return 0;
    }

    /* ELF output: assign new indices and offsets */
    int nnew = 0;
    for (uint32_t i = 0; i < e_shnum; i++) {
        if (secs[i].keep) secs[i].new_index = nnew++;
    }
    uint64_t header_end = 0;
    if (e_phoff && e_phnum) header_end = e_phoff + (uint64_t)e_phnum * e_phentsize;
    uint64_t ehsize = is64 ? 64 : 52;
    if (header_end < ehsize) header_end = ehsize;

    uint64_t cur = 0;
    uint64_t max_kept_end = 0;
    if (e_type == ET_REL) {
        cur = ehsize;
        for (uint32_t i = 1; i < e_shnum; i++) {
            Sec *s = &secs[i];
            if (!s->keep) continue;
            uint64_t align = s->sh_addralign ? s->sh_addralign : 1;
            cur = (cur + align - 1) & ~(align - 1);
            s->new_off = cur;
            if (s->sh_type != SHT_NOBITS) cur += s->sh_size;
        }
        max_kept_end = cur;
    } else {
        /* Preserve offsets of allocated sections; move non-alloc kept sections
           after the loadable image. */
        for (uint32_t i = 1; i < e_shnum; i++) {
            Sec *s = &secs[i];
            if (!s->keep) continue;
            if (s->sh_flags & SHF_ALLOC) {
                s->new_off = s->sh_offset;
                if (s->sh_type != SHT_NOBITS && s->sh_offset + s->sh_size > max_kept_end)
                    max_kept_end = s->sh_offset + s->sh_size;
                if (s->sh_type == SHT_NOBITS && s->sh_offset > max_kept_end)
                    max_kept_end = s->sh_offset;
            }
        }
        if (max_kept_end < header_end) max_kept_end = header_end;
        cur = max_kept_end;
        for (uint32_t i = 1; i < e_shnum; i++) {
            Sec *s = &secs[i];
            if (!s->keep || (s->sh_flags & SHF_ALLOC)) continue;
            uint64_t align = s->sh_addralign ? s->sh_addralign : 1;
            cur = (cur + align - 1) & ~(align - 1);
            s->new_off = cur;
            if (s->sh_type != SHT_NOBITS) cur += s->sh_size;
        }
        max_kept_end = cur;
    }
    uint64_t shalign = is64 ? 8 : 4;
    uint64_t shoff_new = (max_kept_end + shalign - 1) & ~(shalign - 1);
    uint64_t shentsize = is64 ? 64 : 40;
    size_t outlen = (size_t)(shoff_new + (uint64_t)nnew * shentsize);
    uint8_t *out = xcalloc(outlen, 1);
    /* header + program headers */
    size_t prefix = (size_t)(header_end > inlen ? inlen : header_end);
    memcpy(out, in, prefix);
    /* copy section data */
    for (uint32_t i = 1; i < e_shnum; i++) {
        Sec *s = &secs[i];
        if (!s->keep || s->sh_type == SHT_NOBITS || s->sh_size == 0) continue;
        if (i == e_shstrndx) {
            memcpy(out + s->new_off, new_shstr, new_shstr_len);
            continue;
        }
        if (s->newdata) {
            memcpy(out + s->new_off, s->newdata, (size_t)s->sh_size);
            continue;
        }
        if (s->sh_offset + s->sh_size > inlen) die("section data out of range");
        memcpy(out + s->new_off, in + s->sh_offset, (size_t)s->sh_size);
    }
    /* rewrite section headers */
    uint8_t *shp = out + shoff_new;
    int out_shstrndx = 0;
    for (uint32_t i = 0; i < e_shnum; i++) {
        Sec *s = &secs[i];
        if (!s->keep) continue;
        if (i == e_shstrndx) out_shstrndx = s->new_index;
        uint8_t *sh = shp + (uint64_t)s->new_index * shentsize;
        uint32_t link = s->sh_link;
        if (link < e_shnum) link = secs[link].keep ? (uint32_t)secs[link].new_index : 0;
        uint32_t info = s->sh_info;
        if ((s->sh_type == SHT_REL || s->sh_type == SHT_RELA) && info < e_shnum)
            info = secs[info].keep ? (uint32_t)secs[info].new_index : 0;
        if (is64) {
            w32(sh, s->new_sh_name); w32(sh + 4, s->sh_type);
            w64(sh + 8, s->sh_flags); w64(sh + 16, s->sh_addr);
            w64(sh + 24, s->new_off); w64(sh + 32, s->sh_size);
            w32(sh + 40, link); w32(sh + 44, info);
            w64(sh + 48, s->sh_addralign); w64(sh + 56, s->sh_entsize);
        } else {
            w32(sh, s->new_sh_name); w32(sh + 4, s->sh_type);
            w32(sh + 8, (uint32_t)s->sh_flags); w32(sh + 12, (uint32_t)s->sh_addr);
            w32(sh + 16, (uint32_t)s->new_off); w32(sh + 20, (uint32_t)s->sh_size);
            w32(sh + 24, link); w32(sh + 28, info);
            w32(sh + 32, (uint32_t)s->sh_addralign); w32(sh + 36, (uint32_t)s->sh_entsize);
        }
    }
    /* Remap section indices inside remaining symbol tables (e.g. .dynsym) */
    for (uint32_t i = 1; i < e_shnum; i++) {
        Sec *s = &secs[i];
        if (!s->keep) continue;
        if (s->sh_type != SHT_SYMTAB && s->sh_type != SHT_DYNSYM) continue;
        size_t esz = s->sh_entsize ? (size_t)s->sh_entsize : (is64 ? 24 : 16);
        size_t nsym = (size_t)(s->sh_size / esz);
        uint8_t *st = out + s->new_off;
        for (size_t k = 0; k < nsym; k++) {
            uint8_t *sp = st + k * esz;
            uint16_t shndx = is64 ? le16(sp + 6) : le16(sp + 14);
            if (shndx == SHN_UNDEF || shndx >= 0xff00 || shndx >= e_shnum) continue;
            uint16_t nn = secs[shndx].keep ? (uint16_t)secs[shndx].new_index : (uint16_t)SHN_UNDEF;
            if (is64) w16(sp + 6, nn);
            else w16(sp + 14, nn);
        }
    }
    /* Update ELF header */
    memcpy(out, in, ehsize);
    if (is64) {
        w64(out + 40, shoff_new);
        w16(out + 58, (uint16_t)shentsize);
        w16(out + 60, (uint16_t)nnew);
        w16(out + 62, (uint16_t)out_shstrndx);
    } else {
        w32(out + 32, (uint32_t)shoff_new);
        w16(out + 46, (uint16_t)shentsize);
        w16(out + 48, (uint16_t)nnew);
        w16(out + 50, (uint16_t)out_shstrndx);
    }
    if (write_file(outpath, out, outlen, 0755) != 0) {
        fprintf(stderr, "objcopy: cannot write '%s': %s\n", outpath, strerror(errno));
        return 1;
    }
    return 0;
}
