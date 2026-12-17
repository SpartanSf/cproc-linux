/*
 * Zehnix C Preprocessor (the cproc driver's preprocessor).
 *
 * Goal 36 fragility audit (see GOAL36-NOTES.md): the macro table is
 * dynamically grown (it was a fixed 512 entries that sys/main.c
 * overflowed); identifiers longer than the fixed scratch buffers are a
 * loud error, never a silent truncation; #elif/#elifdef/#elifndef,
 * #error, #warning, #pragma (ignored), #include_next and
 * __has_include() in #if are supported.
 */

#include "cpp.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_PARAMS   32
#define MAX_IF_DEPTH 64
#define MAX_INC_DEPTH 128

struct macro {
    char  *name;
    size_t namelen;
    int    is_func;
    int    is_variadic;
    int    nparam;
    char  *params[MAX_PARAMS];
    char  *body;
    int    expanding;
};

struct sbuf {
    char  *data;
    size_t len;
    size_t cap;
};

static struct macro *macros = NULL;
static int          nmacros = 0;
static int          cap_macros = 0;
static const struct cpp_opts *g_opts = NULL;

/*
 * Dynamic predefined macros.  __FILE__ and __LINE__ are expanded at the
 * point of use from the file and line the preprocessor is reading, so
 * they cannot be ordinary macro definitions.  (Until this was added the
 * two identifiers were emitted verbatim and the compilers rejected them
 * as undeclared, which is why no source in the tree could use assert().)
 */
static const char *cpp_cur_file = "";
static int         cpp_cur_line = 1;
static int         cpp_counter = 0;
/* Set by expand_text() when a function-like macro invocation runs off
 * the end of the text it was given: the call continues on a later source
 * line, so process_file() joins the next line and retries. */
static int         cpp_unterminated = 0;
static int         cpp_expand_top = 0;

/*
 * Directory the `#include <...>` fallback searches.  It is "/usr/include"
 * on a target where the sysroot is the live root, and something else when
 * the preprocessor runs on a host against a staged tree (tests, the
 * host-side cproc/QBE check), where the host's own headers would be
 * wrong answers.  ZEHNIX_CPP_SYSINC overrides it.
 */
static const char *cpp_sysinc(void)
{
    static const char *dir = NULL;
    if (dir == NULL) {
        const char *e = getenv("ZEHNIX_CPP_SYSINC");
        dir = (e != NULL && *e != '\0') ? e : "/usr/include";
    }
    return dir;
}

static unsigned char cpp_ids[256], cpp_idc[256];
static unsigned char cpp_exp_sp[256], cpp_body_sp[256], cpp_src_sp[256];
static unsigned char cpp_cmt_sp[256];

static void cpp_init_tables(void)
{
    for (int i = 0; i < 256; i++) {
        int alpha = ((unsigned)((i | 32) - 'a') < 26U) || i == '_';
        int digit = (unsigned)(i - '0') < 10U;
        int cont = alpha || digit;
        cpp_ids[i] = (unsigned char)alpha;
        cpp_idc[i] = (unsigned char)cont;
        cpp_exp_sp[i] = (unsigned char)(i == 0 || alpha || i == '"' || i == '\'');
        cpp_body_sp[i] = (unsigned char)(i == 0 || alpha || i == '"' || i == '\'' || i == '#');
        cpp_src_sp[i] = (unsigned char)(i == 0 || i == '\\' || i == '/' || i == '"' || i == '\'');
        cpp_cmt_sp[i] = (unsigned char)(i == 0 || i == '\\' || i == '*' || i == '\n');
    }
}

static void sb_init(struct sbuf *sb)
{
    sb->cap  = 256U;
    sb->len  = 0;
    sb->data = (char *)malloc(sb->cap);
    if (sb->data == NULL) {
        fprintf(stderr, "cpp: out of memory\n");
        exit(1);
    }
    sb->data[0] = '\0';
}

static inline void sb_reserve(struct sbuf *sb, size_t extra)
{
    size_t need = sb->len + extra + 1U;
    if (need <= sb->cap) return;
    size_t cap = sb->cap ? sb->cap : 256U;
    while (cap < need) cap *= 2U;
    char *nb = (char *)realloc(sb->data, cap);
    if (nb == NULL) {
        fprintf(stderr, "cpp: out of memory\n");
        exit(1);
    }
    sb->data = nb;
    sb->cap  = cap;
}

static inline void sb_addc(struct sbuf *sb, char c)
{
    if (sb->len + 2U > sb->cap)
        sb_reserve(sb, 1U);
    sb->data[sb->len++] = c;
    sb->data[sb->len]   = '\0';
}

static inline void sb_addn(struct sbuf *sb, const char *s, size_t n)
{
    if (n == 0) return;
    if (sb->len + n + 1U > sb->cap)
        sb_reserve(sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static inline void sb_adds(struct sbuf *sb, const char *s)
{
    size_t n = strlen(s);
    if (n != 0) sb_addn(sb, s, n);
}

/* cproc-linux: text-based preprocessing must not let adjacent tokens
 * from a macro expansion merge with surrounding tokens when cproc later
 * re-lexes the expanded text (e.g. ABMON_1+tm or D(0xe) expanding to
 * 0xe+16). Keep the tokens separate with a space when tokenizing the
 * concatenation would differ. */
static int
cpp_tok_boundary(int a, int b)
{
    if (a == 0 || b == 0) return 0;
    if (a == ' ' || a == '\t' || a == '\n' || a == '\r' ||
        b == ' ' || b == '\t' || b == '\n' || b == '\r')
        return 0;
    if (isalnum((unsigned char)a) || a == '_') {
        /* Only a numeric token ending in a digit can merge with '.' into
         * a pp-number; an identifier followed by '.' stays two tokens
         * (and must not gain a space inside # stringification). */
        if (b == '.')
            return isdigit((unsigned char)a);
        return isalnum((unsigned char)b) || b == '_' ||
               b == '+' || b == '-' || b == '"' || b == '\'';
    }
    if (a == '.')
        return b == '.' || isdigit((unsigned char)b);
    if (strchr("+-*/%&|^<>=!#", a) != NULL) {
        /* A "//" spanning a macro expansion boundary is intentional in
         * kernel trace include paths (__stringify(TRACE_INCLUDE_PATH/x.h)
         * with a trailing '/'), so leave slash pairs alone. */
        if (a == '/' && b == '/')
            return 0;
        return strchr("+-*/%&|^<>=!#/", b) != NULL;
    }
    return 0;
}

static void
sb_add_boundary(struct sbuf *sb, const char *s, size_t n, const char *after)
{
    if (n == 0) return;
    if (sb->len && cpp_tok_boundary((unsigned char)sb->data[sb->len - 1],
                                    (unsigned char)s[0]))
        sb_addc(sb, ' ');
    sb_addn(sb, s, n);
    if (after && *after &&
        cpp_tok_boundary((unsigned char)s[n - 1], (unsigned char)*after))
        sb_addc(sb, ' ');
}

static void
sb_adds_boundary(struct sbuf *sb, const char *s, const char *after)
{
    sb_add_boundary(sb, s, strlen(s), after);
}

static void sb_fill(struct sbuf *sb, char c, size_t n)
{
    if (n == 0) return;
    sb_reserve(sb, n);
    memset(sb->data + sb->len, (unsigned char)c, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static char *xstrdup_cpp(const char *s)
{
    size_t n = strlen(s) + 1U;
    char *d = (char *)malloc(n);
    if (d == NULL) {
        fprintf(stderr, "cpp: out of memory\n");
        exit(1);
    }
    memcpy(d, s, n);
    return d;
}

static char *read_file_text(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0) {
        size_t sz = (size_t)st.st_size;
        char *data = (char *)malloc(sz + 1U);
        if (data == NULL) {
            close(fd);
            fprintf(stderr, "cpp: out of memory\n");
            exit(1);
        }
        size_t off = 0;
        while (off < sz) {
            ssize_t n = read(fd, data + off, sz - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                close(fd);
                free(data);
                return NULL;
            }
            if (n == 0) break;
            off += (size_t)n;
        }
        data[off] = '\0';
        close(fd);
        return data;
    }
    struct sbuf sb;
    sb_init(&sb);
    char buf[8192];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            free(sb.data);
            return NULL;
        }
        if (n == 0) break;
        sb_addn(&sb, buf, (size_t)n);
    }
    close(fd);
    return sb.data;
}

/*
 * Macro lookup index: a linear scan over all defined macros was run for
 * every identifier in the input, which is quadratic on include-heavy
 * translation units (tls.c preprocessed in ~9 s in-guest).  A small open
 * hash table over indices makes lookups near-constant; the table is
 * rebuilt whenever the macro set changes (definitions are rare compared
 * with identifier lookups).
 */
/* cproc-linux: dynamically sized macro hash table (the original fixed
 * 1024-slot table overflowed on Linux headers, whose >1024 macros made
 * macro_index_rebuild() loop forever). */
static int *macro_hash = NULL;            /* -1 empty, else index */
static size_t macro_hash_size = 0;
static int macro_hash_ready = 0;

static unsigned macro_hash_raw_n(const char *s, size_t n)
{
    unsigned h = 2166136261U;

    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619U;
    }
    return h;
}

static unsigned macro_hash_of(const char *s)
{
    size_t n = strlen(s);
    return macro_hash_raw_n(s, n) & (unsigned)(macro_hash_size - 1U);
}

static void macro_index_rebuild(void)
{
    size_t want = 1024;

    while (want < (size_t)nmacros * 4U)
        want *= 2U;
    if (want != macro_hash_size) {
        int *nh = (int *)realloc(macro_hash, want * sizeof(int));
        if (nh == NULL) {
            fprintf(stderr, "cpp: out of memory\n");
            exit(1);
        }
        macro_hash = nh;
        macro_hash_size = want;
    }
    for (size_t i = 0; i < macro_hash_size; i++) {
        macro_hash[i] = -1;
    }
    for (int i = 0; i < nmacros; i++) {
        unsigned h = macro_hash_of(macros[i].name);

        while (macro_hash[h] >= 0) {
            h = (h + 1U) & (unsigned)(macro_hash_size - 1U);
        }
        macro_hash[h] = i;
    }
    macro_hash_ready = 1;
}

static struct macro *find_macro_raw(const char *name, size_t len, unsigned raw)
{
    unsigned h, mask;

    if (!macro_hash_ready || (size_t)nmacros * 2U >= macro_hash_size) {
        macro_index_rebuild();
    }
    mask = (unsigned)(macro_hash_size - 1U);
    h = raw & mask;
    while (macro_hash[h] >= 0) {
        struct macro *m = &macros[macro_hash[h]];

        if (m->namelen == len && memcmp(m->name, name, len) == 0) {
            return m;
        }
        h = (h + 1U) & mask;
    }
    return NULL;
}

static struct macro *find_macro(const char *name)
{
    size_t len = strlen(name);
    return find_macro_raw(name, len, macro_hash_raw_n(name, len));
}

static void undef_macro(const char *name)
{
    unsigned mask, h;

    if (!macro_hash_ready) {
        if (nmacros == 0) return;
        macro_index_rebuild();
    }
    mask = (unsigned)(macro_hash_size - 1U);
    h = macro_hash_of(name);
    while (macro_hash[h] >= 0) {
        if (strcmp(macros[macro_hash[h]].name, name) == 0) {
            int idx = macro_hash[h];
            /* Backward-shift deletion keeps linear probing chains intact. */
            unsigned hole = h;
            unsigned j = (hole + 1U) & mask;
            while (macro_hash[j] >= 0) {
                unsigned home = macro_hash_of(macros[macro_hash[j]].name);
                if (((j - home) & mask) >= ((j - hole) & mask)) {
                    macro_hash[hole] = macro_hash[j];
                    hole = j;
                }
                j = (j + 1U) & mask;
            }
            macro_hash[hole] = -1;

            free(macros[idx].name);
            free(macros[idx].body);
            for (int p = 0; p < macros[idx].nparam; p++)
                free(macros[idx].params[p]);
            int last = nmacros - 1;
            if (idx != last) {
                macros[idx] = macros[last];
                unsigned mh = macro_hash_of(macros[idx].name);
                while (macro_hash[mh] >= 0 && macro_hash[mh] != last)
                    mh = (mh + 1U) & mask;
                if (macro_hash[mh] == last)
                    macro_hash[mh] = idx;
            }
            nmacros--;
            return;
        }
        h = (h + 1U) & mask;
    }
}

static void define_macro(const char *name, int is_func, int is_variadic,
                         int nparam, char *params[MAX_PARAMS], const char *body)
{
    unsigned h;

    if (!macro_hash_ready || (size_t)nmacros * 2U >= macro_hash_size) {
        macro_index_rebuild();
    }
    h = macro_hash_of(name);
    while (macro_hash[h] >= 0) {
        struct macro *e = &macros[macro_hash[h]];
        if (strcmp(e->name, name) == 0) {
            for (int p = 0; p < e->nparam; p++) free(e->params[p]);
            free(e->body);
            e->is_func     = is_func;
            e->is_variadic = is_variadic;
            e->nparam      = nparam;
            for (int p = 0; p < nparam; p++)
                e->params[p] = xstrdup_cpp(params[p]);
            e->body        = xstrdup_cpp(body);
            e->expanding   = 0;
            return;
        }
        h = (h + 1U) & (unsigned)(macro_hash_size - 1U);
    }
    if (nmacros >= cap_macros) {
        cap_macros = cap_macros ? cap_macros * 2 : 512;
        struct macro *nm2 = (struct macro *)realloc(macros,
                                (size_t)cap_macros * sizeof(struct macro));
        if (nm2 == NULL) {
            fprintf(stderr, "cpp: out of memory\n");
            exit(1);
        }
        macros = nm2;
    }
    int idx = nmacros++;
    struct macro *m = &macros[idx];
    memset(m, 0, sizeof(*m));
    m->name        = xstrdup_cpp(name);
    m->namelen     = strlen(m->name);
    m->is_func     = is_func;
    m->is_variadic = is_variadic;
    m->nparam      = nparam;
    for (int i = 0; i < nparam; i++) {
        m->params[i] = xstrdup_cpp(params[i]);
    }
    m->body = xstrdup_cpp(body);
    if ((size_t)nmacros * 2U >= macro_hash_size) {
        macro_index_rebuild();
    } else {
        macro_hash[h] = idx;
    }
}

static char *clean_source(const char *raw)
{
    /* Join backslash-newline and replace comments with spaces.
     * The result is never longer than the input, so write in place into a
     * single allocation instead of growing a string buffer per character. */
    size_t n = strlen(raw);
    char *out = (char *)malloc(n + 1U);
    if (out == NULL) {
        fprintf(stderr, "cpp: out of memory\n");
        exit(1);
    }
    const char *p = raw;
    char *o = out;
    int in_dq = 0, in_sq = 0;
    while (*p != '\0') {
        unsigned char c = (unsigned char)*p;
        if (!cpp_src_sp[c]) {
            const char *s = p;
            do { p++; } while (!cpp_src_sp[(unsigned char)*p]);
            memcpy(o, s, (size_t)(p - s));
            o += p - s;
            continue;
        }
        if (c == '\\') {
            if (p[1] == '\n') {
                p += 2;
                continue;
            }
            if (p[1] == '\r' && p[2] == '\n') {
                p += 3;
                continue;
            }
            if ((in_dq || in_sq) && p[1] != '\0') {
                *o++ = *p++;
                *o++ = *p++;
                continue;
            }
            *o++ = *p++;
            continue;
        }
        if (c == '/' && !in_dq && !in_sq && p[1] == '*') {
            *o++ = ' ';
            p += 2;
            while (*p != '\0') {
                unsigned char cc = (unsigned char)*p;
                if (!cpp_cmt_sp[cc]) {
                    const char *s = p;
                    do { p++; } while (!cpp_cmt_sp[(unsigned char)*p]);
                    (void)s;
                    continue;
                }
                if (cc == '\\') {
                    if (p[1] == '\n') { p += 2; continue; }
                    if (p[1] == '\r' && p[2] == '\n') { p += 3; continue; }
                    p++;
                    continue;
                }
                if (cc == '*') {
                    if (p[1] == '/') {
                        p += 2;
                        break;
                    }
                    p++;
                    continue;
                }
                /* newline */
                *o++ = '\n';
                p++;
            }
            continue;
        }
        if (c == '/' && !in_dq && !in_sq && p[1] == '/') {
            p += 2;
            const char *nl = strchr(p, '\n');
            if (nl == NULL)
                break;
            p = nl;
            continue;
        }
        if (c == '"' && !in_sq)
            in_dq = !in_dq;
        else if (c == '\'' && !in_dq)
            in_sq = !in_sq;
        *o++ = *p++;
    }
    *o = '\0';
    return out;
}

static inline int is_ident_start(char c)
{
    return cpp_ids[(unsigned char)c];
}

static inline int is_ident_cont(char c)
{
    return cpp_idc[(unsigned char)c];
}

/* Read an identifier into buf (bufsz incl. NUL).  An identifier that does
 * not fit is a loud error: the old loops silently truncated at 127 chars
 * and then matched the truncated prefix against macros. */
static void read_cpp_ident(const char **pp, char *buf, size_t bufsz)
{
    const char *p = *pp;
    const char *s = p;
    while (cpp_idc[(unsigned char)*p])
        p++;
    size_t l = (size_t)(p - s);
    if (l + 1U > bufsz) {
        fprintf(stderr, "cpp: identifier too long (max %u chars)\n",
                (unsigned)(bufsz - 1U));
        exit(1);
    }
    memcpy(buf, s, l);
    buf[l] = '\0';
    *pp = p;
}

/* -------------------------------------------------------------------------
 * Multiple-include guard cache.
 *
 * Kernel headers are wrapped in `#ifndef GUARD / #define GUARD ... #endif`
 * and are included over and over in one TU.  Re-reading and re-cleaning the
 * whole file only to skip every line as inactive is expensive.  Detect
 * simple full-file guards once and, while the guard macro is defined,
 * reproduce the skipped file's output (one newline per logical line)
 * without opening it.
 * ------------------------------------------------------------------------- */
struct guard_entry {
    char  *path;
    char  *guard;
    char  *prefix;     /* active whitespace lines before the guard */
    size_t prefix_len;
    char  *suffix;     /* active whitespace lines after the final #endif */
    size_t suffix_len;
    size_t lines;      /* lines between guard line and final #endif */
};
static struct guard_entry *guard_cache = NULL;
static int    nguard_cache = 0;
static int    cap_guard_cache = 0;

static struct guard_entry *guard_cache_find(const char *path)
{
    for (int i = 0; i < nguard_cache; i++) {
        if (strcmp(guard_cache[i].path, path) == 0)
            return &guard_cache[i];
    }
    return NULL;
}

static char *dup_mem(const char *p, size_t n)
{
    char *d = (char *)malloc(n + 1U);
    if (d == NULL) {
        fprintf(stderr, "cpp: out of memory\n");
        exit(1);
    }
    memcpy(d, p, n);
    d[n] = '\0';
    return d;
}

static void guard_cache_add(const char *path, const char *guard,
                            const char *prefix, size_t prefix_len,
                            const char *suffix, size_t suffix_len,
                            size_t lines)
{
    struct guard_entry *e = guard_cache_find(path);
    if (e == NULL) {
        if (nguard_cache >= cap_guard_cache) {
            cap_guard_cache = cap_guard_cache ? cap_guard_cache * 2 : 64;
            struct guard_entry *nc = (struct guard_entry *)realloc(guard_cache,
                                    (size_t)cap_guard_cache * sizeof(*guard_cache));
            if (nc == NULL) {
                fprintf(stderr, "cpp: out of memory\n");
                exit(1);
            }
            guard_cache = nc;
        }
        e = &guard_cache[nguard_cache++];
        e->path = xstrdup_cpp(path);
    } else {
        free(e->guard);
        free(e->prefix);
        free(e->suffix);
    }
    e->guard      = xstrdup_cpp(guard);
    e->prefix     = dup_mem(prefix, prefix_len);
    e->prefix_len = prefix_len;
    e->suffix     = dup_mem(suffix, suffix_len);
    e->suffix_len = suffix_len;
    e->lines      = lines;
}

static void guard_cache_clear(void)
{
    for (int i = 0; i < nguard_cache; i++) {
        free(guard_cache[i].path);
        free(guard_cache[i].guard);
        free(guard_cache[i].prefix);
        free(guard_cache[i].suffix);
    }
    nguard_cache = 0;
}

/* Parse `#ifndef GUARD` or `#if !defined(GUARD)` on the first directive line
 * and verify the guard wraps the entire file (no depth-1 #else/#elif and
 * nothing but whitespace after the matching final #endif).  Returns 1 and
 * fills guard/lines on success. */
static int detect_guard(const char *src, char *guard, size_t gsz,
                        const char **prefix_p, size_t *prefix_len_p,
                        const char **suffix_p, size_t *suffix_len_p,
                        size_t *lines_out)
{
    size_t src_len = strlen(src);
    const char *p = src;
    const char *guard_line_start = NULL;
    const char *suffix_start = NULL;
    size_t cur_line = 0, guard_line = 0, endif_line = 0;
    int started = 0, seen_define = 0, depth = 0;
    guard[0] = '\0';
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        const char *end = nl != NULL ? nl : p + strlen(p);
        const char *s = p;
        while (s < end && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
        int blank = (s == end);

        if (depth == 0) {
            if (blank) goto next_line;
            if (!started) {
                if (*s != '#') return 0;
                guard_line_start = p;
                guard_line = cur_line;
                s++;
                while (s < end && (*s == ' ' || *s == '\t')) s++;
                const char *kw = s;
                while (s < end && (isalnum((unsigned char)*s) || *s == '_')) s++;
                size_t kwlen = (size_t)(s - kw);
                int is_ifndef = (kwlen == 6 && memcmp(kw, "ifndef", 6) == 0);
                int is_if = (kwlen == 2 && memcmp(kw, "if", 2) == 0);
                if (!is_ifndef && !is_if) return 0;
                while (s < end && (*s == ' ' || *s == '\t')) s++;
                if (is_if) {
                    if (s >= end || *s != '!') return 0;
                    s++;
                    while (s < end && (*s == ' ' || *s == '\t')) s++;
                    if ((size_t)(end - s) < 7 || memcmp(s, "defined", 7) != 0) return 0;
                    s += 7;
                    while (s < end && (*s == ' ' || *s == '\t')) s++;
                    int paren = 0;
                    if (s < end && *s == '(') { paren = 1; s++; }
                    while (s < end && (*s == ' ' || *s == '\t')) s++;
                    const char *id = s;
                    while (s < end && (isalnum((unsigned char)*s) || *s == '_')) s++;
                    size_t idlen = (size_t)(s - id);
                    if (idlen == 0 || idlen >= gsz) return 0;
                    memcpy(guard, id, idlen);
                    guard[idlen] = '\0';
                    while (s < end && (*s == ' ' || *s == '\t')) s++;
                    if (paren) {
                        if (s >= end || *s != ')') return 0;
                        s++;
                        while (s < end && (*s == ' ' || *s == '\t')) s++;
                    }
                    if (s != end) return 0;
                } else {
                    const char *id = s;
                    while (s < end && (isalnum((unsigned char)*s) || *s == '_')) s++;
                    size_t idlen = (size_t)(s - id);
                    if (idlen == 0 || idlen >= gsz) return 0;
                    memcpy(guard, id, idlen);
                    guard[idlen] = '\0';
                    while (s < end && (*s == ' ' || *s == '\t')) s++;
                    if (s != end) return 0;
                }
                started = 1;
                depth = 1;
                goto next_line;
            }
            return 0;
        }

        if (!blank && *s == '#') {
            s++;
            while (s < end && (*s == ' ' || *s == '\t')) s++;
            const char *kw = s;
            while (s < end && (isalnum((unsigned char)*s) || *s == '_')) s++;
            size_t kwlen = (size_t)(s - kw);
            int is_ifdir = (kwlen == 2 && memcmp(kw, "if", 2) == 0) ||
                           (kwlen == 5 && memcmp(kw, "ifdef", 5) == 0) ||
                           (kwlen == 6 && memcmp(kw, "ifndef", 6) == 0);
            int is_endif = (kwlen == 5 && memcmp(kw, "endif", 5) == 0);
            int is_elseish = (kwlen == 4 && memcmp(kw, "else", 4) == 0) ||
                             (kwlen == 4 && memcmp(kw, "elif", 4) == 0) ||
                             (kwlen == 7 && memcmp(kw, "elifdef", 7) == 0) ||
                             (kwlen == 8 && memcmp(kw, "elifndef", 8) == 0);
            if (depth == 1 && !seen_define) {
                if (kwlen == 6 && memcmp(kw, "define", 6) == 0) {
                    while (s < end && (*s == ' ' || *s == '\t')) s++;
                    const char *id = s;
                    while (s < end && (isalnum((unsigned char)*s) || *s == '_')) s++;
                    size_t idlen = (size_t)(s - id);
                    if (idlen != strlen(guard) || memcmp(id, guard, idlen) != 0)
                        return 0;
                    seen_define = 1;
                } else {
                    return 0;
                }
            } else if (is_ifdir) {
                depth++;
            } else if (is_endif) {
                depth--;
                if (depth < 0) return 0;
                if (depth == 0) {
                    endif_line = cur_line;
                    suffix_start = nl != NULL ? nl + 1 : end;
                }
            } else if (depth == 1 && is_elseish) {
                return 0;
            }
        } else if (depth == 1 && !seen_define && !blank) {
            return 0;
        }

    next_line:
        cur_line++;
        if (nl == NULL) break;
        p = nl + 1;
    }
    if (!started || !seen_define || depth != 0 || suffix_start == NULL) return 0;
    *prefix_p     = src;
    *prefix_len_p = (size_t)(guard_line_start - src);
    *suffix_p     = suffix_start;
    *suffix_len_p = (size_t)((src + src_len) - suffix_start);
    *lines_out    = endif_line - guard_line + 1U;
    return 1;
}

static char *expand_text(const char *input);

/*
 * The _Pragma operator (C99 6.10.9) is evaluated during preprocessing and
 * produces no tokens: _Pragma("...") behaves like #pragma <destringized
 * text>.  This dialect accepts and ignores every pragma (#pragma handling
 * below does the same), so the operator only has to be recognised and
 * removed from the fully expanded output line.
 *
 * The line is compacted in place.  String and character literals are
 * copied verbatim, so the text of a stringified _Pragma is left alone, and
 * a single space is left behind so neighbouring tokens cannot merge (e.g.
 * "a _Pragma("...") b" must stay two tokens).
 */
static void
strip_pragmas(char *s)
{
    char *r = s, *w = s;
    char prev = 0;

    while (*r) {
        if (r[0] == '_' && strncmp(r, "_Pragma", 7) == 0 &&
            !(prev != 0 && cpp_idc[(unsigned char)prev])) {
            char *p = r + 7;

            if (!(p[0] != 0 && cpp_idc[(unsigned char)p[0]])) {
                while (*p == ' ' || *p == '\t')
                    p++;
                if (*p == '(') {
                    char *q;
                    p++;
                    while (*p == ' ' || *p == '\t')
                        p++;
                    if (*p != '"') {
                        fprintf(stderr, "cpp: _Pragma operator requires a string literal\n");
                        exit(1);
                    }
                    q = p + 1;
                    while (*q && *q != '"') {
                        if (*q == '\\' && q[1])
                            q++;
                        q++;
                    }
                    if (*q != '"') {
                        fprintf(stderr, "cpp: unterminated _Pragma string literal\n");
                        exit(1);
                    }
                    q++;
                    while (*q == ' ' || *q == '\t')
                        q++;
                    if (*q != ')') {
                        fprintf(stderr, "cpp: _Pragma operator requires ')'\n");
                        exit(1);
                    }
                    /* Drop the operator; keep one space for token spacing. */
                    *w++ = ' ';
                    prev = ' ';
                    r = q + 1;
                    continue;
                }
            }
        }
        if (*r == '"' || *r == '\'') {
            char quote = *r;

            *w++ = *r++;
            while (*r) {
                if (*r == '\\' && r[1])
                    *w++ = *r++;
                *w++ = *r;
                if (*r == quote) {
                    r++;
                    break;
                }
                r++;
            }
            prev = quote;
            continue;
        }
        prev = *r;
        *w++ = *r++;
    }
    *w = '\0';
}

/* cproc-linux: track macros expanded while prescanning a function-like
 * macro argument.  Argument expansion results are substituted into the
 * replacement list and rescanned; if a macro that was already expanded
 * still appears in that result (e.g. a self-referential object macro
 * "#define cur_file (G.cur_file)"), a second rescan would expand it
 * again.  Detect that case and substitute the raw argument instead so
 * the single replacement rescan expands it once. */
static struct macro **prescan_log;
static int prescan_nlog, prescan_cap;
static int prescan_depth;

static void
prescan_log_push(struct macro *m)
{
    if (prescan_depth <= 0) return;
    if (prescan_nlog == prescan_cap) {
        int nc = prescan_cap ? prescan_cap * 2 : 32;
        struct macro **nb = (struct macro **)realloc(prescan_log,
                                 (size_t)nc * sizeof(*nb));
        if (nb == NULL) { fprintf(stderr, "cpp: out of memory\n"); exit(1); }
        prescan_log = nb;
        prescan_cap = nc;
    }
    prescan_log[prescan_nlog++] = m;
}

static int
macro_is_identity(const struct macro *m)
{
    if (m->is_func || m->body == NULL) return 0;
    const char *b = m->body;
    while (*b == ' ' || *b == '\t' || *b == '\n' || *b == '\r') b++;
    size_t n = strlen(b);
    while (n > 0 && (b[n - 1] == ' ' || b[n - 1] == '\t' ||
                     b[n - 1] == '\n' || b[n - 1] == '\r'))
        n--;
    return n == m->namelen && memcmp(b, m->name, n) == 0;
}

static int
prescan_has_residual(const char *s, int start)
{
    const char *p = s;
    while (*p != '\0') {
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (*p != '\0' && *p != q) {
                if (*p == '\\' && p[1] != '\0') p++;
                p++;
            }
            if (*p != '\0') p++;
            continue;
        }
        if (is_ident_start(*p)) {
            const char *id = p;
            do { p++; } while (is_ident_cont(*p));
            size_t n = (size_t)(p - id);
            for (int k = start; k < prescan_nlog; k++) {
                struct macro *m = prescan_log[k];
                /* Only object-like self-reference needs the raw-argument
                 * fallback (e.g. "#define cur_file (G.cur_file)").  Applying
                 * it when a function-like macro was expanded during the
                 * prescan breaks legitimate nesting: Linux's min() expands
                 * to a BUILD_BUG_ON_MSG() call inside the argument of an
                 * outer BUILD_BUG_ON_MSG(), and falling back to the raw
                 * argument leaves that inner call unexpandable because the
                 * outer macro is disabled while its replacement is
                 * rescanned. */
                if (m != NULL && m->namelen == n &&
                    memcmp(m->name, id, n) == 0 &&
                    !m->is_func && !macro_is_identity(m))
                    return 1;
            }
            continue;
        }
        p++;
    }
    return 0;
}

static char *
expand_arg_for_subst(const char *arg)
{
    int start = prescan_nlog;
    prescan_depth++;
    char *ex = expand_text(arg);
    prescan_depth--;
    int residual = prescan_has_residual(ex, start);
    if (prescan_depth == 0)
        prescan_nlog = 0;
    if (residual) {
        free(ex);
        return xstrdup_cpp(arg);
    }
    return ex;
}

/* cproc-linux: rescan boundary between a macro expansion and the
 * following input tokens.  Needed for the common idiom
 * CONCATENATE(name_, N)(args) where a function-like macro name is
 * produced at the end of an expansion and its '(' comes from the
 * enclosing text.  Returns nonzero when the rest of *p was consumed. */
static int join_depth;
static int
append_expansion(struct sbuf *sb, char *ex, const char *p, struct macro *origin)
{
    const char *end = ex + strlen(ex);
    const char *t = end;
    const char *idend;
    size_t idlen;
    char id[128];
    struct macro *m2;

    while (t > ex && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\n'))
        t--;
    idend = t;
    while (t > ex && is_ident_cont(t[-1]))
        t--;
    if (t < idend && is_ident_start(*t) && (idlen = (size_t)(idend - t)) < sizeof(id) && join_depth < 64) {
        memcpy(id, t, idlen);
        id[idlen] = '\0';
        m2 = find_macro(id);
        /* Do not re-invoke the macro whose expansion just produced this
         * trailing name (e.g. BusyBox "#define xstrtou(rest) xstrtou##rest"
         * followed by "(params)"); it is disabled in its own expansion. */
        if (m2 != NULL && m2->is_func && m2 != origin) {
            const char *q = p;
            while (*q == ' ' || *q == '\t' || *q == '\n') q++;
            if (*q == '(') {
                for (const char *z = ex; z < t; z++) sb_addc(sb, *z);
                size_t plen = strlen(p);
                char *combined = (char *)malloc(idlen + plen + 1U);
                if (combined == NULL) { fprintf(stderr, "cpp: out of memory\n"); exit(1); }
                memcpy(combined, t, idlen);
                memcpy(combined + idlen, p, plen + 1U);
                join_depth++;
                char *ex2 = expand_text(combined);
                join_depth--;
                free(combined);
                sb_adds(sb, ex2);
                free(ex2);
                free(ex);
                return 1;
            }
        }
    }
    sb_adds_boundary(sb, ex, p);
    return 0;
}

static void
append_stringized(struct sbuf *out, const char *arg)
{
    sb_addc(out, '"');
    int in_dq = 0, in_sq = 0, esc = 0, pending_space = 0, have = 0;
    for (const char *p = arg; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (!in_dq && !in_sq && (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v')) {
            if (have)
                pending_space = 1;
            continue;
        }
        if (pending_space) {
            sb_addc(out, ' ');
            pending_space = 0;
        }
        have = 1;
        int inside_literal = in_dq || in_sq;
        if (in_dq) {
            if (esc) {
                esc = 0;
            } else if (c == '\\') {
                esc = 1;
            } else if (c == '"') {
                in_dq = 0;
            }
        } else if (in_sq) {
            if (esc) {
                esc = 0;
            } else if (c == '\\') {
                esc = 1;
            } else if (c == '\'') {
                in_sq = 0;
            }
        } else if (c == '"') {
            in_dq = 1;
        } else if (c == '\'') {
            in_sq = 1;
        }
        /* GCC only escapes backslashes that occur inside a string or
         * character literal in the stringized token; a bare '\' in an
         * assembly macro argument (e.g. #x for \reg) stays single. */
        if (c == '"' || (c == '\\' && inside_literal))
            sb_addc(out, '\\');
        sb_addc(out, (char)c);
    }
    sb_addc(out, '"');
}

static char *expand_macro_body(struct macro *m, char **args, int nargs)
{
    struct sbuf sb;
    char *cache[MAX_PARAMS];
    sb_init(&sb);
    for (int k = 0; k < MAX_PARAMS; k++) cache[k] = NULL;
    const char *p = m->body;
    int in_dq = 0, in_sq = 0;
    int paste_next = 0;
    int just_pasted = 0; /* previous loop token was ## */
    while (*p != '\0') {
        int pasted = just_pasted;
        just_pasted = 0;
        if (!in_dq && !in_sq && p[0] == '#' && p[1] != '#') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (is_ident_start(*p)) {
                char id[128];
                read_cpp_ident(&p, id, sizeof(id));
                int matched = -1;
                for (int k = 0; k < m->nparam; k++) {
                    if (strcmp(m->params[k], id) == 0) { matched = k; break; }
                }
                if (matched >= 0) {
                    append_stringized(&sb, matched < nargs ? args[matched] : "");
                    continue;
                }
            }
            sb_addc(&sb, '#');
            continue;
        }
        if (!in_dq && !in_sq && p[0] == '#' && p[1] == '#') {
            while (sb.len > 0 && (sb.data[sb.len - 1U] == ' ' || sb.data[sb.len - 1U] == '\t')) {
                sb.data[--sb.len] = '\0';
            }
            p += 2;
            while (*p == ' ' || *p == '\t') p++;
            /* GNU extension: ", ## __VA_ARGS__" (or named variadic) drops
             * the comma when the variadic argument is empty. */
            if (is_ident_start(*p)) {
                const char *idp = p;
                char nextid[128];
                read_cpp_ident(&idp, nextid, sizeof(nextid));
                int consumed = 0;
                for (int k = 0; k < m->nparam; k++) {
                    if (strcmp(m->params[k], nextid) == 0 && m->is_variadic && k == m->nparam - 1) {
                        char *exsp = (k < nargs) ? expand_text(args[k]) : xstrdup_cpp("");
                        const char *q = exsp;
                        while (*q == ' ' || *q == '\t' || *q == '\n') q++;
                        int empty = (*q == '\0');
                        free(exsp);
                        if (empty) {
                            size_t l = sb.len;
                            while (l > 0 && (sb.data[l-1] == ' ' || sb.data[l-1] == '\t')) l--;
                            if (l > 0 && sb.data[l-1] == ',') {
                                sb.len = l - 1;
                                sb.data[sb.len] = '\0';
                            }
                            p = idp;
                            consumed = 1;
                        }
                    }
                }
                if (!consumed)
                    paste_next = 1;
            } else {
                paste_next = 1;
            }
            just_pasted = 1;
            continue;
        }
        if (in_dq) {
            if (*p == '"') { in_dq = 0; sb_addc(&sb, *p++); continue; }
            if (*p == '\\' && p[1] != '\0') {
                sb_addn(&sb, p, 2);
                p += 2;
                continue;
            }
            if (*p != '\\' && *p != '"') {
                const char *s = p;
                while (*p != '\0' && *p != '"' && *p != '\\') p++;
                sb_addn(&sb, s, (size_t)(p - s));
                continue;
            }
            sb_addc(&sb, *p++);
            continue;
        }
        if (in_sq) {
            if (*p == '\'') { in_sq = 0; sb_addc(&sb, *p++); continue; }
            if (*p == '\\' && p[1] != '\0') {
                sb_addn(&sb, p, 2);
                p += 2;
                continue;
            }
            if (*p != '\\' && *p != '\'') {
                const char *s = p;
                while (*p != '\0' && *p != '\'' && *p != '\\') p++;
                sb_addn(&sb, s, (size_t)(p - s));
                continue;
            }
            sb_addc(&sb, *p++);
            continue;
        }
        if (*p == '"') { in_dq = 1; sb_addc(&sb, *p++); continue; }
        if (*p == '\'') { in_sq = 1; sb_addc(&sb, *p++); continue; }
        if (is_ident_start(*p)) {
            char id[128];
            read_cpp_ident(&p, id, sizeof(id));
            int matched = -1;
            for (int k = 0; k < m->nparam; k++) {
                if (strcmp(m->params[k], id) == 0) { matched = k; break; }
            }
            if (matched >= 0) {
                if (matched >= nargs) {
                    /* omitted variadic argument expands to nothing */
                    continue;
                }
                /* Do not pre-expand if immediately before/after ## */
                const char *after = p;
                while (*after == ' ' || *after == '\t') after++;
                int next_is_paste = after[0] == '#' && after[1] == '#';
                const char *sub = args[matched];
                if (!next_is_paste && !pasted) {
                    /* Expand each macro argument once and reuse the
                     * result for every occurrence (so __COUNTER__ inside
                     * an argument yields one consistent token). */
                    if (cache[matched] == NULL)
                        cache[matched] = expand_arg_for_subst(args[matched]);
                    sub = cache[matched];
                }
                if (paste_next) {
                    sb_adds(&sb, sub);
                    paste_next = 0;
                } else {
                    sb_adds_boundary(&sb, sub, next_is_paste ? NULL : p);
                }
            } else {
                sb_adds(&sb, id);
                paste_next = 0;
            }
            continue;
        }
        {
            const char *s = p;
            while (!cpp_body_sp[(unsigned char)*p]) p++;
            if (p > s) {
                sb_addn(&sb, s, (size_t)(p - s));
                paste_next = 0;
            }
            if (*p == '\0')
                break;
        }
    }
    for (int k = 0; k < MAX_PARAMS; k++) free(cache[k]);
    return sb.data;
}

static char *expand_text(const char *input)
{
    int is_top = cpp_expand_top;
    cpp_expand_top = 0;
    struct sbuf sb;
    sb_init(&sb);
    const char *p = input;
    int in_dq = 0, in_sq = 0;

    while (*p != '\0') {
        if (in_dq) {
            if (*p == '"') { in_dq = 0; sb_addc(&sb, *p++); continue; }
            if (*p == '\\' && p[1] != '\0') {
                sb_addn(&sb, p, 2);
                p += 2;
                continue;
            }
            if (*p != '\\' && *p != '"') {
                const char *s = p;
                while (*p != '\0' && *p != '"' && *p != '\\') p++;
                sb_addn(&sb, s, (size_t)(p - s));
                continue;
            }
            sb_addc(&sb, *p++);
            continue;
        }
        if (in_sq) {
            if (*p == '\'') { in_sq = 0; sb_addc(&sb, *p++); continue; }
            if (*p == '\\' && p[1] != '\0') {
                sb_addn(&sb, p, 2);
                p += 2;
                continue;
            }
            if (*p != '\\' && *p != '\'') {
                const char *s = p;
                while (*p != '\0' && *p != '\'' && *p != '\\') p++;
                sb_addn(&sb, s, (size_t)(p - s));
                continue;
            }
            sb_addc(&sb, *p++);
            continue;
        }
        if (*p == '"') { in_dq = 1; sb_addc(&sb, *p++); continue; }
        if (*p == '\'') { in_sq = 1; sb_addc(&sb, *p++); continue; }
        if (is_ident_start(*p)) {
            const char *id_start = p;
            unsigned h = 2166136261U;
            do {
                h ^= (unsigned char)*p;
                h *= 16777619U;
                p++;
            } while (cpp_idc[(unsigned char)*p]);
            size_t idlen = (size_t)(p - id_start);
            if (idlen >= 128) {
                fprintf(stderr, "cpp: identifier too long (max 127 chars)\n");
                exit(1);
            }

            struct macro *m = find_macro_raw(id_start, idlen, h);
            if (m == NULL || m->expanding) {
                if (m == NULL && idlen >= 2 && id_start[0] == '_' && id_start[1] == '_') {
                    if (idlen == 8 && memcmp(id_start, "__FILE__", 8) == 0) {
                        sb_addc(&sb, '"');
                        for (const char *f = cpp_cur_file; *f != '\0'; f++) {
                            if (*f == '"' || *f == '\\') {
                                sb_addc(&sb, '\\');
                            }
                            sb_addc(&sb, *f);
                        }
                        sb_addc(&sb, '"');
                        continue;
                    }
                    if (idlen == 8 && memcmp(id_start, "__LINE__", 8) == 0) {
                        char num[24];
                        snprintf(num, sizeof(num), "%d", cpp_cur_line);
                        sb_adds(&sb, num);
                        continue;
                    }
                    if (idlen == 11 && memcmp(id_start, "__COUNTER__", 11) == 0) {
                        char num[24];
                        snprintf(num, sizeof(num), "%d", cpp_counter++);
                        sb_adds(&sb, num);
                        continue;
                    }
                }
                sb_addn(&sb, id_start, idlen);
                continue;
            }
            if (!m->is_func) {
                prescan_log_push(m);
                m->expanding = 1;
                char *ex = expand_text(m->body);
                m->expanding = 0;
                if (append_expansion(&sb, ex, p, m))
                    return sb.data;
                free(ex);
                continue;
            }
            const char *q = p;
            while (*q == ' ' || *q == '\t' || *q == '\n') q++;
            if (*q != '(') {
                if (*q == '\0' && is_top) {
                    /* The '(' of a function-like macro invocation may be
                     * on the next source line (e.g. glibc
                     * __attribute_deprecated_msg__).  Ask process_file to
                     * join the next line before deciding.  Never do this
                     * for nested macro-body rescans: an object macro body
                     * may end with a function-like macro name whose '(' is
                     * in the following source tokens. */
                    cpp_unterminated = 1;
                    sb_addn(&sb, id_start, idlen);
                    return sb.data;
                }
                sb_addn(&sb, id_start, idlen);
                continue;
            }
            q++;
            char *args[MAX_PARAMS];
            int nargs = 0;
            while (*q == ' ' || *q == '\t' || *q == '\n') q++;
            if (*q != ')') {
                while (*q != '\0') {
                    struct sbuf ab;
                    sb_init(&ab);
                    int depth = 0, adq = 0, asq = 0;
                    while (*q != '\0') {
                        if (*q == '"' && !asq) adq = !adq;
                        else if (*q == '\'' && !adq) asq = !asq;
                        else if (*q == '\\' && (adq || asq) && q[1] != '\0') {
                            sb_addc(&ab, *q++);
                            sb_addc(&ab, *q++);
                            continue;
                        } else if (!adq && !asq) {
                            if (*q == '(') depth++;
                            else if (*q == ')') {
                                if (depth == 0) break;
                                depth--;
                            } else if (*q == ',' && depth == 0) {
                                if (!m->is_variadic || nargs + 1 < m->nparam) {
                                    break;
                                }
                            }
                        }
                        sb_addc(&ab, *q++);
                    }
                    if (nargs >= MAX_PARAMS) {
                        fprintf(stderr, "cpp: too many macro arguments (max %d)\n", MAX_PARAMS);
                        exit(1);
                    }
                    args[nargs++] = ab.data;
                    if (*q == ',') {
                        q++;
                        while (*q == ' ' || *q == '\t' || *q == '\n') q++;
                    } else {
                        break;
                    }
                }
            }
            if (*q == ')') {
                q++;
            } else {
                /*
                 * Unterminated invocation: the text ended before the
                 * closing ')'.  A function-like macro call may legally
                 * span source lines, so the caller (process_file) joins
                 * the next line and calls us again; see cpp_unterminated.
                 */
                for (int k = 0; k < nargs; k++) {
                    free(args[k]);
                }
                cpp_unterminated = 1;
                sb_addn(&sb, id_start, idlen);
                return sb.data;
            }
            p = q;
            /* Arguments are macro-expanded before substitution; the
             * macro itself is disabled only while rescanning its own
             * replacement list (so nested F(F(x)) expands). */
            char *rep = expand_macro_body(m, args, nargs);
            prescan_log_push(m);
            m->expanding = 1;
            char *ex  = expand_text(rep);
            m->expanding = 0;
            free(rep);
            for (int k = 0; k < nargs; k++) free(args[k]);
            if (append_expansion(&sb, ex, p, m))
                return sb.data;
            free(ex);
            continue;
        }
        {
            const char *id_start = p;
            (void)id_start;
            const char *s = p;
            while (!cpp_exp_sp[(unsigned char)*p]) p++;
            if (p > s)
                sb_addn(&sb, s, (size_t)(p - s));
            if (*p == '\0')
                break;
        }
    }
    return sb.data;
}

/* -------------------------------------------------------------------------
 * #if Constant Expression Evaluator
 * ------------------------------------------------------------------------- */

static const char *if_p;

static int64_t eval_cond(void);

static void skip_if_ws(void)
{
    while (*if_p == ' ' || *if_p == '\t') if_p++;
}

static int64_t eval_primary(void)
{
    skip_if_ws();
    if (*if_p == '(') {
        if_p++;
        int64_t v = eval_cond();
        skip_if_ws();
        if (*if_p == ')') if_p++;
        return v;
    }
    if (isdigit((unsigned char)*if_p)) {
        char *end = NULL;
        int64_t v = (int64_t)strtoull(if_p, &end, 0);
        if_p = end;
        while (*if_p == 'u' || *if_p == 'U' || *if_p == 'l' || *if_p == 'L') if_p++;
        return v;
    }
    if (*if_p == '\'') {
        if_p++;
        int64_t v = (uint8_t)*if_p++;
        if (v == '\\' && *if_p != '\0') v = (uint8_t)*if_p++;
        if (*if_p == '\'') if_p++;
        return v;
    }
    if (is_ident_start(*if_p)) {
        char id[128];
        read_cpp_ident(&if_p, id, sizeof(id));
        return 0; /* undefined identifier evaluates to 0 in #if */
    }
    return 0;
}

static int64_t eval_unary(void)
{
    skip_if_ws();
    if (*if_p == '!') { if_p++; return !eval_unary(); }
    if (*if_p == '~') { if_p++; return ~eval_unary(); }
    if (*if_p == '-') { if_p++; return -eval_unary(); }
    if (*if_p == '+') { if_p++; return eval_unary(); }
    return eval_primary();
}

static int64_t cpp_s64_divmod(int64_t a, int64_t b, int64_t *rem_out)
{
    if (b == 0) {
        if (rem_out) *rem_out = 0;
        return 0;
    }
    int neg_q = (a < 0) ^ (b < 0);
    int neg_r = (a < 0);
    uint64_t ua = (a < 0) ? (0ULL - (uint64_t)a) : (uint64_t)a;
    uint64_t ub = (b < 0) ? (0ULL - (uint64_t)b) : (uint64_t)b;
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((ua >> i) & 1ULL);
        if (r >= ub) {
            r -= ub;
            q |= (1ULL << i);
        }
    }
    if (rem_out) *rem_out = neg_r ? -(int64_t)r : (int64_t)r;
    return neg_q ? -(int64_t)q : (int64_t)q;
}

static int64_t eval_mul(void)
{
    int64_t v = eval_unary();
    for (;;) {
        skip_if_ws();
        if (*if_p == '*') { if_p++; v *= eval_unary(); }
        else if (*if_p == '/') {
            if_p++;
            int64_t d = eval_unary();
            v = cpp_s64_divmod(v, d, NULL);
        } else if (*if_p == '%') {
            if_p++;
            int64_t d = eval_unary();
            int64_t r = 0;
            (void)cpp_s64_divmod(v, d, &r);
            v = r;
        } else break;
    }
    return v;
}

static int64_t eval_add(void)
{
    int64_t v = eval_mul();
    for (;;) {
        skip_if_ws();
        if (*if_p == '+') { if_p++; v += eval_mul(); }
        else if (*if_p == '-') { if_p++; v -= eval_mul(); }
        else break;
    }
    return v;
}

static int64_t eval_shift(void)
{
    int64_t v = eval_add();
    for (;;) {
        skip_if_ws();
        if (if_p[0] == '<' && if_p[1] == '<') { if_p += 2; v <<= eval_add(); }
        else if (if_p[0] == '>' && if_p[1] == '>') { if_p += 2; v >>= eval_add(); }
        else break;
    }
    return v;
}

static int64_t eval_rel(void)
{
    int64_t v = eval_shift();
    for (;;) {
        skip_if_ws();
        if (if_p[0] == '<' && if_p[1] == '=') { if_p += 2; v = (v <= eval_shift()); }
        else if (if_p[0] == '>' && if_p[1] == '=') { if_p += 2; v = (v >= eval_shift()); }
        else if (*if_p == '<') { if_p++; v = (v < eval_shift()); }
        else if (*if_p == '>') { if_p++; v = (v > eval_shift()); }
        else break;
    }
    return v;
}

static int64_t eval_eq(void)
{
    int64_t v = eval_rel();
    for (;;) {
        skip_if_ws();
        if (if_p[0] == '=' && if_p[1] == '=') { if_p += 2; v = (v == eval_rel()); }
        else if (if_p[0] == '!' && if_p[1] == '=') { if_p += 2; v = (v != eval_rel()); }
        else break;
    }
    return v;
}

static int64_t eval_band(void)
{
    int64_t v = eval_eq();
    for (;;) {
        skip_if_ws();
        if (if_p[0] == '&' && if_p[1] != '&') { if_p++; v &= eval_eq(); }
        else break;
    }
    return v;
}

static int64_t eval_bxor(void)
{
    int64_t v = eval_band();
    for (;;) {
        skip_if_ws();
        if (*if_p == '^') { if_p++; v ^= eval_band(); }
        else break;
    }
    return v;
}

static int64_t eval_bor(void)
{
    int64_t v = eval_bxor();
    for (;;) {
        skip_if_ws();
        if (if_p[0] == '|' && if_p[1] != '|') { if_p++; v |= eval_bxor(); }
        else break;
    }
    return v;
}

static int64_t eval_land(void)
{
    int64_t v = eval_bor();
    for (;;) {
        skip_if_ws();
        if (if_p[0] == '&' && if_p[1] == '&') {
            if_p += 2;
            int64_t r = eval_bor();
            v = (v && r);
        } else break;
    }
    return v;
}

static int64_t eval_lor(void)
{
    int64_t v = eval_land();
    for (;;) {
        skip_if_ws();
        if (if_p[0] == '|' && if_p[1] == '|') {
            if_p += 2;
            int64_t r = eval_land();
            v = (v || r);
        } else break;
    }
    return v;
}

static int64_t eval_cond(void)
{
    int64_t c = eval_lor();
    skip_if_ws();
    if (*if_p == '?') {
        if_p++;
        int64_t t = eval_cond();
        skip_if_ws();
        if (*if_p == ':') if_p++;
        int64_t f = eval_cond();
        return c ? t : f;
    }
    return c;
}


static int cpp_has_include(const char *fn)
{
    char buf[1024];
    if (access(fn, R_OK) == 0) return 1;
    if (g_opts != NULL) {
        for (int i = 0; i < g_opts->ninc_dirs; i++) {
            if (snprintf(buf, sizeof(buf), "%s/%s", g_opts->inc_dirs[i], fn) >= (int)sizeof(buf)) continue;
            if (access(buf, R_OK) == 0) return 1;
        }
    }
    if ((g_opts == NULL || !g_opts->nostdinc) &&
        snprintf(buf, sizeof(buf), "%s/%s", cpp_sysinc(), fn) < (int)sizeof(buf) &&
        access(buf, R_OK) == 0) return 1;
    return 0;
}

static int eval_if_expr(const char *expr)
{
    /* Pre-expand defined(...) before macro expansion */
    struct sbuf pre;
    sb_init(&pre);
    const char *p = expr;
    while (*p != '\0') {
        if (strncmp(p, "__has_include", 13) == 0 && !is_ident_cont(p[13])) {
            const char *q = p + 13;
            while (*q == ' ' || *q == '\t') q++;
            int found = 0;
            if (*q == '(') {
                q++;
                while (*q == ' ' || *q == '\t') q++;
                char endc = (*q == '<') ? '>' : '"';
                if (*q == '<' || *q == '"') {
                    q++;
                    char fn2[512];
                    size_t fl = 0;
                    while (*q != '\0' && *q != endc) {
                        if (fl + 1U >= sizeof(fn2)) { fprintf(stderr, "cpp: __has_include path too long\n"); exit(1); }
                        fn2[fl++] = *q++;
                    }
                    fn2[fl] = '\0';
                    found = cpp_has_include(fn2);
                }
                while (*q != '\0' && *q != ')') q++;
                if (*q == ')') q++;
            }
            sb_adds(&pre, found ? "1" : "0");
            p = q;
            continue;
        }
        if (strncmp(p, "defined", 7) == 0 && !is_ident_cont(p[7])) {
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
            int paren = 0;
            if (*p == '(') { paren = 1; p++; }
            while (*p == ' ' || *p == '\t') p++;
            char id[128];
            read_cpp_ident(&p, id, sizeof(id));
            while (*p == ' ' || *p == '\t') p++;
            if (paren && *p == ')') p++;
            sb_adds(&pre, find_macro(id) ? "1" : "0");
            continue;
        }
        sb_addc(&pre, *p++);
    }
    char *ex = expand_text(pre.data);
    free(pre.data);
    if_p = ex;
    int64_t res = eval_cond();
    free(ex);
    return res != 0;
}

/* -------------------------------------------------------------------------
 * Dependency collection (-M/-MM/-MD/-MMD)
 * ------------------------------------------------------------------------- */

struct dep_entry {
    char *path;
    int   system;
};

static struct dep_entry *dep_entries = NULL;
static int dep_count = 0;
static int dep_cap = 0;

static void dep_free(void)
{
    for (int i = 0; i < dep_count; i++) free(dep_entries[i].path);
    free(dep_entries);
    dep_entries = NULL;
    dep_count = 0;
    dep_cap = 0;
}

static char *dep_normalize(const char *path)
{
    /* GCC strips a leading "./" from dependencies but otherwise keeps
     * the path spelling (including embedded ".." and "/./"). */
    while (path[0] == '.' && path[1] == '/') path += 2;
    size_t n = strlen(path);
    char *s = (char *)malloc(n + 1U);
    if (s == NULL) {
        fprintf(stderr, "cpp: out of memory\n");
        exit(1);
    }
    memcpy(s, path, n + 1U);
    return s;
}

static void dep_add(const char *path, int is_system)
{
    char *norm = dep_normalize(path);
    for (int i = 0; i < dep_count; i++) {
        if (strcmp(dep_entries[i].path, norm) == 0) {
            if (dep_entries[i].system && !is_system)
                dep_entries[i].system = 0;
            free(norm);
            return;
        }
    }
    if (dep_count >= dep_cap) {
        int cap = dep_cap ? dep_cap * 2 : 64;
        struct dep_entry *ne = (struct dep_entry *)realloc(dep_entries,
                                (size_t)cap * sizeof(*ne));
        if (ne == NULL) {
            fprintf(stderr, "cpp: out of memory\n");
            exit(1);
        }
        dep_entries = ne;
        dep_cap = cap;
    }
    dep_entries[dep_count].path = norm;
    dep_entries[dep_count].system = is_system;
    dep_count++;
}

static char *make_quote(const char *s, int quote)
{
    struct sbuf b;
    sb_init(&b);
    for (const char *p = s; *p != '\0'; p++) {
        char c = *p;
        if (quote && (c == ' ' || c == '\t' || c == '#')) {
            sb_addc(&b, '\\');
            sb_addc(&b, c);
        } else if (quote && c == '$') {
            sb_addc(&b, '$');
            sb_addc(&b, '$');
        } else {
            sb_addc(&b, c);
        }
    }
    return b.data;
}

static int dep_emit(const char *main_path)
{
    const struct cpp_opts *opts = g_opts;
    FILE *out = stdout;
    int close_out = 0;

    if (opts->dep_file != NULL && *opts->dep_file != '\0' &&
        strcmp(opts->dep_file, "-") != 0) {
        out = fopen(opts->dep_file, "w");
        if (out == NULL) {
            fprintf(stderr, "cpp: cannot open dependency file '%s': %s\n",
                    opts->dep_file, strerror(errno));
            return -1;
        }
        close_out = 1;
    }

    char *main_norm = main_path != NULL ? dep_normalize(main_path) : NULL;

    /* Targets */
    if (opts->ndep_targets > 0) {
        for (int i = 0; i < opts->ndep_targets; i++) {
            if (i != 0) fputc(' ', out);
            char *q = make_quote(opts->dep_targets[i],
                                 opts->dep_target_quote != NULL &&
                                 opts->dep_target_quote[i]);
            fputs(q, out);
            free(q);
        }
        fputs(":", out);
    } else {
        /* Default target: basename of the input with suffix .o. */
        const char *base = main_path != NULL ? main_path : "";
        const char *slash = strrchr(base, '/');
        if (slash != NULL) base = slash + 1;
        const char *dot = strrchr(base, '.');
        size_t stem = dot != NULL ? (size_t)(dot - base) : strlen(base);
        char *t = (char *)malloc(stem + 3U);
        if (t == NULL) {
            fprintf(stderr, "cpp: out of memory\n");
            if (close_out) fclose(out);
            free(main_norm);
            return -1;
        }
        memcpy(t, base, stem);
        t[stem] = '.';
        t[stem + 1] = 'o';
        t[stem + 2] = '\0';
        char *q = make_quote(t, 1);
        fputs(q, out);
        fputs(":", out);
        free(q);
        free(t);
    }

    int col = 0;
    int first = 1;
    for (int i = 0; i < dep_count; i++) {
        if (!opts->dep_include_system && dep_entries[i].system) continue;
        char *q = make_quote(dep_entries[i].path, 1);
        size_t qlen = strlen(q);
        if (first) {
            fputs(" ", out);
            col = 1;
            first = 0;
        } else if (col + 1 + (int)qlen > 72) {
            fputs(" \\\n ", out);
            col = 1;
        } else {
            fputc(' ', out);
            col++;
        }
        fputs(q, out);
        col += (int)qlen;
        free(q);
    }
    fputc('\n', out);

    if (opts->dep_phony) {
        for (int i = 0; i < dep_count; i++) {
            if (!opts->dep_include_system && dep_entries[i].system) continue;
            if (main_norm != NULL &&
                strcmp(dep_entries[i].path, main_norm) == 0)
                continue;
            char *q = make_quote(dep_entries[i].path, 1);
            fputs(q, out);
            fputs(":\n", out);
            free(q);
        }
    }

    free(main_norm);
    if (close_out) {
        if (fclose(out) != 0) {
            fprintf(stderr, "cpp: error writing dependency file '%s'\n",
                    opts->dep_file);
            return -1;
        }
    } else if (fflush(out) != 0) {
        fprintf(stderr, "cpp: error writing dependencies\n");
        return -1;
    }
    return 0;
}

static char *macros_dump_text(void)
{
    struct sbuf d;
    sb_init(&d);
    for (int i = 0; i < nmacros; i++) {
        struct macro *m = &macros[i];
        sb_adds(&d, "#define ");
        sb_adds(&d, m->name);
        if (m->is_func) {
            sb_addc(&d, '(');
            for (int p = 0; p < m->nparam; p++) {
                if (p != 0) sb_addc(&d, ',');
                if (m->is_variadic && p == m->nparam - 1 &&
                    strcmp(m->params[p], "__VA_ARGS__") == 0)
                    sb_adds(&d, "...");
                else
                    sb_adds(&d, m->params[p]);
            }
            sb_addc(&d, ')');
        }
        sb_addc(&d, ' ');
        sb_adds(&d, m->body);
        sb_addc(&d, '\n');
    }
    return d.data;
}

static void process_file(const char *path, int depth, struct sbuf *out,
                         int is_system)
{
    if (getenv("CPP_DEBUG"))
        fprintf(stderr, "cpp: [%d] %s\n", depth, path);
    if (g_opts != NULL && g_opts->dep_enabled)
        dep_add(path, is_system);
    if (depth > MAX_INC_DEPTH) {
        fprintf(stderr, "cpp: #include nesting too deep at %s\n", path);
        exit(1);
    }
    struct guard_entry *ge = guard_cache_find(path);
    if (ge != NULL && find_macro(ge->guard) != NULL) {
        if (ge->prefix_len != 0) sb_addn(out, ge->prefix, ge->prefix_len);
        sb_fill(out, '\n', ge->lines);
        if (ge->suffix_len != 0) {
            sb_addn(out, ge->suffix, ge->suffix_len);
            if (ge->suffix[ge->suffix_len - 1U] != '\n')
                sb_addc(out, '\n');
        }
        return;
    }
    char *raw = read_file_text(path);
    if (raw == NULL) {
        fprintf(stderr, "cpp: cannot open '%s': %s\n", path, strerror(errno));
        exit(1);
    }
    char *src = clean_source(raw);
    free(raw);
    {
        char gbuf[128];
        const char *pre, *suf;
        size_t prelen, suflen, glines = 0;
        if (detect_guard(src, gbuf, sizeof(gbuf), &pre, &prelen, &suf, &suflen, &glines))
            guard_cache_add(path, gbuf, pre, prelen, suf, suflen, glines);
    }

    const char *saved_file = cpp_cur_file;
    int saved_line = cpp_cur_line;
    cpp_cur_file = path;
    cpp_cur_line = 1;

    char *dir;
    const char *slash = strrchr(path, '/');
    if (slash != NULL) {
        size_t dl = (size_t)(slash - path);
        dir = (char *)malloc(dl + 1U);
        if (dir == NULL) { fprintf(stderr, "cpp: out of memory\n"); exit(1); }
        memcpy(dir, path, dl);
        dir[dl] = '\0';
    } else {
        dir = xstrdup_cpp(".");
    }

    int if_active[MAX_IF_DEPTH];
    int if_taken[MAX_IF_DEPTH];
    int if_depth = 0;
    char *pending = NULL;

    char *p = src;
    while (*p != '\0') {
        char *nl = strchr(p, '\n');
        if (nl != NULL) *nl++ = '\0';

        char *s = p;
        while (*s == ' ' || *s == '\t') s++;

        int active = (if_depth == 0) ? 1 : if_active[if_depth - 1];

        if (*s == '#') {
            s++;
            while (*s == ' ' || *s == '\t') s++;
            char dir_kw[32];
            { const char *cs_ = s; read_cpp_ident(&cs_, dir_kw, sizeof(dir_kw)); s = (char *)cs_; }
            while (*s == ' ' || *s == '\t') s++;

            if (strcmp(dir_kw, "ifdef") == 0 || strcmp(dir_kw, "ifndef") == 0) {
                char id[128];
                { const char *cs_ = s; read_cpp_ident(&cs_, id, sizeof(id)); s = (char *)cs_; }
                int cond = (find_macro(id) != NULL);
                if (dir_kw[2] == 'n') cond = !cond;
                if (if_depth >= MAX_IF_DEPTH) { fprintf(stderr, "cpp: conditional nesting too deep (max %d) in %s\n", MAX_IF_DEPTH, path); exit(1); }
                if_active[if_depth] = active && cond;
                if_taken[if_depth]  = cond;
                if_depth++;
            } else if (strcmp(dir_kw, "if") == 0) {
                int cond = active ? eval_if_expr(s) : 0;
                if (if_depth >= MAX_IF_DEPTH) { fprintf(stderr, "cpp: conditional nesting too deep (max %d) in %s\n", MAX_IF_DEPTH, path); exit(1); }
                if_active[if_depth] = active && cond;
                if_taken[if_depth]  = cond;
                if_depth++;
            } else if (strcmp(dir_kw, "elif") == 0) {
                if (if_depth > 0) {
                    int parent = (if_depth == 1) ? 1 : if_active[if_depth - 2];
                    if (!if_taken[if_depth - 1] && parent) {
                        int cond = eval_if_expr(s);
                        if_active[if_depth - 1] = cond;
                        if (cond) if_taken[if_depth - 1] = 1;
                    } else {
                        if_active[if_depth - 1] = 0;
                    }
                }
            } else if (strcmp(dir_kw, "elifdef") == 0 || strcmp(dir_kw, "elifndef") == 0) {
                if (if_depth > 0) {
                    char id[128];
                    { const char *cs_ = s; read_cpp_ident(&cs_, id, sizeof(id)); s = (char *)cs_; }
                    int parent = (if_depth == 1) ? 1 : if_active[if_depth - 2];
                    int cond = (find_macro(id) != NULL);
                    if (dir_kw[4] == 'n') cond = !cond;
                    if (!if_taken[if_depth - 1] && parent && cond) {
                        if_active[if_depth - 1] = 1;
                        if_taken[if_depth - 1] = 1;
                    } else {
                        if_active[if_depth - 1] = 0;
                    }
                }
            } else if (strcmp(dir_kw, "else") == 0) {
                if (if_depth > 0) {
                    int parent = (if_depth == 1) ? 1 : if_active[if_depth - 2];
                    if_active[if_depth - 1] = parent && !if_taken[if_depth - 1];
                    if_taken[if_depth - 1]  = 1;
                }
            } else if (strcmp(dir_kw, "endif") == 0) {
                if (if_depth > 0) if_depth--;
            } else if (!active) {
                /* skip inactive directives */
            } else if (strcmp(dir_kw, "define") == 0) {
                char id[128];
                { const char *cs_ = s; read_cpp_ident(&cs_, id, sizeof(id)); s = (char *)cs_; }
                int is_func = 0, is_var = 0, np = 0;
                char *params[MAX_PARAMS];
                if (*s == '(') {
                    is_func = 1;
                    s++;
                    while (*s == ' ' || *s == '\t') s++;
                    if (*s != ')') {
                        while (*s != '\0' && *s != ')') {
                            while (*s == ' ' || *s == '\t') s++;
                            if (strncmp(s, "...", 3) == 0) {
                                is_var = 1;
                                s += 3;
                                if (np >= MAX_PARAMS) { fprintf(stderr, "cpp: too many macro parameters (max %d)\n", MAX_PARAMS); exit(1); }
                                params[np++] = xstrdup_cpp("__VA_ARGS__");
                            } else {
                                char pid[64];
                                { const char *cs_ = s; read_cpp_ident(&cs_, pid, sizeof(pid)); s = (char *)cs_; }
                                if (strncmp(s, "...", 3) == 0) {
                                    /* GNU named variadic parameter: args... */
                                    is_var = 1;
                                    s += 3;
                                }
                                if (pid[0] != '\0' && np < MAX_PARAMS) params[np++] = xstrdup_cpp(pid);
                            }
                            while (*s == ' ' || *s == '\t') s++;
                            if (*s == ',') s++;
                            else break;
                        }
                    }
                    if (*s == ')') s++;
                }
                while (*s == ' ' || *s == '\t') s++;
                define_macro(id, is_func, is_var, np, params, s);
                for (int k = 0; k < np; k++) free(params[k]);
            } else if (strcmp(dir_kw, "undef") == 0) {
                char id[128];
                { const char *cs_ = s; read_cpp_ident(&cs_, id, sizeof(id)); s = (char *)cs_; }
                undef_macro(id);
            } else if (strcmp(dir_kw, "include") == 0 || strcmp(dir_kw, "include_next") == 0) {
                int is_next = (dir_kw[7] == '_');
                char *inc_s = s;
                if (*inc_s != '"' && *inc_s != '<') {
                    inc_s = expand_text(s);
                }
                char endc = (inc_s[0] == '<') ? '>' : '"';
                if (inc_s[0] == '<' || inc_s[0] == '"') {
                    const char *fn = inc_s + 1;
                    char *endp = strchr((char *)fn, endc);
                    if (endp != NULL) *endp = '\0';
                    char resolved[1024];
                    int res_system = 0;
                    if (strlen(dir) + strlen(fn) + 2U >= sizeof(resolved)) { fprintf(stderr, "cpp: include path too long\n"); exit(1); }
                    int found = 0;
                    int next_start = 0;
                    if (is_next) {
                        /* #include_next continues after the directory
                         * that supplied the current file.  Match against
                         * the include search list (ignoring trailing '/')
                         * so GCC's limits.h -> syslimits.h -> include_next
                         * reaches the system limits.h instead of itself. */
                        size_t dlen = strlen(dir);
                        while (dlen > 1 && dir[dlen - 1] == '/') dlen--;
                        if (g_opts != NULL) {
                            for (int i = 0; i < g_opts->ninc_dirs; i++) {
                                const char *id = g_opts->inc_dirs[i];
                                size_t ilen = strlen(id);
                                while (ilen > 1 && id[ilen - 1] == '/') ilen--;
                                if (ilen == dlen && strncmp(id, dir, dlen) == 0) {
                                    next_start = i + 1;
                                    break;
                                }
                            }
                        }
                    }
                    if (endc == '"' && !is_next) {
                        snprintf(resolved, sizeof(resolved), "%s/%s", dir, fn);
                        if (access(resolved, R_OK) == 0) {
                            found = 1;
                            res_system = is_system;
                        }
                    }
                    if (!found && g_opts != NULL) {
                        for (int i = next_start; i < g_opts->ninc_dirs; i++) {
                            snprintf(resolved, sizeof(resolved), "%s/%s",
                                     g_opts->inc_dirs[i], fn);
                            if (access(resolved, R_OK) == 0) {
                                found = 1;
                                res_system = g_opts->inc_system != NULL ?
                                             g_opts->inc_system[i] : 0;
                                break;
                            }
                        }
                    }
                    if (!found && !is_next && (g_opts == NULL || !g_opts->nostdinc)) {
                        snprintf(resolved, sizeof(resolved), "%s/%s",
                                 cpp_sysinc(), fn);
                        if (access(resolved, R_OK) == 0) {
                            found = 1;
                            res_system = 1;
                        }
                    }
                    if (!found) {
                        if (g_opts != NULL && g_opts->dep_enabled &&
                            g_opts->dep_missing) {
                            /* -MG: assume the header exists and list it. */
                            dep_add(fn, 0);
                        } else {
                            fprintf(stderr, "cpp: cannot find include '%s'\n", fn);
                            exit(1);
                        }
                    } else {
                        process_file(resolved, depth + 1, out, res_system);
                    }
                }
                if (inc_s != s) free(inc_s);
            } else if (strcmp(dir_kw, "error") == 0) {
                fprintf(stderr, "cpp: #error %s\n", s);
                exit(1);
            }
            else if (strcmp(dir_kw, "warning") == 0) {
                fprintf(stderr, "cpp: warning: #warning %s\n", s);
            } else if (strcmp(dir_kw, "pragma") == 0) {
                /* #pragma is accepted and ignored (no pragmas affect
                 * codegen in the Zehnix dialect today). */
            }
            sb_addc(out, '\n');
        } else if (active) {
            /*
             * A function-like macro invocation may span source lines.
             * Keep a pending logical line across outer iterations so that
             * preprocessing directives between continuation lines (used by
             * the kernel inside struct_group(...) invocations) are still
             * processed in order.
             */
            if (pending != NULL) {
                size_t lt = strlen(pending), ln = strlen(p);
                char *both = (char *)malloc(lt + ln + 2U);
                if (both == NULL) {
                    fprintf(stderr, "cpp: out of memory\n");
                    exit(1);
                }
                memcpy(both, pending, lt);
                both[lt] = '\n';
                memcpy(both + lt + 1U, p, ln + 1U);
                free(pending);
                pending = both;
            }
            cpp_unterminated = 0;
            cpp_expand_top = 1;
            char *ex = expand_text(pending != NULL ? pending : p);
            cpp_expand_top = 0;
            if (!cpp_unterminated) {
                strip_pragmas(ex);
                sb_adds(out, ex);
                sb_addc(out, '\n');
                free(ex);
                free(pending);
                pending = NULL;
            } else {
                free(ex);
                if (pending == NULL)
                    pending = xstrdup_cpp(p);
                if (strlen(pending) > (1U << 20)) {
                    sb_adds(out, pending);
                    sb_addc(out, '\n');
                    free(pending);
                    pending = NULL;
                }
            }
        } else {
            sb_addc(out, '\n');
        }

        if (nl == NULL) break;
        p = nl;
        cpp_cur_line += 1;
    }
    if (pending != NULL) {
        cpp_unterminated = 0;
        cpp_expand_top = 1;
        char *ex = expand_text(pending);
        cpp_expand_top = 0;
        if (!cpp_unterminated) {
            strip_pragmas(ex);
            sb_adds(out, ex);
        } else {
            sb_adds(out, pending);
        }
        sb_addc(out, '\n');
        free(ex);
        free(pending);
    }

    cpp_cur_file = saved_file;
    cpp_cur_line = saved_line;
    free(dir);
    free(src);
}

char *cpp_preprocess(const char *path, const struct cpp_opts *opts)
{
    cpp_init_tables();
    dep_free();
    for (int i = 0; i < nmacros; i++) {
        free(macros[i].name);
        free(macros[i].body);
        for (int p = 0; p < macros[i].nparam; p++) free(macros[i].params[p]);
    }
    nmacros = 0;
    macro_hash_ready = 0;
    guard_cache_clear();
    g_opts  = opts;

    char *no_params[MAX_PARAMS];
    char *one_param[MAX_PARAMS];
    cpp_counter = 0;
    define_macro("__ZEHNIX__", 0, 0, 0, no_params, "1");
    define_macro("__STDC__", 0, 0, 0, no_params, "1");
    /* GCC spellings of the C99 __func__ predefined identifier. */
    define_macro("__FUNCTION__", 0, 0, 0, no_params, "__func__");
    define_macro("__PRETTY_FUNCTION__", 0, 0, 0, no_params, "__func__");
    /* GCC/Clang feature predicate builtins: no optional attributes or
     * builtins are advertised, so kernel headers pick their fallbacks. */
    one_param[0] = xstrdup_cpp("x");
    define_macro("__has_attribute", 1, 0, 1, one_param, "0");
    define_macro("__has_builtin", 1, 0, 1, one_param, "0");
    define_macro("__has_feature", 1, 0, 1, one_param, "0");
    define_macro("__has_extension", 1, 0, 1, one_param, "0");
    define_macro("__has_c_attribute", 1, 0, 1, one_param, "0");
    define_macro("__has_warning", 1, 0, 1, one_param, "0");
    free(one_param[0]);
    if (!opt_signed_char) {
        define_macro("__CHAR_UNSIGNED__", 0, 0, 0, no_params, "1");
    }
    if (opt_64) {
        define_macro("__x86_64__", 0, 0, 0, no_params, "1");
        define_macro("__LP64__", 0, 0, 0, no_params, "1");
    } else {
        define_macro("__i386__", 0, 0, 0, no_params, "1");
        define_macro("__ILP32__", 0, 0, 0, no_params, "1");
    }

    if (opts != NULL) {
        for (int i = 0; i < opts->ndefs; i++) {
            const char *d = opts->defs[i];
            const char *eq = strchr(d, '=');
            if (eq != NULL) {
                char nm[128];
                size_t nl = (size_t)(eq - d);
                if (nl >= sizeof(nm)) { fprintf(stderr, "cpp: -D macro name too long\n"); exit(1); }
                memcpy(nm, d, nl);
                nm[nl] = '\0';
                define_macro(nm, 0, 0, 0, no_params, eq + 1);
            } else {
                define_macro(d, 0, 0, 0, no_params, "1");
            }
        }
        for (int i = 0; i < opts->nundefs; i++) {
            undef_macro(opts->undefs[i]);
        }
    }

    struct sbuf out;
    sb_init(&out);
    if (opts != NULL) {
        for (int i = 0; i < opts->npreincludes; i++)
            process_file(opts->preincludes[i], 0, &out, 0);
    }
    process_file(path, 0, &out, 0);
    if (opts != NULL && opts->dep_enabled) {
        int rc = dep_emit(path);
        dep_free();
        if (rc != 0) {
            free(out.data);
            return NULL;
        }
    }
    if (opts != NULL && opts->dump_macros) {
        free(out.data);
        return macros_dump_text();
    }
    return out.data;
}
