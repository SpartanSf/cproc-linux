#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <string.h>
#include "util.h"
#include "cc.h"

enum attrprefix {
	PREFIXNONE = 1,  /* standard attribute */
	PREFIXGNU,
};

static const char *
strip(const char *name, char *buf, size_t buflen)
{
	size_t len;

	len = strlen(name);
	if (len >= 4 && name[0] == '_' && name[1] == '_' && name[len - 2] == '_' && name[len - 1] == '_') {
		if (len - 4 >= buflen)
			return "";
		memcpy(buf, name + 2, len - 4);
		buf[len - 4] = '\0';
		return buf;
	}
	return name;
}

static void
skipargs(void)
{
	int paren;

	if (!consume(TLPAREN))
		return;
	for (paren = 1; paren > 0; next()) {
		switch (tok.kind) {
		case TLPAREN: ++paren; break;
		case TRPAREN: --paren; break;
		}
	}
}

static bool
parseattr(struct scope *s, struct attr *a, enum attrkind allowed, enum attrprefix prefix)
{
	const char *name, *prefixname = "";
	char namebuf[32];
	enum attrkind kind;

	{
		const char *ts = tokenstr(tok.kind);
		if (!ts || !(isalpha((unsigned char)ts[0]) || ts[0] == '_'))
			return false;
	}
	name = strip(tokenstr(tok.kind), namebuf, sizeof namebuf);
	next();
	if (!prefix) {
		if (consume(TCOLONCOLON)) {
			if (strcmp(name, "gnu") == 0)
				prefix = PREFIXGNU;
			name = strip(expect(TIDENT, "after attribute prefix"), namebuf, sizeof namebuf);
		} else {
			prefix = PREFIXNONE;
		}
	}
	kind = 0;
	switch (prefix) {
	case PREFIXNONE:
		if (strcmp(name, "noreturn") == 0 || strcmp(name, "_Noreturn") == 0)
			kind = ATTRNORETURN;
		break;
	case PREFIXGNU:
		prefixname = "GNU ";
		if (strcmp(name, "noreturn") == 0) {
			kind = ATTRNORETURN;
		} else if (strcmp(name, "aligned") == 0) {
			kind = ATTRALIGNED;
			if (consume(TLPAREN)) {
				unsigned long long i;

				i = intconstexpr(s, false);
				if (!i || i & i - 1 || i > INT_MAX)
					error(&tok.loc, "invalid alignment %llu", i);
				if (a)
					a->align = i;
				expect(TRPAREN, "after alignment");
			} else {
				if (a)
					a->align = 16;
			}
		} else if (strcmp(name, "constructor") == 0) {
			kind = ATTRCONSTRUCTOR;
			skipargs();
		} else if (strcmp(name, "destructor") == 0) {
			kind = ATTRDESTRUCTOR;
			skipargs();
		} else if (strcmp(name, "packed") == 0) {
			kind = ATTRPACKED;
		} else if (strcmp(name, "section") == 0) {
			struct stringlit lit;
			kind = ATTRSECTION;
			expect(TLPAREN, "after 'section'");
			tokencheck(&tok, TSTRINGLIT, "for section name");
			stringconcat(&lit, true);
			if (a)
				a->section = lit.data;
			expect(TRPAREN, "after section name");
		} else if (strcmp(name, "weak") == 0 || strcmp(name, "weakref") == 0) {
			kind = ATTRWEAK;
			if (strcmp(name, "weakref") == 0)
				skipargs();
		} else if (strcmp(name, "alias") == 0) {
			struct stringlit lit;
			kind = ATTRALIAS;
			expect(TLPAREN, "after 'alias'");
			tokencheck(&tok, TSTRINGLIT, "for alias target");
			stringconcat(&lit, true);
			if (a)
				a->alias = lit.data;
			expect(TRPAREN, "after alias target");
		} else if (strcmp(name, "used") == 0) {
			kind = ATTRUSED;
		} else if (strcmp(name, "unused") == 0 || strcmp(name, "maybe_unused") == 0) {
			kind = ATTRUNUSED;
		} else if (strcmp(name, "noinline") == 0) {
			kind = ATTRNOINLINE;
		} else if (strcmp(name, "always_inline") == 0) {
			kind = ATTRALWAYSINLINE;
		} else if (strcmp(name, "gnu_inline") == 0) {
			kind = ATTRGNUINLINE;
		} else if (strcmp(name, "visibility") == 0) {
			struct stringlit lit;
			expect(TLPAREN, "after 'visibility'");
			tokencheck(&tok, TSTRINGLIT, "for visibility");
			stringconcat(&lit, true);
			expect(TRPAREN, "after visibility");
			if ((lit.size == 7 && memcmp(lit.data, "hidden", 6) == 0) ||
			    (lit.size == 9 && memcmp(lit.data, "internal", 8) == 0))
				kind = ATTRHIDDEN;
		} else if (strcmp(name, "cold") == 0) {
			kind = ATTRCOLD;
		} else if (strcmp(name, "transparent_union") == 0) {
			kind = ATTRTRANSPARENT;
		} else if (strcmp(name, "cleanup") == 0) {
			char *fn;
			kind = ATTRCLEANUP;
			expect(TLPAREN, "after 'cleanup'");
			fn = expect(TIDENT, "for cleanup function");
			if (a) {
				a->cleanup = xmalloc(strlen(fn) + 1);
				strcpy(a->cleanup, fn);
			}
			expect(TRPAREN, "after cleanup function");
		}
		break;
	}
	if (kind) {
		/* Enforce placement constraints where a caller supplies a
		 * meaningful allowed mask; callers passing 0 accept known
		 * cproc-linux extension attributes in declaration positions. */
		if (allowed && !(kind & allowed))
			error(&tok.loc, "%sattribute '%s' is not supported here",
			      prefixname, name);
		if (a)
			a->kind |= kind;
	} else {
		skipargs();
	}
	return true;
}

static bool
attrspec(struct scope *s, struct attr *a, enum attrkind allowed)
{
	if (tok.kind != TLBRACK || !peek(TLBRACK))
		return false;
	while (parseattr(s, a, allowed, 0) || consume(TCOMMA))
		;
	expect(TRBRACK, "to end attribute specifier");
	expect(TRBRACK, "to end attribute specifier");
	return true;
}

bool
attr(struct scope *s, struct attr *a, enum attrkind allowed)
{
	if (!attrspec(s, a, allowed))
		return false;
	while (attrspec(s, a, allowed))
		;
	return true;
}

static bool
gnuattrspec(struct scope *s, struct attr *a, enum attrkind allowed)
{
	if (!consume(T__ATTRIBUTE__))
		return false;
	while (parseattr(s, a, allowed, PREFIXGNU) || consume(TCOMMA))
		;
	expect(TLPAREN, "after '__attribute__' to begin attribute specifier");
	expect(TLPAREN, "after '__attribute__' to begin attribute specifier");
	while (parseattr(s, a, allowed, PREFIXGNU) || consume(TCOMMA))
		;
	expect(TRPAREN, "to end attribute specifier");
	expect(TRPAREN, "to end attribute specifier");
	return true;
}

bool
gnuattr(struct scope *s, struct attr *a, enum attrkind allowed)
{
	if (!gnuattrspec(s, a, allowed))
		return false;
	while (gnuattrspec(s, a, allowed))
		;
	return true;
}
