#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "cc.h"

struct token tok;
static struct array tokstr;  /* maps token to string */

/* Fast open-addressed token intern table. */
struct tokent {
	const char *str;
	size_t len;
	uint64_t hash;
	int idx;
};
static struct tokent *toktab;
static size_t toktab_cap, toktab_len;

static uint64_t
tokhash(const char *s, size_t n)
{
	uint64_t h = 0x9e3779b97f4a7c15ULL ^ n;
	uint64_t w;

	while (n >= 8) {
		memcpy(&w, s, 8);
		h = (h ^ w) * 0x100000001b3ULL;
		s += 8;
		n -= 8;
	}
	while (n--) {
		h = (h ^ (unsigned char)*s++) * 0x100000001b3ULL;
	}
	return h;
}

static void
tokgrow(void)
{
	size_t oldcap = toktab_cap, newcap = oldcap ? oldcap * 2 : 2048;
	struct tokent *old = toktab, *e;

	toktab = xreallocarray(NULL, newcap, sizeof(*toktab));
	for (size_t i = 0; i < newcap; i++)
		toktab[i].str = NULL;
	toktab_cap = newcap;
	toktab_len = 0;
	if (!old)
		return;
	for (size_t i = 0; i < oldcap; i++) {
		if (!old[i].str)
			continue;
		e = &toktab[old[i].hash & (newcap - 1)];
		while (e->str)
			e = &toktab[(size_t)(e - toktab + 1) & (newcap - 1)];
		*e = old[i];
		toktab_len++;
	}
	free(old);
}

static int
tokinsert(const char *str, size_t len, uint64_t hash, int idx)
{
	struct tokent *e;

	if (toktab_len * 2 >= toktab_cap)
		tokgrow();
	e = &toktab[hash & (toktab_cap - 1)];
	while (e->str) {
		if (e->hash == hash && e->len == len &&
		    memcmp(e->str, str, len) == 0)
			return e->idx;
		e = &toktab[(size_t)(e - toktab + 1) & (toktab_cap - 1)];
	}
	e->str = str;
	e->len = len;
	e->hash = hash;
	e->idx = idx;
	toktab_len++;
	return -1;
}

static bool
c23only(enum tokenkind kind)
{
	switch (kind) {
	case TBOOL:
	case TTRUE:
	case TFALSE:
	case TNULLPTR:
	case TALIGNAS:
	case TALIGNOF:
	case TCONSTEXPR:
	case TSTATIC_ASSERT:
	case TTHREAD_LOCAL:
		return true;
	default:
		return false;
	}
}

void
tokeninit(void)
{
	static const unsigned char strings[] =
#define TOKEN(t, s) s "\0"
#include "tokens.h"
#undef TOKEN
		;
	const unsigned char *s, *e;
	size_t l, kind;

	tokgrow();
	for (s = strings, e = strings + sizeof strings - 1, kind = 0; s != e; s += l + 1, ++kind) {
		l = strlen((char *)s);
		if (l && !(stdc11 && c23only(kind))) {
			tokinsert((const char *)s, l, tokhash((const char *)s, l),
			          (int)kind);
			arrayaddptr(&tokstr, (void *)s);
		} else {
			arrayaddptr(&tokstr, NULL);
		}
	}
}

int
tokenget(const void *str, size_t len)
{
	static char *pos, *end;
	uint64_t h;
	size_t i;
	char *buf;
	struct tokent *e;

	h = tokhash(str, len);
	if (toktab_len * 2 >= toktab_cap)
		tokgrow();
	i = h & (toktab_cap - 1);
	for (;;) {
		e = &toktab[i];
		if (!e->str)
			break;
		if (e->hash == h && e->len == len &&
		    memcmp(e->str, str, len) == 0)
			return e->idx;
		i = (i + 1) & (toktab_cap - 1);
	}
	if (len > 8192)
		fatal("token is too long");
	if (INT_MAX < tokstr.len / sizeof(void *))
		fatal("too many tokens");
	if (!pos || (size_t)(end - pos) < len + 1) {
		buf = xalloc(8192);
		pos = buf;
		end = buf + 8192;
	}
	memcpy(pos, str, len);
	pos[len] = '\0';
	e->str = pos;
	e->len = len;
	e->hash = h;
	e->idx = tokstr.len / sizeof(void *);
	arrayaddptr(&tokstr, pos);
	pos += len + 1;
	toktab_len++;
	return e->idx;
}

char *
tokenstr(enum tokenkind kind)
{
	assert(kind < tokstr.len / sizeof(void *));
	return ((void **)tokstr.val)[kind];
}

void
tokenprint(const struct token *t, FILE *f)
{
	const char *str;

	if (t->space)
		fputc(' ', f);
	switch (t->kind) {
	case TNUMBER:
	case TCHARCONST:
	case TSTRINGLIT:
		str = t->lit;
		break;
	case TNEWLINE:
		str = "\n";
		break;
	case TEOF:
		return;
	default:
		str = tokenstr(t->kind);
	}
	if (!str)
		fatal("cannot print token %d", t->kind);
	fputs(str, f);
}

static void
tokendesc(char *buf, size_t len, enum tokenkind kind, const char *lit)
{
	const char *class;
	bool quote = true;

	assert(kind < tokstr.len / sizeof(void *));
	switch (kind) {
	case TEOF:       class = "EOF";                       break;
	case TNUMBER:    class = "number";     quote = true;  break;
	case TCHARCONST: class = "character";  quote = false; break;
	case TSTRINGLIT: class = "string";     quote = false; break;
	case TNEWLINE:   class = "newline";                   break;
	case TOTHER:     class = NULL;                        break;
	default:
		if (kind >= TIDENT)
			class = "identifier", quote = true;
		else
			class = NULL;
		lit = ((void **)tokstr.val)[kind];
	}
	if (class && lit)
		snprintf(buf, len, quote ? "%s '%s'" : "%s %s", class, lit);
	else if (class)
		snprintf(buf, len, "%s", class);
	else if (kind == TOTHER && !isprint(*(unsigned char *)lit))
		snprintf(buf, len, "<U+%04x>", *(unsigned char *)lit);
	else if (lit)
		snprintf(buf, len, "'%s'", lit);
	else
		snprintf(buf, len, "<unknown>");
}

char *
tokencheck(const struct token *t, enum tokenkind kind, const char *msg)
{
	char want[64], got[64];

	if (kind == TPPIDENT || kind == TIDENT) {
		if (t->kind < kind) {
			strcpy(want, "identifier");
			goto err;
		}
		return tokenstr(t->kind);
	}
	if (t->kind != kind && (kind != TIDENT || t->kind < TIDENT)) {
		tokendesc(want, sizeof(want), kind, NULL);
	err:
		tokendesc(got, sizeof(got), t->kind, t->lit);
		error(&t->loc, "expected %s %s, saw %s", want, msg, got);
	}
	return t->lit;
}

void
diagloc(const struct location *loc)
{
	fprintf(stderr, "%s:%zu:%zu: ", loc->file, loc->line, loc->col);
}

void
error(const struct location *loc, const char *fmt, ...)
{
	va_list ap;

	diagloc(loc);
	fputs("error: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	putc('\n', stderr);
	exit(1);
}
