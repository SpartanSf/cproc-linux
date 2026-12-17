/*
 * Self-contained minimal ar(1) replacement (classic + GNU thin archives).
 *
 * Supports the Linux kernel Kbuild usage:
 *   ar cDPrST archive objects...     (thin, deterministic, full paths, no index)
 *   ar cDPrsT archive objects...     (thin, deterministic, full paths, index)
 *   ar mPiT posmember archive members...
 *   ar t archive / ar x archive / ar p archive / ar d archive / ar s archive
 * Nested archives given as members are flattened (kernel combines child
 * built-in.a archives into parent thin archives).
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SHT_SYMTAB 2U
#define STB_LOCAL  0U

typedef struct __attribute__((packed)) {
    uint32_t sh_name, sh_type;
    uint64_t sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info;
    uint64_t sh_addralign, sh_entsize;
} Elf64_Shdr;
typedef struct __attribute__((packed)) {
    uint32_t sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info, sh_addralign, sh_entsize;
} Elf32_Shdr;
typedef struct __attribute__((packed)) {
    uint32_t st_name;
    uint8_t  st_info, st_other;
    uint16_t st_shndx;
    uint64_t st_value, st_size;
} Elf64_Sym;
typedef struct __attribute__((packed)) {
    uint32_t st_name, st_value, st_size;
    uint8_t  st_info, st_other;
    uint16_t st_shndx;
} Elf32_Sym;

struct member {
    char           *name;      /* member name/path stored in archive */
    char           *path;      /* external path for thin members (may be NULL) */
    uint8_t        *data;      /* loaded contents (or NULL if lazy) */
    size_t          size;
    int             loaded;
    struct member  *next;
};

static struct member *members = NULL;
static const char *current_archive = "";
static struct member **members_tail = &members;

struct sym_ent {
    char *name;
    int   member_index;
};

static void die(const char *msg)
{
    fprintf(stderr, "ar: %s\n", msg);
    exit(1);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1U);
    if (p == NULL) die("out of memory");
    return p;
}

static void *xcalloc(size_t n, size_t s)
{
    void *p = calloc(n ? n : 1U, s ? s : 1U);
    if (p == NULL) die("out of memory");
    return p;
}

static void *xrealloc(void *ptr, size_t n)
{
    void *p = realloc(ptr, n ? n : 1U);
    if (p == NULL) die("out of memory");
    return p;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1U;
    char *d = (char *)xmalloc(n);
    memcpy(d, s, n);
    return d;
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* Return the directory prefix of an archive path, normalized; "" if none. */
static char *archive_dir_alloc(const char *archive)
{
    const char *slash = strrchr(archive, '/');
    if (!slash) return xstrdup("");
    size_t len = (size_t)(slash - archive);
    if (len == 0U) return xstrdup("/");
    char *d = (char *)xmalloc(len + 1U);
    memcpy(d, archive, len); d[len] = '\0';
    /* strip leading ./ and trailing /. */
    while (d[0] == '.' && d[1] == '/') memmove(d, d + 2, strlen(d + 2) + 1U);
    size_t l = strlen(d);
    while (l > 1U && d[l - 1U] == '/') d[--l] = '\0';
    if (strcmp(d, ".") == 0) d[0] = '\0';
    return d;
}

static char *path_join_alloc(const char *dir, const char *name)
{
    if (!dir || !*dir) {
        char *r = xstrdup(name);
        while (r[0] == '.' && r[1] == '/') memmove(r, r + 2, strlen(r + 2) + 1U);
        return r;
    }
    if (strcmp(dir, "/") == 0) {
        size_t nl = strlen(name);
        char *r = (char *)xmalloc(1U + nl + 1U);
        r[0] = '/'; memcpy(r + 1, name, nl + 1U);
        return r;
    }
    size_t dl = strlen(dir), nl = strlen(name);
    char *r = (char *)xmalloc(dl + 1U + nl + 1U);
    memcpy(r, dir, dl); r[dl] = '/';
    memcpy(r + dl + 1, name, nl + 1U);
    /* normalize leading ./ */
    while (r[0] == '.' && r[1] == '/') memmove(r, r + 2, strlen(r + 2) + 1U);
    return r;
}

/* Make path relative to dir if path is prefixed by dir + '/'. */
static char *rebase_relative(const char *path, const char *dir)
{
    const char *p = path;
    while (p[0] == '.' && p[1] == '/') p += 2;
    if (dir && *dir) {
        size_t dl = strlen(dir);
        if (strncmp(p, dir, dl) == 0 && p[dl] == '/')
            p += dl + 1;
    }
    return xstrdup(p);
}

static uint8_t *read_entire_file(const char *path, size_t *out_len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 4096U, len = 0;
    uint8_t *buf = (uint8_t *)xmalloc(cap);
    for (;;) {
        if (len == cap) {
            cap *= 2U;
            buf = (uint8_t *)xrealloc(buf, cap);
        }
        ssize_t n = read(fd, buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            free(buf);
            return NULL;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);
    *out_len = len;
    return buf;
}

static size_t parse_ar_dec(const char *s, size_t n)
{
    size_t v = 0;
    for (size_t i = 0; i < n && s[i] != ' ' && s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9') break;
        v = v * 10U + (size_t)(s[i] - '0');
    }
    return v;
}

static struct member *new_member_tail(void)
{
    struct member *m = (struct member *)xcalloc(1, sizeof(*m));
    *members_tail = m;
    members_tail = &m->next;
    return m;
}

static void add_member_full(char *name, char *path, uint8_t *data,
                            size_t size, int loaded)
{
    struct member *m = new_member_tail();
    m->name = name;
    m->path = path;
    m->data = data;
    m->size = size;
    m->loaded = loaded;
}

static struct member *find_member(const char *name)
{
    for (struct member *m = members; m != NULL; m = m->next)
        if (strcmp(m->name, name) == 0) return m;
    return NULL;
}

static struct member *find_member_base(const char *name)
{
    struct member *m = find_member(name);
    if (m) return m;
    const char *b = base_name(name);
    for (m = members; m != NULL; m = m->next)
        if (strcmp(base_name(m->name), b) == 0) return m;
    return NULL;
}

static void remove_member_ptr(struct member *victim)
{
    struct member **pp = &members;
    while (*pp && *pp != victim) pp = &(*pp)->next;
    if (!*pp) return;
    *pp = victim->next;
    if (members_tail == &victim->next) members_tail = pp;
    free(victim->name);
    free(victim->path);
    free(victim->data);
    free(victim);
}

static void rebuild_tail(void)
{
    members_tail = &members;
    while (*members_tail) members_tail = &(*members_tail)->next;
}

/* Resolve a thin member's external path and load it if needed. */
static int load_member_data(struct member *m, const char *archive)
{
    if (m->loaded) return 0;
    char *cand = NULL;
    if (m->path == NULL) {
        /* try name relative to cwd first, then relative to archive dir */
        size_t len = 0;
        uint8_t *d = read_entire_file(m->name, &len);
        if (d) {
            m->path = xstrdup(m->name);
            m->data = d; m->size = len; m->loaded = 1;
            return 0;
        }
        const char *slash = strrchr(archive, '/');
        if (slash) {
            size_t dl = (size_t)(slash - archive);
            size_t nl = strlen(m->name);
            cand = (char *)xmalloc(dl + 1 + nl + 1);
            memcpy(cand, archive, dl);
            cand[dl] = '/';
            memcpy(cand + dl + 1, m->name, nl + 1);
            d = read_entire_file(cand, &len);
            if (d) {
                m->path = cand;
                m->data = d; m->size = len; m->loaded = 1;
                return 0;
            }
            free(cand);
        }
        errno = ENOENT;
        return -1;
    }
    size_t len = 0;
    uint8_t *d = read_entire_file(m->path, &len);
    if (d == NULL) {
        /* Retry: path may itself be relative to the archive's directory. */
        const char *slash = strrchr(archive, '/');
        if (slash && m->path[0] != '/') {
            size_t dl = (size_t)(slash - archive);
            size_t pl = strlen(m->path);
            char *p2 = (char *)xmalloc(dl + 1 + pl + 1);
            memcpy(p2, archive, dl); p2[dl] = '/';
            memcpy(p2 + dl + 1, m->path, pl + 1);
            d = read_entire_file(p2, &len);
            if (d) {
                free(m->path);
                m->path = p2;
            } else {
                free(p2);
            }
        }
        if (d == NULL) return -1;
    }
    m->data = d; m->size = len; m->loaded = 1;
    return 0;
}

/* Collect defined global symbols of one ELF object member. */
static void collect_symbols(struct member *m, const char *archive, int member_index,
                            struct sym_ent **ents, int *nents, int *cap)
{
    if (load_member_data(m, archive) != 0) return;
    const uint8_t *d = m->data;
    size_t len = m->size;
    if (len < 16U || d[0] != 0x7F || d[1] != 'E' || d[2] != 'L' || d[3] != 'F')
        return;
    int is64;
    if (d[4] == 2) is64 = 1;
    else if (d[4] == 1) is64 = 0;
    else return;
    if (d[5] != 1) return;
    uint64_t shoff = 0;
    uint32_t shnum = 0, shentsize = 0;
    if (is64) {
        if (len < 64U) return;
        memcpy(&shoff, d + 0x28, 8);
        memcpy(&shnum, d + 0x3C, 2);
        memcpy(&shentsize, d + 0x3A, 2);
    } else {
        if (len < 52U) return;
        uint32_t o32; uint16_t n16, e16;
        memcpy(&o32, d + 0x20, 4); shoff = o32;
        memcpy(&n16, d + 0x30, 2); shnum = n16;
        memcpy(&e16, d + 0x2E, 2); shentsize = e16;
    }
    if (shoff == 0 || shentsize == 0) return;
    for (uint32_t i = 0; i < shnum; i++) {
        uint64_t sec = shoff + (uint64_t)i * shentsize;
        if (sec + (is64 ? 64U : 40U) > len) return;
        uint64_t sh_type = 0, sh_offset = 0, sh_size = 0, sh_link = 0;
        if (is64) {
            const Elf64_Shdr *sh = (const Elf64_Shdr *)(d + sec);
            sh_type = sh->sh_type; sh_offset = sh->sh_offset;
            sh_size = sh->sh_size; sh_link = sh->sh_link;
        } else {
            const Elf32_Shdr *sh = (const Elf32_Shdr *)(d + sec);
            sh_type = sh->sh_type; sh_offset = sh->sh_offset;
            sh_size = sh->sh_size; sh_link = sh->sh_link;
        }
        if (sh_type != SHT_SYMTAB) continue;
        if (sh_link >= shnum) continue;
        uint64_t ssec = shoff + sh_link * shentsize;
        if (ssec + (is64 ? 64U : 40U) > len) continue;
        uint64_t str_off = 0;
        if (is64) str_off = ((const Elf64_Shdr *)(d + ssec))->sh_offset;
        else str_off = ((const Elf32_Shdr *)(d + ssec))->sh_offset;
        size_t entsz = is64 ? sizeof(Elf64_Sym) : sizeof(Elf32_Sym);
        uint64_t nsym = sh_size / entsz;
        for (uint64_t s = 0; s < nsym; s++) {
            uint64_t soff = sh_offset + s * entsz;
            if (soff + entsz > len) break;
            uint32_t st_name = 0;
            uint8_t st_info = 0;
            uint16_t st_shndx = 0;
            if (is64) {
                const Elf64_Sym *sy = (const Elf64_Sym *)(d + soff);
                st_name = sy->st_name; st_info = sy->st_info; st_shndx = sy->st_shndx;
            } else {
                const Elf32_Sym *sy = (const Elf32_Sym *)(d + soff);
                st_name = sy->st_name; st_info = sy->st_info; st_shndx = sy->st_shndx;
            }
            if (st_name == 0 || st_shndx == 0U) continue;
            if ((st_info >> 4) == STB_LOCAL) continue;
            if (str_off + st_name >= len) continue;
            const char *nm = (const char *)(d + str_off + st_name);
            if (*nents >= *cap) {
                *cap = *cap ? *cap * 2 : 64;
                *ents = (struct sym_ent *)xrealloc(*ents,
                            (size_t)(*cap) * sizeof(struct sym_ent));
            }
            (*ents)[*nents].name = xstrdup(nm);
            (*ents)[*nents].member_index = member_index;
            (*nents)++;
        }
        return;
    }
}

/*
 * Parse an archive (normal or thin) at `path` and append all regular
 * members to the global list.  Used both for loading an existing archive
 * and for flattening a nested archive passed as a member.
 */
static int parse_archive(const char *path, const uint8_t *data, size_t len,
                         int flatten_only, int *out_was_thin, int *out_had_index)
{
    int thin;
    if (len >= 8U && memcmp(data, "!<arch>\n", 8U) == 0) thin = 0;
    else if (len >= 8U && memcmp(data, "!<thin>\n", 8U) == 0) thin = 1;
    else {
        fprintf(stderr, "ar: %s: not an archive\n", path);
        return -1;
    }
    if (out_was_thin) *out_was_thin = thin;
    char *ntab = NULL;
    size_t ntablen = 0;
    size_t pos = 8U;
    while (pos + 60U <= len) {
        const uint8_t *hdr = data + pos;
        if (hdr[58] != '`' || hdr[59] != '\n') break;
        char raw[17];
        memcpy(raw, hdr, 16); raw[16] = '\0';
        size_t rl = strlen(raw);
        while (rl > 0U && raw[rl - 1U] == ' ') raw[--rl] = '\0';
        size_t msz = parse_ar_dec((const char *)hdr + 48, 10U);
        size_t data_off = pos + 60U;
        if (strcmp(raw, "/") == 0 || strcmp(raw, "/SYM64/") == 0) {
            if (out_had_index) *out_had_index = 1;
            if (data_off + msz > len) break;
            pos = data_off + ((msz + 1U) & ~(size_t)1U);
            continue;
        }
        if (strcmp(raw, "//") == 0) {
            if (data_off + msz > len) break;
            free(ntab);
            ntab = (char *)xmalloc(msz + 1U);
            memcpy(ntab, data + data_off, msz);
            ntab[msz] = '\0';
            ntablen = msz;
            pos = data_off + ((msz + 1U) & ~(size_t)1U);
            continue;
        }
        char *mname = NULL;
        const uint8_t *mdata = data + data_off;
        size_t mlen = msz;
        if (raw[0] == '#' && raw[1] == '1' && raw[2] == '/') {
            size_t nl = parse_ar_dec(raw + 3, rl - 3U);
            if (nl <= msz) {
                mname = (char *)xmalloc(nl + 1U);
                memcpy(mname, mdata, nl);
                mname[nl] = '\0';
                mdata += nl;
                mlen -= nl;
            }
        }
        if (mname == NULL && raw[0] == '/' && raw[1] >= '0' && raw[1] <= '9') {
            size_t off = parse_ar_dec(raw + 1, rl - 1U);
            if (ntab != NULL && off < ntablen) {
                size_t e = off;
                while (e < ntablen && ntab[e] != '\n') e++;
                size_t n = e - off;
                if (n > 0U && ntab[off + n - 1U] == '/') n--;
                mname = (char *)xmalloc(n + 1U);
                memcpy(mname, ntab + off, n);
                mname[n] = '\0';
            }
        }
        if (mname == NULL) {
            size_t nl = rl;
            if (nl > 0U && raw[nl - 1U] == '/') nl--;
            mname = (char *)xmalloc(nl + 1U);
            memcpy(mname, raw, nl);
            mname[nl] = '\0';
        }
        if (thin) {
            
            /* thin member: header size is the external file size, no data */
            if (flatten_only) {
                /* Preserve path; resolve lazily later. */
                add_member_full(mname, NULL, NULL, msz, 0);
            } else {
                add_member_full(mname, NULL, NULL, msz, 0);
            }
            pos = data_off;
        } else {
            if (data_off + msz > len) { free(mname); break; }
            uint8_t *copy = NULL;
            if (flatten_only) {
                copy = (uint8_t *)xmalloc(mlen ? mlen : 1U);
                memcpy(copy, mdata, mlen);
            } else {
                copy = (uint8_t *)xmalloc(mlen ? mlen : 1U);
                memcpy(copy, mdata, mlen);
            }
            add_member_full(mname, NULL, copy, mlen, 1);
            pos = data_off + ((msz + 1U) & ~(size_t)1U);
        }
    }
    free(ntab);
    (void)flatten_only;
    return 0;
}

/* Load an existing archive into the global member list. */
static int load_archive(const char *path, int *was_thin, int *had_index)
{
    size_t len = 0;
    uint8_t *data = read_entire_file(path, &len);
    if (data == NULL) return (errno == ENOENT) ? -2 : -1;
    int rc = parse_archive(path, data, len, 0, was_thin, had_index);
    free(data);
    return rc;
}

/* kind: 0 = symbol index "/", 1 = long-name table "//", 2 = regular */
static void fmt_header(char out[60], const char *name_field, size_t size, int kind)
{
    memset(out, ' ', 60U);
    size_t nl = strlen(name_field);
    if (nl > 16U) nl = 16U;
    memcpy(out, name_field, nl);
    if (kind == 2) {
        memcpy(out + 16, "0           ", 12U);
        memcpy(out + 28, "0     ", 6U);
        memcpy(out + 34, "0     ", 6U);
        memcpy(out + 40, "644     ", 8U);
    } else if (kind == 0) {
        memcpy(out + 16, "0           ", 12U);
        memcpy(out + 28, "0     ", 6U);
        memcpy(out + 34, "0     ", 6U);
        memcpy(out + 40, "0       ", 8U);
    } /* kind == 1: mtime/uid/gid/mode remain blank spaces */
    char sz[16];
    snprintf(sz, sizeof(sz), "%zu", size);
    size_t sl = strlen(sz);
    if (sl > 10U) sl = 10U;
    memcpy(out + 48, sz, sl);
    out[58] = '`';
    out[59] = '\n';
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static int write_all(int fd, const void *buf, size_t n)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (n > 0U) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; return -1; }
        p += (size_t)w;
        n -= (size_t)w;
    }
    return 0;
}

/*
 * Write archive.  thin selects GNU thin archive output; with_index emits
 * the "/" symbol index; archive_path is used to resolve thin member paths.
 */
static int write_archive(const char *path, int thin, int with_index)
{
    int nmembers = 0;
    for (struct member *m = members; m != NULL; m = m->next) nmembers++;

    /* Long-name table.  Thin archives always use it for all members. */
    char *ltable = NULL;
    size_t ltable_len = 0, ltable_cap = 0;
    size_t *member_name_off = (size_t *)xmalloc((size_t)(nmembers ? nmembers : 1) * sizeof(size_t));
    {
        int idx = 0;
        for (struct member *m = members; m != NULL; m = m->next, idx++) {
            member_name_off[idx] = (size_t)-1;
            size_t nl = strlen(m->name);
            int needs_long = thin || nl > 15U || strchr(m->name, ' ') != NULL;
            if (!needs_long) continue;
            member_name_off[idx] = ltable_len;
            size_t need = ltable_len + nl + 2U;
            if (need > ltable_cap) {
                ltable_cap = need * 2U + 64U;
                ltable = (char *)xrealloc(ltable, ltable_cap);
            }
            memcpy(ltable + ltable_len, m->name, nl);
            ltable_len += nl;
            ltable[ltable_len++] = '/';
            ltable[ltable_len++] = '\n';
        }
        if (ltable_len > 0U) {
            if (ltable_len + 1U > ltable_cap) {
                ltable_cap = ltable_len + 64U;
                ltable = (char *)xrealloc(ltable, ltable_cap);
            }
            ltable[ltable_len++] = '\n';
        }
    }

    /* Symbol index contents */
    struct sym_ent *ents = NULL;
    int nents = 0, cap = 0;
    if (with_index) {
        int idx = 0;
        for (struct member *m = members; m != NULL; m = m->next, idx++) {
            if (load_member_data(m, path) != 0) {
                fprintf(stderr, "ar: %s: cannot open member '%s': %s\n",
                        path, m->name, strerror(errno));
                free(ltable); free(member_name_off);
                return -1;
            }
            collect_symbols(m, path, idx, &ents, &nents, &cap);
        }
    }
    size_t index_data_size = 0;
    if (with_index) {
        index_data_size = 4U + 4U * (size_t)nents;
        for (int i = 0; i < nents; i++)
            index_data_size += strlen(ents[i].name) + 1U;
    }

    /* Layout offsets: [ "/" index ] [ "//" long names ] member headers */
    size_t pos = 8U;
    if (with_index) {
        pos += 60U + index_data_size;
        if (index_data_size & 1U) pos += 1U;
    }
    if (ltable_len > 0U) {
        pos += 60U + ltable_len;
        if (ltable_len & 1U) pos += 1U;
    }
    size_t *hdr_offsets = (size_t *)xmalloc((size_t)(nmembers ? nmembers : 1) * sizeof(size_t));
    {
        size_t cur = pos;
        int idx = 0;
        for (struct member *m = members; m != NULL; m = m->next, idx++) {
            if (!thin && !m->loaded) {
                if (load_member_data(m, path) != 0) {
                    fprintf(stderr, "ar: %s: cannot open member '%s': %s\n",
                            path, m->name, strerror(errno));
                    free(hdr_offsets); free(ents); free(ltable);
                    free(member_name_off);
                    return -1;
                }
            }
            hdr_offsets[idx] = cur;
            cur += 60U;
            if (!thin) {
                cur += m->size;
                if (m->size & 1U) cur += 1U;
            }
        }
    }

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644U);
    if (fd < 0) {
        fprintf(stderr, "ar: cannot create '%s': %s\n", path, strerror(errno));
        free(hdr_offsets); free(ents); free(ltable); free(member_name_off);
        return -1;
    }
    int rc = 0;
    if (write_all(fd, thin ? "!<thin>\n" : "!<arch>\n", 8U) != 0) rc = -1;

    if (with_index && rc == 0) {
        char hdr[60];
        fmt_header(hdr, "/", index_data_size, 0);
        if (write_all(fd, hdr, 60U) != 0) rc = -1;
        uint8_t *idata = (uint8_t *)xmalloc(index_data_size ? index_data_size : 1U);
        put_be32(idata, (uint32_t)nents);
        size_t at = 4U;
        for (int i = 0; i < nents; i++) {
            put_be32(idata + at, (uint32_t)hdr_offsets[ents[i].member_index]);
            at += 4U;
        }
        for (int i = 0; i < nents; i++) {
            size_t nl = strlen(ents[i].name) + 1U;
            memcpy(idata + at, ents[i].name, nl);
            at += nl;
        }
        if (rc == 0 && write_all(fd, idata, index_data_size) != 0) rc = -1;
        if (rc == 0 && (index_data_size & 1U)) {
            if (write(fd, "\n", 1U) != 1U) rc = -1;
        }
        free(idata);
    }
    if (ltable_len > 0U && rc == 0) {
        char hdr[60];
        fmt_header(hdr, "//", ltable_len, 1);
        if (write_all(fd, hdr, 60U) != 0 ||
            write_all(fd, ltable, ltable_len) != 0) rc = -1;
        if (rc == 0 && (ltable_len & 1U)) {
            if (write(fd, "\n", 1U) != 1U) rc = -1;
        }
    }
    {
        int idx = 0;
        for (struct member *m = members; m != NULL && rc == 0; m = m->next, idx++) {
            char field[24];
            if (member_name_off[idx] != (size_t)-1) {
                snprintf(field, sizeof(field), "/%zu", member_name_off[idx]);
            } else {
                snprintf(field, sizeof(field), "%s/", m->name);
            }
            char hdr[60];
            fmt_header(hdr, field, m->size, 2);
            if (write_all(fd, hdr, 60U) != 0) { rc = -1; break; }
            if (!thin) {
                if (!m->loaded || m->size != 0) {
                    if (write_all(fd, m->data, m->size) != 0) { rc = -1; break; }
                }
                if (m->size & 1U) {
                    if (write(fd, "\n", 1U) != 1U) { rc = -1; break; }
                }
            }
        }
    }
    if (close(fd) != 0) rc = -1;
    if (rc != 0) fprintf(stderr, "ar: write error on '%s'\n", path);
    for (int i = 0; i < nents; i++) free(ents[i].name);
    free(ents);
    free(hdr_offsets);
    free(ltable);
    free(member_name_off);
    return rc;
}


/* Add a direct file or flatten an archive argument. */
static int add_path(const char *path, int preserve_path, int op_r)
{
    size_t len = 0;
    uint8_t *data = read_entire_file(path, &len);
    if (data == NULL) {
        fprintf(stderr, "ar: %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (len >= 8U && (memcmp(data, "!<arch>\n", 8U) == 0 ||
                      memcmp(data, "!<thin>\n", 8U) == 0)) {
        int in_thin = 0;
        struct member **old_tail = members_tail;
        int rc = parse_archive(path, data, len, 1, &in_thin, NULL);
        free(data);
        if (rc != 0) return rc;
        struct member *first_new = *old_tail;
        if (first_new) {
            char *in_dir = archive_dir_alloc(path);
            char *out_dir = archive_dir_alloc(current_archive);
            for (struct member *m = first_new; m != NULL; m = m->next) {
                if (in_thin) {
                    char *actual = path_join_alloc(in_dir, m->name);
                    char *newname = rebase_relative(actual, out_dir);
                    free(m->path);
                    m->path = actual;
                    free(m->name);
                    m->name = newname;
                }
            }
            free(in_dir);
            free(out_dir);
        }
        return 0;
    }
    free(data);
    char *name;
    if (preserve_path) {
        char *adir = archive_dir_alloc(current_archive);
        name = rebase_relative(path, adir);
        free(adir);
    } else {
        name = xstrdup(base_name(path));
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "ar: %s: %s\n", path, strerror(errno));
        free(name);
        return -1;
    }
    if (op_r) {
        /* Replace only members from the same source path (or from a loaded
         * archive, where no path is recorded).  GNU ar keeps same-basename
         * members from different directories in one invocation; musl has
         * e.g. src/malloc/free.o and src/malloc/mallocng/free.o. */
        struct member *ex = find_member(name);
        if (ex != NULL && (ex->path == NULL || strcmp(ex->path, path) == 0)) {
            free(ex->path);
            free(ex->data);
            ex->path = xstrdup(path);
            ex->data = NULL;
            ex->size = (size_t)st.st_size;
            ex->loaded = 0;
            free(name);
            return 0;
        }
    }
    add_member_full(name, xstrdup(path), NULL, (size_t)st.st_size, 0);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0)) {
        printf("GNU ar (GNU Binutils) 2.44\n");
        return 0;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: ar [-qrstuxdp] [cDPrSTv] archive [member...]\n");
        return 2;
    }
    const char *keys = argv[1];
    if (keys[0] == '-') keys++;
    if (keys[0] == '-') keys++;

    int op_r = 0, op_q = 0, op_t = 0, op_x = 0, op_d = 0, op_p = 0, op_s = 0, op_m = 0;
    int verbose = 0, flag_thin = 0, preserve_path = 0, no_index = 0, gen_index = 0;
    int flag_create = 0;
    int pos_after = 0, pos_before = 0;
    for (const char *k = keys; *k != '\0'; k++) {
        switch (*k) {
        case 'r': op_r = 1; break;
        case 'q': op_q = 1; break;
        case 't': op_t = 1; break;
        case 'x': op_x = 1; break;
        case 'd': op_d = 1; break;
        case 'p': op_p = 1; break;
        case 's': op_s = 1; gen_index = 1; break;
        case 'S': no_index = 1; break;
        case 'm': op_m = 1; break;
        case 'T': flag_thin = 1; break;
        case 'P': preserve_path = 1; break;
        case 'c': flag_create = 1; break;
        case 'D': case 'u': case 'l': break;
        case 'v': verbose = 1; break;
        case 'a': pos_after = 1; break;
        case 'b': case 'i': pos_before = 1; break;
        default:
            fprintf(stderr, "ar: unknown operation '%c'\n", *k);
            return 2;
        }
    }
    int nops = op_r + op_q + op_t + op_x + op_d + op_p + op_m;
    if (nops > 1 || (nops == 0 && !op_s)) {
        fprintf(stderr, "ar: exactly one operation required\n");
        return 2;
    }

    const char *archive = NULL;
    const char *posname = NULL;
    int first_arg = 0;
    if (op_m && (pos_after || pos_before)) {
        if (argc < 4) { fprintf(stderr, "ar: missing position/archive\n"); return 2; }
        posname = argv[2];
        archive = argv[3];
        first_arg = 4;
    } else {
        archive = argv[2];
        first_arg = 3;
    }

    current_archive = archive;
    int existed = 0, was_thin = 0, had_index = 0;
    if (op_r || op_q || op_t || op_x || op_d || op_p || op_s || op_m) {
        int lr = load_archive(archive, &was_thin, &had_index);
        if (lr == 0) existed = 1;
        else if (lr == -2) {
            existed = 0;
        } else {
            fprintf(stderr, "ar: %s: %s\n", archive, strerror(errno));
            return 1;
        }
    }
    if (!existed && !(op_r || op_q || op_s || op_m)) {
        fprintf(stderr, "ar: %s: No such file or directory\n", archive);
        return 1;
    }

    if (op_t) {
        char *adir = archive_dir_alloc(archive);
        for (struct member *m = members; m != NULL; m = m->next) {
            if (*adir) {
                char *disp = path_join_alloc(adir, m->name);
                printf("%s\n", disp);
                free(disp);
            } else {
                printf("%s\n", m->name);
            }
        }
        free(adir);
        return 0;
    }
    if (op_p) {
        for (struct member *m = members; m != NULL; m = m->next) {
            if (first_arg < argc) {
                int wanted = 0;
                for (int i = first_arg; i < argc; i++)
                    if (strcmp(base_name(argv[i]), base_name(m->name)) == 0) wanted = 1;
                if (!wanted) continue;
            }
            if (load_member_data(m, archive) != 0) {
                fprintf(stderr, "ar: %s: %s\n", m->name, strerror(errno));
                return 1;
            }
            if (write_all(STDOUT_FILENO, m->data, m->size) != 0) return 1;
        }
        return 0;
    }
    if (op_x) {
        int rc = 0;
        for (struct member *m = members; m != NULL; m = m->next) {
            if (first_arg < argc) {
                int wanted = 0;
                for (int i = first_arg; i < argc; i++)
                    if (strcmp(base_name(argv[i]), base_name(m->name)) == 0) wanted = 1;
                if (!wanted) continue;
            }
            if (load_member_data(m, archive) != 0) {
                fprintf(stderr, "ar: %s: %s\n", m->name, strerror(errno));
                rc = 1; continue;
            }
            const char *out = base_name(m->name);
            int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644U);
            if (fd < 0) {
                fprintf(stderr, "ar: cannot create '%s': %s\n", out, strerror(errno));
                rc = 1; continue;
            }
            if (write_all(fd, m->data, m->size) != 0) rc = 1;
            close(fd);
            if (verbose) printf("%s\n", out);
        }
        return rc;
    }
    if (op_d) {
        int rc = 0;
        for (int i = first_arg; i < argc; i++) {
            struct member *m = find_member_base(argv[i]);
            if (!m) {
                fprintf(stderr, "ar: no member '%s' in '%s'\n", argv[i], archive);
                rc = 1;
            } else remove_member_ptr(m);
        }
        rebuild_tail();
        int out_thin = flag_thin || was_thin;
        int with_idx = no_index ? 0 : (gen_index ? 1 : had_index);
        if (write_archive(archive, out_thin, with_idx) != 0) return 1;
        return rc;
    }
    if (op_m) {
        /* Find position member index (if any) in current list. */
        struct member *posm = NULL;
        if (posname) {
            posm = find_member(posname);
            if (!posm) posm = find_member_base(posname);
            if (!posm) {
                fprintf(stderr, "ar: no member '%s' in '%s'\n", posname, archive);
                return 1;
            }
        }
        /* Collect requested members (preserving argument order). */
        struct member **moved = (struct member **)xcalloc((size_t)(argc > 0 ? argc : 1), sizeof(*moved));
        int nmoved = 0;
        for (int i = first_arg; i < argc; i++) {
            struct member *m = find_member(argv[i]);
            if (!m) m = find_member_base(argv[i]);
            if (!m) {
                fprintf(stderr, "ar: no member '%s' in '%s'\n", argv[i], archive);
                free(moved);
                return 1;
            }
            int dup = 0;
            for (int k = 0; k < nmoved; k++) if (moved[k] == m) dup = 1;
            if (dup) continue;
            moved[nmoved++] = m;
        }
        if (nmoved > 0) {
            /* remove moved members from list */
            for (int k = 0; k < nmoved; k++) {
                struct member **pp = &members;
                while (*pp && *pp != moved[k]) pp = &(*pp)->next;
                if (*pp) *pp = moved[k]->next;
            }
            rebuild_tail();
            if (posm) {
                /* locate position member in remaining list; if it was moved,
                   use first moved? GNU behavior edge case: put at front */
                struct member **pp = &members;
                while (*pp && *pp != posm) pp = &(*pp)->next;
                if (*pp == NULL) pp = &members;
                if (pos_after) {
                    /* insert after posm: skip posm itself */
                    if (*pp == posm) pp = &posm->next;
                }
                for (int k = nmoved - 1; k >= 0; k--) {
                    if (pos_after) {
                        moved[k]->next = (*pp);
                        *pp = moved[k];
                    } else {
                        moved[k]->next = *pp;
                        *pp = moved[k];
                    }
                }
            } else {
                /* no position modifier: move to end */
                for (int k = 0; k < nmoved; k++) {
                    struct member *m = moved[k];
                    m->next = NULL;
                    *members_tail = m;
                    members_tail = &m->next;
                }
            }
            rebuild_tail();
        }
        free(moved);
        int out_thin = flag_thin || was_thin;
        int with_idx = no_index ? 0 : (gen_index ? 1 : had_index);
        if (!existed) {
            fprintf(stderr, "ar: %s: No such file or directory\n", archive);
            return 1;
        }
        if (write_archive(archive, out_thin, with_idx) != 0) return 1;
        return 0;
    }
    if (op_s && !op_r && !op_q) {
        int out_thin = flag_thin || was_thin;
        if (write_archive(archive, out_thin, 1) != 0) return 1;
        return 0;
    }

    /* r / q: append/flatten files named on the command line */
    if (first_arg >= argc) {
        if (flag_create && (op_r || op_q)) {
            int out_thin = flag_thin || was_thin;
            int with_idx = no_index ? 0 : 1;
            if (write_archive(archive, out_thin, with_idx) != 0) return 1;
            return 0;
        }
        fprintf(stderr, "ar: no files to insert\n");
        return 2;
    }
    for (int i = first_arg; i < argc; i++) {
        if (add_path(argv[i], preserve_path, op_r) != 0) return 1;
    }
    int out_thin = flag_thin;
    int with_idx = no_index ? 0 : 1;
    if (op_q) with_idx = no_index ? 0 : 1;
    if (gen_index) with_idx = 1;
    if (write_archive(archive, out_thin, with_idx) != 0) return 1;
    return 0;
}
