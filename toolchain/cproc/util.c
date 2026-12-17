#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"

char *argv0;

static void
vwarn(const char *fmt, va_list ap)
{
	fprintf(stderr, "%s: ", argv0);
	vfprintf(stderr, fmt, ap);
	if (fmt[0] && fmt[strlen(fmt) - 1] == ':') {
		fputc(' ', stderr);
		perror(NULL);
	} else {
		fputc('\n', stderr);
	}
}

void
warn(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vwarn(fmt, ap);
	va_end(ap);
}

void
fatal(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vwarn(fmt, ap);
	va_end(ap);
	exit(1);
}

void *
reallocarray(void *buf, size_t n, size_t m)
{
	if (n > 0 && SIZE_MAX / n < m) {
		errno = ENOMEM;
		return NULL;
	}
	return realloc(buf, n * m);
}

void *
xreallocarray(void *buf, size_t n, size_t m)
{
	buf = reallocarray(buf, n, m);
	if (!buf && n && m)
		fatal("reallocarray:");

	return buf;
}

void *
xmalloc(size_t len)
{
	void *buf;

	buf = malloc(len);
	if (!buf && len)
		fatal("malloc:");

	return buf;
}

/* Bump-pointer arena for translator-lifetime objects (AST nodes, types,
 * IR instructions and blocks).  Never freed individually. */
static char *arenapos, *arenaend;

void *
xalloc(size_t len)
{
	void *p;
	size_t n, chunk;

	n = (len + 15) & ~(size_t)15;
	if (n == 0)
		n = 16;
	if (!arenapos || (size_t)(arenaend - arenapos) < n) {
		chunk = n > (1 << 20) ? n : (1 << 20);
		p = malloc(chunk);
		if (!p)
			fatal("malloc:");
		arenapos = p;
		arenaend = p + chunk;
	}
	p = arenapos;
	arenapos += n;
	return p;
}

char *
progname(char *name, char *fallback)
{
	char *slash;

	if (!name)
		return fallback;
	slash = strrchr(name, '/');
	return slash ? slash + 1 : name;
}

void *
arrayadd(struct array *a, size_t n)
{
	void *v;

	if (a->cap - a->len < n) {
		do {
			if (a->cap > SIZE_MAX / 2) {
				errno = ENOMEM;
				fatal("realloc:");
			}
			a->cap = a->cap ? a->cap * 2 : 256;
		} while (a->cap - a->len < n);
		a->val = realloc(a->val, a->cap);
		if (!a->val)
			fatal("realloc:");
	}
	v = (char *)a->val + a->len;
	a->len += n;

	return v;
}

void
arrayaddptr(struct array *a, void *v)
{
	*(void **)arrayadd(a, sizeof(v)) = v;
}

void *
arraysetptr(struct array *a, size_t i, void *v)
{
	void *prev, **p, **e;

	if (i >= a->len / sizeof v) {
		p = arrayadd(a, (i + 1) * sizeof *p - a->len);
		e = arraylast(a, sizeof *p);
		for (; p != e; ++p)
			*p = NULL;
		prev = NULL;
	} else {
		p = (void **)a->val + i;
		prev = *p;
	}
	*p = v;
	return prev;
}

void *
arraygetptr(struct array *a, size_t i)
{
	if (i >= a->len / sizeof(void *))
		return NULL;
	return ((void **)a->val)[i];
}

void
arrayaddbuf(struct array *a, const void *src, size_t n)
{
	memcpy(arrayadd(a, n), src, n);
}

void *
arraylast(struct array *a, size_t n)
{
	if (a->len == 0)
		return NULL;
	assert(n <= a->len);
	return (char *)a->val + a->len - n;
}

void
listinsert(struct list *list, struct list *new)
{
	new->next = list->next;
	new->prev = list;
	list->next->prev = new;
	list->next = new;
}

void
listremove(struct list *list)
{
	list->next->prev = list->prev;
	list->prev->next = list->next;
	list->next = list->prev = NULL;
}

/* Cproc-Linux patch: strtod replacement for the no-libc guest build.
 * Host builds use the C library's correctly-rounded strtod.  The
 * fallback (used only when _USERLAND is defined) parses decimal and hex
 * floats plus inf/nan words, tracking a bounded mantissa and separate
 * decimal/binary exponent so huge exponents, long fractions and hex
 * overflow are handled sensibly.  It is `double`, not `long double`, on
 * purpose: the type appears in a declaration (util.h), so cproc rejects
 * long double at codegen with "long double is not yet supported". */
#ifdef CPROC_NO_FLOAT
/* Target build of the compiler: no floating-point literals, see util.h. */
void
cproc_strtod(const char *s, char **endptr)
{
	(void)endptr;
	fatal("%s: floating-point literals are not supported on Cproc-Linux", s);
}
#elif !defined(_USERLAND)
double
cproc_strtod(const char *s, char **endptr)
{
	return strtod(s, endptr);
}
#else
static int
cproc_isdigit(int c)
{
	return c >= '0' && c <= '9';
}

static int
cproc_hexval(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int
cproc_digitval(int c, int hex)
{
	return hex ? cproc_hexval(c) : cproc_isdigit(c) ? c - '0' : -1;
}

static const char *
cproc_skipsp(const char *s)
{
	while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\v' || *s == '\f' || *s == '\r')
		s++;
	return s;
}

static double
cproc_special(uint64_t bits)
{
	union { uint64_t u; double d; } u;

	u.u = bits;
	return u.d;
}

double
cproc_strtod(const char *s, char **endptr)
{
	const char *p = cproc_skipsp(s);
	int neg = 0, hex = 0, any = 0, frac = 0, ndig = 0;
	long expadj = 0;
	double val = 0;
	char lower[9];
	int i;

	if (*p == '+' || *p == '-') {
		neg = *p == '-';
		p++;
	}
	for (i = 0; i < 8 && p[i]; i++) {
		char c = p[i];

		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		lower[i] = c;
	}
	lower[i] = '\0';
	if (strncmp(lower, "inf", 3) == 0) {
		const char *e = p + 3;

		if (strncmp(lower, "infinity", 8) == 0)
			e = p + 8;
		if (endptr) *endptr = (char *)e;
		return cproc_special((neg ? 0xfff0000000000000ULL : 0x7ff0000000000000ULL));
	}
	if (strncmp(lower, "nan", 3) == 0) {
		const char *e = p + 3;

		if (*e == '(') {
			const char *q = e + 1;

			while (*q && *q != ')')
				q++;
			if (*q == ')')
				e = q + 1;
		}
		if (endptr) *endptr = (char *)e;
		return cproc_special(0x7ff8000000000000ULL |
		                     (neg ? 0x8000000000000000ULL : 0));
	}
	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
		hex = 1;
		p += 2;
	}
	for (;;) {
		int d;

		if (*p == '.' && !frac) {
			if (hex && !any) {
				/* 0x.8 is valid hex float */
			}
			frac = 1;
			p++;
			continue;
		}
		d = cproc_digitval((unsigned char)*p, hex);
		if (d < 0)
			break;
		any = 1;
		if (val == 0 && d == 0 && ndig == 0) {
			if (frac)
				expadj -= hex ? 4 : 1;
		} else if (ndig < 19) {
			val = val * (hex ? 16 : 10) + (double)d;
			ndig++;
			if (frac)
				expadj -= hex ? 4 : 1;
		} else if (!frac) {
			expadj += hex ? 4 : 1;
		}
		p++;
	}
	if (!any) {
		if (endptr) *endptr = (char *)s;
		return 0;
	}
	if (*p == (hex ? 'p' : 'e') || *p == (hex ? 'P' : 'E')) {
		const char *q = p + 1;
		int eneg = 0;
		long e = 0;

		if (*q == '+' || *q == '-') {
			eneg = *q == '-';
			q++;
		}
		if (cproc_isdigit((unsigned char)*q)) {
			while (cproc_isdigit((unsigned char)*q)) {
				if (e < 1000000)
					e = e * 10 + (*q - '0');
				q++;
			}
			expadj += eneg ? -e : e;
			p = q;
		}
	}
	if (expadj > 100000)
		expadj = 100000;
	else if (expadj < -100000)
		expadj = -100000;
	if (val == 0)
		val = 0;
	else if (hex) {
		if (expadj > 5000) {
			val = cproc_special(0x7ff0000000000000ULL);
			expadj = 0;
		} else if (expadj < -5000) {
			val = 0;
			expadj = 0;
		}
		while (expadj > 0) {
			val *= 2.0;
			expadj--;
		}
		while (expadj < 0) {
			val /= 2.0;
			expadj++;
			if (val == 0)
				break;
		}
	} else {
		static const double pow10tab[] = {
			1e1, 1e2, 1e4, 1e8, 1e16, 1e32, 1e64, 1e128, 1e256,
		};
		unsigned long long ae;
		int bit = 0;

		if (expadj > 10000) {
			val = cproc_special(0x7ff0000000000000ULL);
			expadj = 0;
		} else if (expadj < -10000) {
			val = 0;
			expadj = 0;
		}
		ae = expadj < 0 ? (unsigned long long)-expadj : (unsigned long long)expadj;
		while (ae && val != 0) {
			if (bit >= (int)countof(pow10tab)) {
				val = expadj > 0
					? cproc_special(0x7ff0000000000000ULL)
					: 0;
				break;
			}
			if (ae & 1)
				val = expadj < 0 ? val / pow10tab[bit]
				                 : val * pow10tab[bit];
			ae >>= 1;
			bit++;
		}
	}
	if (neg)
		val = -val;
	if (endptr) *endptr = (char *)p;
	return val;
}
#endif /* CPROC_NO_FLOAT */

/* Cproc-Linux patch: the old local __assert_fail fallback lived here.  It is
 * gone because Cproc-Linux now ships a real <assert.h> and libc provides
 * __assert_fail (usr/include/assert.h, usr/lib/libc/assert.c); a second
 * definition here would collide with the library one at link time and
 * disagree with the declared 3-argument signature. */
