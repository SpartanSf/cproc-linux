#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "utf.h"
#include "cc.h"

struct expr *
mkexpr(enum exprkind k, struct type *t, struct expr *b)
{
	struct expr *e;

	e = xalloc(sizeof(*e));
	e->qual = QUALNONE;
	e->type = t;
	e->lvalue = false;
	e->decayed = false;
	e->kind = k;
	e->base = b;
	e->next = NULL;
	e->toeval = NULL;
	e->subfn = NULL;
	e->consthi = 0;
	e->inlparam = false;

	return e;
}

void
delexpr(struct expr *e)
{
	/* Expressions live in the arena until exit. */
	(void)e;
}

static struct expr *
mkconstexpr(struct type *t, unsigned long long n)
{
	struct expr *e;

	e = mkexpr(EXPRCONST, t, NULL);
	e->u.constant.u = n;
	e->consthi = 0;

	return e;
}

/* 128-bit integer constant; lo is the low word, hi the high word. */
static struct expr *
mkconstexpr128(struct type *t, unsigned long long lo, unsigned long long hi)
{
	struct expr *e;

	e = mkexpr(EXPRCONST, t, NULL);
	e->u.constant.u = lo;
	e->consthi = hi;

	return e;
}

static struct expr *mkunaryexpr(enum tokenkind, struct expr *);

/*
 * cproc-linux: track automatic scalar objects that are assigned to or have
 * their address taken.  A local whose initializer is a constant can then be
 * used for asm "i" immediate operands (see qbe.c:asmimm_resolve), as long as
 * it is never mutated.  Aliasing through a pointer is covered by marking the
 * pointer operand as address-taken, which is conservative but safe.
 */
static void
markobj_impl(struct expr *e, bool addr, bool asmdest)
{
	struct decl *d;

	if (!e)
		return;
	switch (e->kind) {
	case EXPRIDENT:
		d = e->u.ident.decl;
		if (d && d->kind == DECLOBJECT && d->u.obj.storage == SDAUTO) {
			if (addr)
				d->u.obj.addrtaken = true;
			else if (asmdest)
				d->u.obj.asmoutmodified = true;
			else
				d->u.obj.modified = true;
		}
		break;
	case EXPRBITFIELD:
	case EXPRCAST:
		markobj_impl(e->base, addr, asmdest);
		break;
	case EXPRUNARY:
		if (e->op == TMUL || e->op == TBAND)
			markobj_impl(e->base, true, asmdest);
		break;
	default:
		break;
	}
}

static void
markobj(struct expr *e, bool addr)
{
	markobj_impl(e, addr, false);
}

void
markobjmodified(struct expr *e)
{
	markobj_impl(e, false, false);
}

void
markasmdest(struct expr *e)
{
	markobj_impl(e, false, true);
}

struct expr *
copyexpr(struct expr *e)
{
	struct expr *n;

	if (!e)
		return NULL;
	n = xalloc(sizeof(*n));
	*n = *e;
	n->base = copyexpr(e->base);
	n->next = copyexpr(e->next);
	n->toeval = copyexpr(e->toeval);
	n->subfn = NULL;
	switch (e->kind) {
	case EXPRCALL:
		n->u.call.args = copyexpr(e->u.call.args);
		break;
	case EXPRBINARY:
		n->u.binary.l = copyexpr(e->u.binary.l);
		n->u.binary.r = copyexpr(e->u.binary.r);
		break;
	case EXPRCOND:
		n->u.cond.t = copyexpr(e->u.cond.t);
		n->u.cond.f = copyexpr(e->u.cond.f);
		break;
	case EXPRASSIGN:
		n->u.assign.l = copyexpr(e->u.assign.l);
		n->u.assign.r = copyexpr(e->u.assign.r);
		break;
	case EXPRBUILTIN:
		n->u.builtin.arg[0] = copyexpr(e->u.builtin.arg[0]);
		n->u.builtin.arg[1] = copyexpr(e->u.builtin.arg[1]);
		n->u.builtin.arg[2] = copyexpr(e->u.builtin.arg[2]);
		break;
	case EXPRCOMPOUND:
		n->u.compound.init = NULL;
		break;
	default:
		break;
	}
	return n;
}

bool
exprcontains_inlparam(struct expr *e)
{
	int i;

	for (; e; e = e->next) {
		if (e->inlparam)
			return true;
		if (exprcontains_inlparam(e->base))
			return true;
		if (exprcontains_inlparam(e->toeval))
			return true;
		switch (e->kind) {
		case EXPRCALL:
			if (exprcontains_inlparam(e->u.call.args))
				return true;
			break;
		case EXPRBINARY:
			if (exprcontains_inlparam(e->u.binary.l) ||
			    exprcontains_inlparam(e->u.binary.r))
				return true;
			break;
		case EXPRCOND:
			if (exprcontains_inlparam(e->u.cond.t) ||
			    exprcontains_inlparam(e->u.cond.f))
				return true;
			break;
		case EXPRASSIGN:
			if (exprcontains_inlparam(e->u.assign.l) ||
			    exprcontains_inlparam(e->u.assign.r))
				return true;
			break;
		case EXPRBUILTIN:
			for (i = 0; i < 3; i++)
				if (exprcontains_inlparam(e->u.builtin.arg[i]))
					return true;
			break;
		default:
			break;
		}
	}
	return false;
}

/* 6.3.2.1 Conversion of arrays and function designators */
static struct expr *
decay(struct expr *e)
{
	struct type *t;
	enum typequal tq;

	/* XXX: combine with decl.c:adjust in some way? */
	t = e->type;
	tq = e->qual;
	switch (t->kind) {
	case TYPEARRAY:
		/*
		XXX: qualifiers should be applied to the element
		type of array types, not the array type itself

		assert(tq == QUALNONE);
		*/
		e = mkunaryexpr(TBAND, e);
		e->type = mkpointertype(t->base, t->qual | tq);
		e->decayed = true;
		break;
	case TYPEFUNC:
		e = mkunaryexpr(TBAND, e);
		e->decayed = true;
		break;
	}

	return e;
}

static struct expr *
mkunaryexpr(enum tokenkind op, struct expr *base)
{
	struct expr *expr;
	struct type *type;

	switch (op) {
	case TBAND:
		if (base->decayed) {
			expr = base;
			base = base->base;
			(void)expr;
		}
		/*
		Allow struct and union types even if they are not lvalues,
		since we take their address when compiling member access.
		*/
		if (!base->lvalue && base->type->kind != TYPEFUNC && base->type->kind != TYPESTRUCT && base->type->kind != TYPEUNION)
			error(&tok.loc, "'&' operand is not an lvalue or function designator");
		if (base->kind == EXPRBITFIELD)
			error(&tok.loc, "cannot take address of bit-field");
		/* &*p yields p itself; it does not take the address of p. */
		if (!(base->kind == EXPRUNARY && base->op == TMUL))
			markobj(base, true);
		expr = mkexpr(EXPRUNARY, mkpointertype(base->type, base->qual), base);
		expr->op = op;
		return expr;
	case TMUL:
		if (base->type->kind != TYPEPOINTER)
			error(&tok.loc, "cannot dereference non-pointer");
		if (base->kind == EXPRUNARY && base->op == TBAND && base->base->kind != EXPRSTRING) {
			type = base->type->base;
			expr = base->base;
			expr->type = type;
		} else {
			expr = mkexpr(EXPRUNARY, base->type->base, base);
			expr->qual = base->type->qual;
			expr->lvalue = true;
			expr->op = op;
		}
		return decay(expr);
	}
	/* other unary operators get compiled as equivalent binary ones */
	fatal("internal error: unknown unary operator %d", op);
	return NULL;
}

static unsigned
bitfieldwidth(struct expr *e)
{
	if (e->kind != EXPRBITFIELD)
		return -1;
	return e->type->size * 8 - e->u.bitfield.bits.before - e->u.bitfield.bits.after;
}

static struct expr *
exprconvert(struct expr *e, struct type *t)
{
	if (typecompatible(e->type, t))
		return e;
	return mkexpr(EXPRCAST, t, e);
}

static bool
nullpointer(struct expr *e)
{
	/* A cast of a constant is an integer constant expression, so fold it
	 * before deciding; (int)0 and (__int128)0 are null pointer constants. */
	if (e->kind == EXPRCAST)
		e = eval(e);
	if (e->kind != EXPRCONST)
		return false;
	if (e->type->kind == TYPENULLPTR)
		return true;
	if (!(e->type->prop & PROPINT) && e->type->kind != TYPEINT128 &&
	    (e->type->kind != TYPEPOINTER || e->type->base != &typevoid))
		return false;
	if (e->type->kind == TYPEINT128)
		return (e->u.constant.u | e->consthi) == 0;
	return e->u.constant.u == 0;
}

static bool
ptrbasecompat(struct type *a, struct type *b)
{
	if (typecompatible(a, b))
		return true;
	/* -Wno-pointer-sign: kernel relies on char* <-> unsigned char* etc. */
	if ((a->prop & PROPINT) && (b->prop & PROPINT) && a->size == b->size)
		return true;
	return false;
}

struct expr *
exprassign(struct expr *e, struct type *t)
{
	struct type *et;

	et = e->type;
	if (t->kind == TYPEINT128) {
		if (!(et->prop & PROPARITH))
			error(&tok.loc, "assignment to __int128 must be from arithmetic type");
		return exprconvert(e, t);
	}
	switch (t->kind) {
	case TYPEBOOL:
		if (!(et->prop & PROPARITH) && et->kind != TYPEPOINTER && et->kind != TYPENULLPTR)
			error(&tok.loc, "assignment to bool must be from arithmetic, pointer, or nullptr_t type");
		break;
	case TYPEPOINTER:
		if (nullpointer(e))
			break;
		if (et->kind != TYPEPOINTER)
			error(&tok.loc, "assignment to pointer must be from pointer or null pointer constant");
		if (t->base != &typevoid && et->base != &typevoid && !ptrbasecompat(t->base, et->base))
			error(&tok.loc, "base types of pointer assignment must be compatible or void");
		if ((et->qual & t->qual) != et->qual)
			error(&tok.loc, "assignment to pointer discards qualifiers");
		break;
	case TYPENULLPTR:
		if (!nullpointer(e))
			error(&tok.loc, "assignment to nullptr_t must be from null pointer constant or expression with type nullptr_t");
		break;
	case TYPESTRUCT:
	case TYPEUNION:
		if (!typecompatible(t, et)) {
			if (t->kind == TYPEUNION && (t->prop & PROPTRANSPARENT)) {
				struct member *m;
				bool ok = false;
				for (m = t->u.structunion.members; m; m = m->next) {
					if (typecompatible(et, m->type) ||
					    (nullpointer(e) && m->type->kind == TYPEPOINTER)) {
						ok = true;
						break;
					}
				}
				if (ok)
					break;
			}
			error(&tok.loc, "assignment to %s type must be from compatible type", t->kind == TYPEUNION ? "union" : "struct");
		}
		break;
	default:
		assert(t->prop & PROPARITH);
		if (!(et->prop & PROPARITH))
			error(&tok.loc, "assignment to arithmetic type must be from arithmetic type");
		break;
	}
	return exprconvert(e, t);
}

struct expr *
exprpromote(struct expr *e)
{
	struct type *t;

	t = typepromote(e->type, bitfieldwidth(e));
	return exprconvert(e, t);
}

static struct type *
commonreal(struct expr **e1, struct expr **e2)
{
	struct type *t;

	t = typecommonreal((*e1)->type, bitfieldwidth(*e1), (*e2)->type, bitfieldwidth(*e2));
	*e1 = exprconvert(*e1, t);
	*e2 = exprconvert(*e2, t);

	return t;
}

static struct expr *
mksizeofexpr(struct type *t) {
	struct expr *e;

	if (t->kind == TYPEARRAY && t->size == 0) {
		e = mkexpr(EXPRSIZEOF, &typeulong, NULL);
		e->u.szof.type = t;
	} else {
		e = mkconstexpr(&typeulong, t->size);
	}

	return e;
}

static struct expr *
mkbinaryexpr(struct location *loc, enum tokenkind op, struct expr *l, struct expr *r)
{
	struct expr *e;
	struct type *t = NULL;
	enum typeprop lp, rp;

	lp = l->type->prop;
	rp = r->type->prop;
	switch (op) {
	case TLOR:
	case TLAND:
		if (!(lp & PROPSCALAR))
			error(loc, "left operand of '%s' operator must be scalar", tokenstr(op));
		if (!(rp & PROPSCALAR))
			error(loc, "right operand of '%s' operator must be scalar", tokenstr(op));
		t = &typeint;
		break;
	case TEQL:
	case TNEQ:
		t = &typeint;
		if (lp & PROPARITH && rp & PROPARITH) {
			commonreal(&l, &r);
			break;
		}
		if (l->type->kind != TYPEPOINTER)
			e = l, l = r, r = e;
		if (l->type->kind != TYPEPOINTER)
			error(loc, "invalid operands to '%s' operator", tokenstr(op));
		if (nullpointer(eval(r))) {
			r = exprconvert(r, l->type);
			break;
		}
		if (nullpointer(eval(l))) {
			l = exprconvert(l, r->type);
			break;
		}
		if (r->type->kind != TYPEPOINTER)
			error(loc, "invalid operands to '%s' operator", tokenstr(op));
		if (l->type->base->kind == TYPEVOID)
			e = l, l = r, r = e;
		if (r->type->base->kind == TYPEVOID) {
			if (l->type->base->kind != TYPEFUNC)
				r = exprconvert(r, l->type);
		} else if (!ptrbasecompat(l->type->base, r->type->base)) {
			error(loc, "pointer operands to '%s' operator are to incompatible types", tokenstr(op));
		}
		break;
	case TLESS:
	case TGREATER:
	case TLEQ:
	case TGEQ:
		t = &typeint;
		if (lp & PROPREAL && rp & PROPREAL) {
			commonreal(&l, &r);
		} else if (l->type->kind == TYPEPOINTER && r->type->kind == TYPEPOINTER) {
			if (!ptrbasecompat(l->type->base, r->type->base) && l->type->base->kind != TYPEVOID && r->type->base->kind != TYPEVOID)
				error(loc, "pointer operands to '%s' operator must be to compatible object types", tokenstr(op));
		} else {
			error(loc, "invalid operands to '%s' operator", tokenstr(op));
		}
		break;
	case TBOR:
	case TXOR:
	case TBAND:
		t = commonreal(&l, &r);
		break;
	case TADD:
		if (lp & PROPARITH && rp & PROPARITH) {
			t = commonreal(&l, &r);
			break;
		}
		if (r->type->kind == TYPEPOINTER)
			e = l, l = r, r = e, rp = lp;
		if (l->type->kind != TYPEPOINTER || !(rp & (PROPINT|PROPINT128)))
			error(loc, "invalid operands to '+' operator");
		t = l->type;
		if (t->base->incomplete && t->base->kind != TYPEVOID && t->base->kind != TYPEFUNC)
			error(loc, "pointer operand to '+' must be to complete object type");
		/* cproc-linux: GNU void/function pointer arithmetic step is 1 */
		r = mkbinaryexpr(loc, TMUL, exprconvert(r, &typeulong),
			(t->base->kind == TYPEVOID || t->base->kind == TYPEFUNC) ? mkconstexpr(&typeulong, 1) : mksizeofexpr(t->base));
		break;
	case TSUB:
		if (lp & PROPARITH && rp & PROPARITH) {
			t = commonreal(&l, &r);
			break;
		}
		if (l->type->kind != TYPEPOINTER || !(rp & (PROPINT|PROPINT128)) && r->type->kind != TYPEPOINTER)
			error(loc, "invalid operands to '-' operator");
		if (l->type->base->incomplete && l->type->base->kind != TYPEVOID && l->type->base->kind != TYPEFUNC)
			error(loc, "pointer operand to '-' must be to complete object type");
		if (rp & (PROPINT|PROPINT128)) {
			t = l->type;
			r = mkbinaryexpr(loc, TMUL, exprconvert(r, &typeulong),
				(t->base->kind == TYPEVOID || t->base->kind == TYPEFUNC) ? mkconstexpr(&typeulong, 1) : mksizeofexpr(t->base));
		} else {
			if (!typecompatible(l->type->base, r->type->base))
				error(&tok.loc, "pointer operands to '-' are to incompatible types");
			op = TDIV;
			t = &typelong;
			e = mkbinaryexpr(loc, TSUB, exprconvert(l, &typelong), exprconvert(r, &typelong));
			r = (l->type->base->kind == TYPEVOID || l->type->base->kind == TYPEFUNC) ? mkconstexpr(&typeulong, 1) : mksizeofexpr(l->type->base);
			l = e;
		}
		break;
	case TMOD:
		if (lp & PROPINT128 || rp & PROPINT128)
			error(loc, "128-bit modulo is not supported");
		if (!(lp & PROPINT) || !(rp & PROPINT))
			error(loc, "operands to '%%' operator must be integer");
		t = commonreal(&l, &r);
		break;
	case TMUL:
	case TDIV:
		if (op == TDIV && (lp & PROPINT128 || rp & PROPINT128))
			error(loc, "128-bit division is not supported");
		if (!(lp & PROPARITH) || !(rp & PROPARITH))
			error(loc, "operands to '%s' operator must be arithmetic", tokenstr(op));
		t = commonreal(&l, &r);
		break;
	case TSHL:
	case TSHR:
		if (!(lp & (PROPINT|PROPINT128)) || !(rp & (PROPINT|PROPINT128)))
			error(loc, "operands to '%s' operator must be integer", tokenstr(op));
		/* Only the low word of a 128-bit count matters for counts that
		 * are not undefined behaviour, and the backend shift takes a
		 * 64-bit count. */
		if (rp & PROPINT128)
			r = exprconvert(r, &typeulong);
		l = exprpromote(l);
		r = exprpromote(r);
		t = l->type;
		break;
	default:
		fatal("internal error: unknown binary operator %d", op);
	}
	e = mkexpr(EXPRBINARY, t, NULL);
	e->op = op;
	e->u.binary.l = l;
	e->u.binary.r = r;

	return e;
}

static struct type *
inttype(unsigned long long val, bool decimal, char *suffix)
{
	enum {
		U = 1,
		L = 2,
		LL = 4,
		WB = 8,
	};
	static struct type *const types[] = {
		&typeint,
		&typeuint,   /* u */
		&typelong,   /* l */
		&typeulong,  /* ul */
		&typellong,  /* ll */
		&typeullong, /* ull */
	};
	int flags, i, step;
	bool sign;
	char *s;
	struct type *t;

	/* parse suffix */
	flags = 0;
	for (s = suffix; *s; ++s) {
		int new;

		switch (*s) {
		case 'u':
		case 'U': new = U; break;
		case 'l':
		case 'L': new = s[1] == s[0] ? (++s, LL) : L; break;
		case 'w': if (s[1] != 'b') goto invalid; ++s, new = WB; break;
		case 'W': if (s[1] != 'B') goto invalid; ++s, new = WB; break;
		default:
		invalid: error(&tok.loc, "invalid integer constant suffix '%s'", suffix);
		}
		if (flags & new || flags & ~U && new & ~U)
			goto invalid;
		flags |= new;
	}

	/* find integer type */
	sign = !(flags & U);
	if (flags & WB) {
		for (i = 1;; ++i) {
			if (i > 64 - sign)
				goto notype;
			if (val <= 0xffffffffffffffff >> 64 - i)
				break;
		}
		return mkbitinttype(i + sign, sign);
	}
	assert(flags < countof(types));
	step = !sign || decimal ? 2 : 1;
	for (i = flags; i < countof(types); i += step) {
		t = types[i];
		if (typehasint(t, val, false))
			return t;
	}
notype:
	error(&tok.loc, "no suitable type for constant '%s'", tok.lit);
}

static int
octval(int c)
{
	if ('0' <= c && c <= '7')
		return c - '0';
	return -1;
}

static int
hexval(int c)
{
	if ('0' <= c && c <= '9')
		return c - '0';
	if ('a' <= c && c <= 'f')
		return c - 'a' + 10;
	if ('A' <= c && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static size_t
decodechar(const char *src, uint_least32_t *chr, bool *hexoct, const char *desc, struct location *loc)
{
	uint_least32_t c;
	size_t n;
	int i, v;
	const unsigned char *s = (const unsigned char *)src;

	*hexoct = false;
	if (*s == '\\') {
		++s;
		switch (*s) {
		case '\'':
		case '"':
		case '?':
		case '\\': c = *s;   ++s; break;
		case 'a':  c = '\a'; ++s; break;
		case 'b':  c = '\b'; ++s; break;
		case 'f':  c = '\f'; ++s; break;
		case 'n':  c = '\n'; ++s; break;
		case 'r':  c = '\r'; ++s; break;
		case 't':  c = '\t'; ++s; break;
		case 'v':  c = '\v'; ++s; break;
		case 'e':
		case 'E':  c = 0x1b; ++s; break;
		case 'x':
			++s;
			c = 0;
			v = hexval(*s);
			assert(v >= 0);
			do {
				if (c > 0xffffffff / 16)
					error(&tok.loc, "character constant escape is out of range");
				c = c * 16 + v;
				v = hexval(*++s);
			} while (v >= 0);
			*hexoct = true;
			break;
		default:
			c = 0;
			v = octval(*s);
			assert(v >= 0);
			i = 0;
			do {
				if (c > 0xffffffff / 8)
					error(&tok.loc, "character constant escape is out of range");
				c = c * 8 + v;
				v = octval(*++s);
			} while (v >= 0 && ++i < 3);
			*hexoct = true;
		}
	} else {
		n = utf8dec(&c, s, 4);
		if (n == (size_t)-1)
			error(loc, "%s contains invalid UTF-8", desc);
		s += n;
	}
	*chr = c;
	return s - (const unsigned char *)src;
}

static size_t
encodechar8(void *dst, uint_least32_t chr, bool hexoct)
{
	if (!hexoct)
		return utf8enc(dst, chr);
	*(unsigned char *)dst = chr;
	return 1;
}

static size_t
encodechar16(void *dst, uint_least32_t chr, bool hexoct)
{
	if (!hexoct)
		return utf16enc(dst, chr) * sizeof(uint_least16_t);
	*(uint_least16_t *)dst = chr;
	return sizeof(uint_least16_t);
}

static size_t
encodechar32(void *dst, uint_least32_t chr, bool hexoct)
{
	*(uint_least32_t *)dst = chr;
	return sizeof(uint_least32_t);
}

struct type *
stringconcat(struct stringlit *str, bool forceutf8)
{
	static struct array parts;
	struct {
		struct location loc;
		char *str;
	} *p;
	int kind, newkind;
	struct type *t;
	size_t (*encodechar)(void *, uint_least32_t, bool);
	char *src;
	unsigned char *buf, *dst;
	uint_least32_t chr;
	bool hexoct;
	size_t len, width;

	assert(tok.kind == TSTRINGLIT);
	parts.len = 0;
	len = 0;
	kind = 0;
	do {
		src = tok.lit;
		switch (*src) {
		case 'u': if (src[1] == '8') ++src; /* fallthrough */
		case 'L':
		case 'U': newkind = *src, ++src; break;
		case '"': newkind = 0; break;
		default: assert(0);
		}
		if (kind != newkind && kind && newkind)
			error(&tok.loc, "adjacent string literals have differing prefixes");
		if (newkind)
			kind = newkind;
		p = arrayadd(&parts, sizeof(*p));
		p->loc = tok.loc;
		p->str = src + 1;
		len += strlen(src) - 2;
		next();
	} while (tok.kind == TSTRINGLIT);
	if (forceutf8)
		kind = '8';
	++len;  /* null byte */
	switch (kind) {
	case 0: t = &typechar; break;
	case '8': t = &typeuchar; break;
	case 'u': t = &typeushort; break;
	case 'U': t = &typeuint; break;
	case 'L': t = cproc_typewchar; break;
	default: assert(0);
	}
	switch (t->size) {
	case 1:
		width = 1;
		encodechar = encodechar8;
		break;
	case 2:
		width = sizeof(uint_least16_t);
		encodechar = encodechar16;
		break;
	case 4:
		width = sizeof(uint_least32_t);
		encodechar = encodechar32;
		break;
	default:
		assert(0);
	}
	buf = xreallocarray(NULL, len, width);
	str->data = buf;
	dst = buf;
	arrayforeach(&parts, p) {
		src = p->str;
		while (*src != '"') {
			src += decodechar(src, &chr, &hexoct, "string literal", &p->loc);
			dst += encodechar(dst, chr, hexoct);
		}
	}
	dst += encodechar(dst, 0, false);
	str->size = (dst - buf) / width;
	return t;
}

static struct expr *
generic(struct scope *s)
{
	struct expr *e, *match = NULL, *def = NULL;
	struct type *t, *want;
	enum typequal qual;

	next();
	expect(TLPAREN, "after '_Generic'");
	e = assignexpr(s);
	expect(TCOMMA, "after generic selector expression");
	want = e->type;
	delexpr(e);
	do {
		if (consume(TDEFAULT)) {
			if (def)
				error(&tok.loc, "multiple default expressions in generic association list");
			expect(TCOLON, "after 'default'");
			def = assignexpr(s);
		} else {
			qual = QUALNONE;
			t = typename(s, &qual, NULL);
			if (!t)
				error(&tok.loc, "expected typename for generic association");
			if (t->kind == TYPEFUNC)
				error(&tok.loc, "generic association must have object type");
			if (t->incomplete)
				error(&tok.loc, "generic association must have complete type");
			if (t->prop & PROPVM)
				error(&tok.loc, "generic association has variably modified type");
			expect(TCOLON, "after type name");
			e = assignexpr(s);
			if (typecompatible(t, want) && qual == QUALNONE) {
				if (match)
					error(&tok.loc, "generic selector matches multiple associations");
				match = e;
			} else {
				delexpr(e);
			}
		}
	} while (consume(TCOMMA));
	expect(TRPAREN, "after generic assocation list");
	if (!match) {
		if (!def)
			error(&tok.loc, "generic selector matches no associations and no default was specified");
		match = def;
	} else if (def) {
		delexpr(def);
	}
	return match;
}

/* 6.5 Expressions */
static struct expr *
primaryexpr(struct scope *s)
{
	struct expr *e;
	struct decl *d;
	struct type *t;
	char *src, *end;
	uint_least32_t chr;
	unsigned long long val;
	bool hexoct, ordinary;
	int base;

	switch (tok.kind) {
	case TSTRINGLIT:
		e = mkexpr(EXPRSTRING, NULL, NULL);
		t = stringconcat(&e->u.string, false);
		e->type = mkarraytype(t, QUALNONE, e->u.string.size);
		e->lvalue = true;
		e = decay(e);
		break;
	case TCHARCONST:
		src = tok.lit;
		ordinary = false;
		switch (*src) {
		case 'L': ++src; t = cproc_typewchar; break;
		case 'u': ++src; t = *src == '8' ? ++src, &typeuchar : &typeushort; break;
		case 'U': ++src; t = &typeuint; break;
		default: t = &typeuchar, ordinary = true;
		}
		assert(*src == '\'');
		++src;
		src += decodechar(src, &chr, &hexoct, "character constant", &tok.loc);
		if (hexoct && !typehasint(t, chr, false))
			error(&tok.loc, "character constant escape is out of range");
		val = chr;
		if (ordinary) {
			if (typechar.u.arith.issigned)
				val = (val ^ 0x80) - 0x80;
			t = &typeint;
		}
		e = mkconstexpr(t, val);
		if (*src != '\'')
			error(&tok.loc, "character constant contains more than one character: %c", *src);
		next();
		break;
	case TNUMBER:
		e = mkexpr(EXPRCONST, NULL, NULL);
		if (tok.lit[0] == '0') {
			switch (tok.lit[1]) {
			case 'x': case 'X': base = 16; break;
			case 'b': case 'B': base = 2; break;
			default: base = 8; break;
			}
		} else {
			base = 10;
		}
		if (strpbrk(tok.lit, base == 16 ? ".pP" : ".eE")) {
			/* floating constant */
#ifdef CPROC_NO_FLOAT
			cproc_strtod(tok.lit, &end);	/* Cproc-Linux: fatal by design */
			end = tok.lit + strlen(tok.lit);
#else
			e->u.constant.f = cproc_strtod(tok.lit, &end);	/* Cproc-Linux patch: no libc strtod */
#endif
			if (end == tok.lit)
				error(&tok.loc, "invalid floating constant '%s'", tok.lit);
			if (!end[0])
				e->type = &typedouble;
			else if ((end[0] == 'f' || end[0] == 'F') && !end[1])
				e->type = &typefloat;
			else if ((end[0] == 'l' || end[0] == 'L') && !end[1])
				e->type = &typeldouble;
			else
				error(&tok.loc, "invalid floating constant suffix '%s'", end);
		} else {
			src = tok.lit;
			if (base == 2)
				src += 2;
			/* integer constant */
			e->u.constant.u = strtoull(src, &end, base);
			if (end == src)
				error(&tok.loc, "invalid integer constant '%s'", tok.lit);
			e->type = inttype(e->u.constant.u, base == 10, end);
		}
		next();
		break;
	case TTRUE:
	case TFALSE:
		/* cproc-linux: if an enumerator declared true/false (Linux
		 * stddef.h in gnu11 mode), resolve it as that identifier. */
		d = scopegetdecl(s, tokenstr(tok.kind), 1);
		if (d) {
			e = mkexpr(EXPRIDENT, d->type, NULL);
			e->qual = d->qual;
			e->lvalue = d->kind == DECLOBJECT;
			e->u.ident.decl = d;
			if (d->kind != DECLBUILTIN)
				e = decay(e);
			next();
			break;
		}
		e = mkexpr(EXPRCONST, &typebool, NULL);
		e->u.constant.u = tok.kind == TTRUE;
		next();
		break;
	case TNULLPTR:
		e = mkexpr(EXPRCONST, &typenullptr, NULL);
		e->u.constant.u = 0;
		next();
		break;
	case TLPAREN:
		next();
		if (tok.kind == TLBRACE) {
			e = stmtexpr(s);
			expect(TRPAREN, "after statement expression");
			break;
		}
		e = expr(s);
		expect(TRPAREN, "after expression");
		break;
	case T_GENERIC:
		e = generic(s);
		break;
	default:
		if (tok.kind >= TIDENT) {
			d = scopegetdecl(s, tokenstr(tok.kind), 1);
			if (!d)
				error(&tok.loc, "undeclared identifier: %s", tokenstr(tok.kind));
			if (d->kind == DECLOBJECT && d->u.obj.inlsubst) {
				e = copyexpr(d->u.obj.inlsubst);
				e->inlparam = true;
				next();
				break;
			}
			e = mkexpr(EXPRIDENT, d->type, NULL);
			e->qual = d->qual;
			e->lvalue = d->kind == DECLOBJECT;
			e->u.ident.decl = d;
			if (d->kind != DECLBUILTIN)
				e = decay(e);
			next();
			break;
		}
		error(&tok.loc, "expected primary expression");
	}

	return e;
}

/* TODO: merge with init.c:designator() */
static void
designator(struct scope *s, struct type *t, unsigned long long *offset)
{
	char *name;
	struct member *m;
	unsigned long long i;

	for (;;) {
		switch (tok.kind) {
		case TLBRACK:
			if (t->kind != TYPEARRAY)
				error(&tok.loc, "index designator is only valid for array types");
			next();
			i = intconstexpr(s, false);
			expect(TRBRACK, "for index designator");
			t = t->base;
			*offset += i * t->size;
			break;
		case TPERIOD:
			if (t->kind != TYPESTRUCT && t->kind != TYPEUNION)
				error(&tok.loc, "member designator only valid for struct/union types");
			next();
			name = expect(TIDENT, "for member designator");
			m = typemember(t, name, offset);
			if (!m)
				error(&tok.loc, "%s has no member named '%s'", t->kind == TYPEUNION ? "union" : "struct", name);
			t = m->type;
			break;
		default:
			return;
		}
	}
}

static struct expr *
mkbuiltin_call(struct scope *s, enum builtinkind kind, int nargs, struct type *rt)
{
	struct expr *e;
	int i;

	e = mkexpr(EXPRBUILTIN, rt, NULL);
	e->u.builtin.kind = kind;
	for (i = 0; i < nargs; i++) {
		if (i)
			expect(TCOMMA, "between builtin arguments");
		e->u.builtin.arg[i] = assignexpr(s);
	}
	return e;
}

static struct expr *
builtinfunc(struct scope *s, enum builtinkind kind)
{
	struct expr *e, *toeval;
	struct type *t;
	struct member *m;
	char *name;
	unsigned long long offset;

	switch (kind) {
	case BUILTINADDOVERFLOW:
	case BUILTINSUBOF:
	case BUILTINMULOF: {
		struct expr *a, *b, *d;

		a = assignexpr(s);
		expect(TCOMMA, "after first overflow operand");
		b = assignexpr(s);
		expect(TCOMMA, "after second overflow operand");
		d = assignexpr(s);
		if (d->type->kind != TYPEPOINTER || !(d->type->base->prop & PROPINT))
			error(&tok.loc, "overflow builtin result argument must be pointer to integer type");
		e = mkexpr(EXPRBUILTIN, &typebool, NULL);
		e->u.builtin.kind = kind;
		e->u.builtin.arg[0] = a;
		e->u.builtin.arg[1] = b;
		e->u.builtin.arg[2] = d;
		break;
	}
	case BUILTINCHOOSEEXPR: {
		struct expr *c, *a, *b, *ev;

		c = assignexpr(s);
		expect(TCOMMA, "after __builtin_choose_expr condition");
		a = assignexpr(s);
		expect(TCOMMA, "after __builtin_choose_expr first expression");
		b = assignexpr(s);
		ev = eval(c);
		if (ev->kind != EXPRCONST || !(ev->type->prop & (PROPINT|PROPINT128)))
			error(&tok.loc, "__builtin_choose_expr condition must be constant integer expression");
		if (ev->type->kind == TYPEINT128
		    ? (ev->u.constant.u | ev->consthi) != 0
		    : ev->u.constant.u != 0) {
			delexpr(b);
			e = a;
		} else {
			delexpr(a);
			e = b;
		}
		break;
	}
	case BUILTINCLZ:
	case BUILTINCLZL:
	case BUILTINCLZLL:
	case BUILTINCTZ:
	case BUILTINCTZL:
	case BUILTINCTZLL:
	case BUILTINFFS:
	case BUILTINFFSL:
	case BUILTINFFSLL:
	case BUILTINPOPCOUNT:
	case BUILTINPOPCOUNTL:
	case BUILTINPOPCOUNTLL:
	case BUILTINBSWAP16:
	case BUILTINBSWAP32:
	case BUILTINBSWAP64: {
		struct expr *a;
		struct type *rt;
		a = assignexpr(s);
		rt = &typeint;
		if (kind == BUILTINBSWAP16) rt = &typeushort;
		else if (kind == BUILTINBSWAP32) rt = &typeuint;
		else if (kind == BUILTINBSWAP64) rt = &typeullong;
		e = mkexpr(EXPRBUILTIN, rt, NULL);
		e->u.builtin.kind = kind;
		e->u.builtin.arg[0] = a;
		break;
	}
	case BUILTINOBJECTSIZE:
		delexpr(assignexpr(s));
		expect(TCOMMA, "after object size pointer");
		delexpr(assignexpr(s));
		e = mkconstexpr(&typeulong, -1ull);
		break;
	case BUILTINPREFETCH: {
		struct expr *args[3] = {NULL, NULL, NULL};
		int n = 0;

		args[n++] = assignexpr(s);
		while (consume(TCOMMA)) {
			if (n >= 3)
				error(&tok.loc, "too many arguments to __builtin_prefetch");
			args[n++] = assignexpr(s);
		}
		e = mkexpr(EXPRBUILTIN, &typevoid, NULL);
		e->u.builtin.kind = BUILTINPREFETCH;
		for (int i = 0; i < n; i++)
			e->u.builtin.arg[i] = args[i];
		break;
	}
	case BUILTINTRAP:
		e = mkexpr(EXPRBUILTIN, &typevoid, NULL);
		e->u.builtin.kind = BUILTINTRAP;
		break;
	case BUILTINRETADDR: {
		unsigned long long depth;

		e = eval(assignexpr(s));
		if (e->kind != EXPRCONST || !(e->type->prop & PROPINT) ||
		    (e->type->u.arith.issigned && (long long)e->u.constant.u < 0) ||
		    e->u.constant.u > 2147483647ull)
			error(&tok.loc, "__builtin_return_address argument must be a non-negative integer constant");
		depth = e->u.constant.u;
		e = mkexpr(EXPRBUILTIN, mkpointertype(&typevoid, QUALNONE),
			mkconstexpr(&typeint, depth));
		e->u.builtin.kind = BUILTINRETADDR;
		break;
	}
	case BUILTINEXTRACTRETADDR:
		e = assignexpr(s);
		break;
	case BUILTINMEMCMP:
		e = mkbuiltin_call(s, kind, 3, &typeint);
		break;
	case BUILTINMEMCPY:
	case BUILTINMEMMOVE:
	case BUILTINMEMSET:
	case BUILTINMEMCHR:
	case BUILTINSTRCPY:
	case BUILTINSTRNCPY:
	case BUILTINSTRCAT:
	case BUILTINSTRNCAT:
		e = mkbuiltin_call(s, kind,
			(kind == BUILTINSTRCPY || kind == BUILTINSTRCAT) ? 2 : 3,
			mkpointertype(&typevoid, QUALNONE));
		break;
	case BUILTINSTRCMP:
		e = mkbuiltin_call(s, kind, 2, &typeint);
		break;
	case BUILTINSTRLEN:
		e = mkbuiltin_call(s, kind, 1, &typeulong);
		break;
	case BUILTINALLOCAUNINIT:
		e = exprassign(assignexpr(s), &typeulong);
		e = mkexpr(EXPRBUILTIN, mkpointertype(&typevoid, QUALNONE), e);
		e->u.builtin.kind = BUILTINALLOCA;
		break;
	case BUILTINALLOCA:
		e = exprassign(assignexpr(s), &typeulong);
		e = mkexpr(EXPRBUILTIN, mkpointertype(&typevoid, QUALNONE), e);
		e->u.builtin.kind = BUILTINALLOCA;
		break;
	case BUILTINFRAMEADDR: {
		unsigned long long depth;

		e = eval(assignexpr(s));
		if (e->kind != EXPRCONST || !(e->type->prop & PROPINT) ||
		    (e->type->u.arith.issigned && (long long)e->u.constant.u < 0) ||
		    e->u.constant.u > 2147483647ull)
			error(&tok.loc, "__builtin_frame_address argument must be a non-negative integer constant");
		depth = e->u.constant.u;
		e = mkexpr(EXPRBUILTIN, mkpointertype(&typevoid, QUALNONE), mkconstexpr(&typeint, depth));
		e->u.builtin.kind = BUILTINFRAMEADDR;
		break;
	}
	case BUILTINCONSTANTP: {
		struct expr *ce = condexpr(s);

		/* A substituted inline parameter keeps the predicate value it
		 * had in the function body: parameters are not constants to
		 * __builtin_constant_p even when the call site passes one. */
		e = mkconstexpr(&typeint,
			!exprcontains_inlparam(ce) && eval(ce)->kind == EXPRCONST);
		break;
	}
	case BUILTINEXPECT:
		/* just a no-op for now */
		/* TODO: check that the expression and the expected value have type 'long' */
		e = assignexpr(s);
		expect(TCOMMA, "after expression");
		delexpr(assignexpr(s));
		break;
	case BUILTININFF:
		e = mkexpr(EXPRCONST, &typefloat, NULL);
		/* TODO: use INFINITY here when we can handle musl's math.h */
#ifdef CPROC_NO_FLOAT
		cproc_strtod("inf", NULL);	/* Cproc-Linux: fatal by design */
#else
		e->u.constant.f = (double)cproc_strtod("inf", NULL);
#endif
		break;
	case BUILTINNANF:
		e = assignexpr(s);
		if (!e->decayed || e->base->kind != EXPRSTRING || e->base->u.string.size > 1)
			error(&tok.loc, "__builtin_nanf currently only supports empty string literals");
		e = mkexpr(EXPRCONST, &typefloat, NULL);
		/* TODO: use NAN here when we can handle musl's math.h */
#ifdef CPROC_NO_FLOAT
		cproc_strtod("nan", NULL);	/* Cproc-Linux: fatal by design */
#else
		e->u.constant.f = (double)cproc_strtod("nan", NULL);
#endif
		break;
	case BUILTINOFFSETOF: {
		struct expr *dyn = NULL;

		t = typename(s, NULL, NULL);
		expect(TCOMMA, "after type name");
		name = expect(TIDENT, "after ','");
		if (t->kind != TYPESTRUCT && t->kind != TYPEUNION)
			error(&tok.loc, "type is not a struct/union type");
		offset = 0;
		m = typemember(t, name, &offset);
		if (!m)
			error(&tok.loc, "struct/union has no member named '%s'", name);
		t = m->type;
		for (;;) {
			if (consume(TLBRACK)) {
				struct expr *idx, *term;

				if (t->kind != TYPEARRAY)
					error(&tok.loc, "index designator is only valid for array types");
				idx = eval(expr(s));
				expect(TRBRACK, "for index designator");
				if (idx->kind == EXPRCONST && (idx->type->prop & (PROPINT|PROPINT128)))
					offset += idx->u.constant.u * t->base->size;
				else {
					term = mkbinaryexpr(&tok.loc, TMUL,
						exprconvert(idx, &typeulong),
						mkconstexpr(&typeulong, t->base->size));
					term = exprconvert(term, &typeulong);
					dyn = dyn ? mkbinaryexpr(&tok.loc, TADD, dyn, term) : term;
				}
				t = t->base;
			} else if (consume(TPERIOD)) {
				name = expect(TIDENT, "for member designator");
				m = typemember(t, name, &offset);
				if (!m)
					error(&tok.loc, "struct/union has no member named '%s'", name);
				t = m->type;
			} else {
				break;
			}
		}
		if (dyn) {
			if (offset)
				dyn = mkbinaryexpr(&tok.loc, TADD, dyn, mkconstexpr(&typeulong, offset));
			e = dyn;
		} else {
			e = mkconstexpr(&typeulong, offset);
		}
		break;
	}
	case BUILTINTYPESCOMPATIBLEP:
		t = typename(s, NULL, NULL);
		expect(TCOMMA, "after type name");
		e = mkconstexpr(&typeint, typecompatible(t, typename(s, NULL, NULL)));
		break;
	case BUILTINUNREACHABLE:
		e = mkexpr(EXPRBUILTIN, &typevoid, NULL);
		e->u.builtin.kind = BUILTINUNREACHABLE;
		break;
	case BUILTINVAARG:
		e = mkexpr(EXPRBUILTIN, NULL, assignexpr(s));
		e->u.builtin.kind = BUILTINVAARG;
		if (!typesame(e->base->type, typeadjvalist))
			error(&tok.loc, "va_arg argument must have type va_list");
		if (typeadjvalist == targ->typevalist)
			e->base = mkunaryexpr(TBAND, e->base);
		expect(TCOMMA, "after va_list");
		e->type = typename(s, &e->qual, &toeval);
		e->toeval = toeval;
		break;
	case BUILTINVACOPY:
		e = mkexpr(EXPRASSIGN, &typevoid, NULL);
		e->u.assign.l = assignexpr(s);
		if (!typesame(e->u.assign.l->type, typeadjvalist))
			error(&tok.loc, "va_copy destination must have type va_list");
		if (typeadjvalist != targ->typevalist)
			e->u.assign.l = mkunaryexpr(TMUL, e->u.assign.l);
		expect(TCOMMA, "after target va_list");
		e->u.assign.r = assignexpr(s);
		if (!typesame(e->u.assign.r->type, typeadjvalist))
			error(&tok.loc, "va_copy source must have type va_list");
		if (typeadjvalist != targ->typevalist)
			e->u.assign.r = mkunaryexpr(TMUL, e->u.assign.r);
		break;
	case BUILTINVAEND:
		e = assignexpr(s);
		if (!typesame(e->type, typeadjvalist))
			error(&tok.loc, "va_end argument must have type va_list");
		e = mkexpr(EXPRCAST, &typevoid, e);
		break;
	case BUILTINVASTART:
		e = mkexpr(EXPRBUILTIN, &typevoid, assignexpr(s));
		e->u.builtin.kind = BUILTINVASTART;
		if (!typesame(e->base->type, typeadjvalist))
			error(&tok.loc, "va_start argument must have type va_list");
		if (typeadjvalist == targ->typevalist)
			e->base = mkunaryexpr(TBAND, e->base);
		if (consume(TCOMMA))
			delexpr(assignexpr(s));
		break;
	default:
		fatal("internal error; unknown builtin");
	}
	return e;
}

static struct expr *
mkincdecexpr(enum tokenkind op, struct expr *base, bool post)
{
	struct expr *e;

	if (!base->lvalue)
		error(&tok.loc, "operand of '%s' operator must be an lvalue", tokenstr(op));
	if (base->qual & QUALCONST)
		error(&tok.loc, "operand of '%s' operator is const qualified", tokenstr(op));
	e = mkexpr(EXPRINCDEC, base->type, base);
	e->qual = base->qual;	/* Cproc-Linux patch: propagate volatile/const to the store */
	e->op = op;
	e->u.incdec.post = post;
	markobj(base, false);
	return e;
}

static struct expr *
postfixexpr(struct scope *s, struct expr *r)
{
	struct expr *e, *arr, *idx, *tmp, **end;
	struct type *t;
	struct decl *p;
	struct member *m;
	unsigned long long offset;
	enum typequal tq;
	enum tokenkind op;
	bool lvalue;

	if (!r)
		r = primaryexpr(s);
	for (;;) {
		switch (tok.kind) {
		case TLBRACK:  /* subscript */
			next();
			arr = r;
			idx = expr(s);
			if (arr->type->kind != TYPEPOINTER) {
				if (idx->type->kind != TYPEPOINTER)
					error(&tok.loc, "either array or index must be pointer type");
				tmp = arr;
				arr = idx;
				idx = tmp;
			}
			if (arr->type->base->incomplete)
				error(&tok.loc, "array is pointer to incomplete type");
			if (!(idx->type->prop & (PROPINT|PROPINT128)))
				error(&tok.loc, "index is not an integer type");
			e = mkunaryexpr(TMUL, mkbinaryexpr(&tok.loc, TADD, arr, idx));
			expect(TRBRACK, "after array index");
			break;
		case TLPAREN:  /* function call */
			next();
			if (r->kind == EXPRIDENT && r->u.ident.decl->kind == DECLBUILTIN) {
				e = builtinfunc(s, r->u.ident.decl->u.builtin);
				expect(TRPAREN, "after builtin parameters");
				break;
			}
			if (r->type->kind != TYPEPOINTER || r->type->base->kind != TYPEFUNC)
				error(&tok.loc, "called object is not a function");
			t = r->type->base;
			e = mkexpr(EXPRCALL, t->base, r);
			e->u.call.args = NULL;
			e->u.call.nargs = 0;
			p = t->u.func.params;
			end = &e->u.call.args;
			while (tok.kind != TRPAREN) {
				if (e->u.call.args)
					expect(TCOMMA, "or ')' after function call argument");
				if (!p && !t->u.func.isvararg)
					error(&tok.loc, "too many arguments for function call");
				*end = assignexpr(s);
				if (t->u.func.isvararg && !p)
					*end = exprpromote(*end);
				else
					*end = exprassign(*end, p->type);
				end = &(*end)->next;
				++e->u.call.nargs;
				if (p)
					p = p->next;
			}
			if (p && !t->u.func.isvararg)
				error(&tok.loc, "not enough arguments for function call");
			e = decay(e);
			next();
			break;
		case TPERIOD:
			r = mkunaryexpr(TBAND, r);
			/* fallthrough */
		case TARROW:
			op = tok.kind;
			if (r->type->kind != TYPEPOINTER)
				error(&tok.loc, "'%s' operator must be applied to pointer to struct/union", tokenstr(op));
			t = r->type->base;
			tq = r->type->qual;
			if (t->kind != TYPESTRUCT && t->kind != TYPEUNION)
				error(&tok.loc, "'%s' operator must be applied to pointer to struct/union", tokenstr(op));
			next();
			if (tok.kind < TIDENT)
				error(&tok.loc, "expected identifier after '%s' operator", tokenstr(op));
			lvalue = op == TARROW || r->base->lvalue;
			offset = 0;
			m = typemember(t, tokenstr(tok.kind), &offset);
			if (!m)
				error(&tok.loc, "struct/union has no member named '%s'", tok.lit);
			r = mkbinaryexpr(&tok.loc, TADD, exprconvert(r, &typeulong), mkconstexpr(&typeulong, offset));
			r->type = mkpointertype(m->type, tq | m->qual);
			r = mkunaryexpr(TMUL, r);
			r->lvalue = lvalue;
			if (m->bits.before || m->bits.after) {
				e = mkexpr(EXPRBITFIELD, r->type, r);
				e->qual = r->qual;	/* Cproc-Linux patch: propagate volatile/const */
				e->lvalue = lvalue;
				e->u.bitfield.bits = m->bits;
			} else {
				e = r;
			}
			next();
			break;
		case TINC:
		case TDEC:
			e = mkincdecexpr(tok.kind, r, true);
			next();
			break;
		default:
			return r;
		}
		r = e;
	}
}

static struct expr *castexpr(struct scope *);

static struct expr *
unaryexpr(struct scope *s)
{
	enum tokenkind op;
	struct expr *e, *l;
	struct type *t;

	op = tok.kind;
	switch (op) {
	case TINC:
	case TDEC:
		next();
		l = unaryexpr(s);
		e = mkincdecexpr(op, l, false);
		break;
	case TBAND:
	case TMUL:
		next();
		return mkunaryexpr(op, castexpr(s));
	case TADD:
		next();
		e = castexpr(s);
		if (!(e->type->prop & PROPARITH))
			error(&tok.loc, "operand of unary '+' operator must have arithmetic type");
		if (e->type->prop & PROPINT)
			e = exprpromote(e);
		break;
	case TSUB:
		next();
		e = castexpr(s);
		if (!(e->type->prop & PROPARITH))
			error(&tok.loc, "operand of unary '-' operator must have arithmetic type");
		if (e->type->prop & PROPINT)
			e = exprpromote(e);
		e = mkexpr(EXPRUNARY, e->type, e);
		e->op = op;
		break;
	case TBNOT:
		next();
		e = castexpr(s);
		if (!(e->type->prop & PROPINT) && !(e->type->prop & PROPINT128))
			error(&tok.loc, "operand of '~' operator must have integer type");
		e = exprpromote(e);
		if (e->type->kind == TYPEINT128)
			e = mkbinaryexpr(&tok.loc, TXOR, e,
				mkconstexpr128(e->type, ~0ull, ~0ull));
		else
			e = mkbinaryexpr(&tok.loc, TXOR, e, mkconstexpr(e->type, -1));
		break;
	case TLNOT:
		next();
		e = castexpr(s);
		if (!(e->type->prop & PROPSCALAR))
			error(&tok.loc, "operator '!' must have scalar operand");
		/* !(a cmp b) == (a inverted-cmp b) for non-floating operands */
		if (e->kind == EXPRBINARY &&
		    !((e->u.binary.l->type->prop |
		       e->u.binary.r->type->prop) & PROPFLOAT)) {
			enum tokenkind fop = TNONE;
			switch (e->op) {
			case TEQL:     fop = TNEQ;     break;
			case TNEQ:     fop = TEQL;     break;
			case TLESS:    fop = TGEQ;     break;
			case TGREATER: fop = TLEQ;     break;
			case TLEQ:     fop = TGREATER; break;
			case TGEQ:     fop = TLESS;    break;
			default: break;
			}
			if (fop != TNONE) {
				e->op = fop;
				break;
			}
		}
		e = mkbinaryexpr(&tok.loc, TEQL, e, mkconstexpr(&typeint, 0));
		break;
	case TSIZEOF:
	case TALIGNOF:
	case T__ALIGNOF__:
		next();
		if (consume(TLPAREN)) {
			t = typename(s, NULL, NULL);
			if (t) {
				expect(TRPAREN, "after type name");
				/* might be part of a compound literal */
				if (op == TSIZEOF && tok.kind == TLBRACE)
					parseinit(s, t);
				e = NULL;
			} else {
				e = expr(s);
				expect(TRPAREN, "after expression");
				if (op == TSIZEOF)
					e = postfixexpr(s, e);
			}
		} else if (op == TSIZEOF) {
			t = NULL;
			e = unaryexpr(s);
		} else {
			error(&tok.loc, "expected ')' after 'alignof'");
		}
		if (!t) {
			if (e->decayed)
				e = e->base;
			if (e->kind == EXPRBITFIELD)
				error(&tok.loc, "%s operator applied to bitfield expression", tokenstr(op));
			t = e->type;
		}
		if (t->incomplete && t->kind != TYPEVOID &&
		    !(op != TSIZEOF && t->kind == TYPEARRAY))
			error(&tok.loc, "%s operator applied to incomplete type", tokenstr(op));
		if (t->kind == TYPEFUNC)
			error(&tok.loc, "%s operator applied to function type", tokenstr(op));
		if (t->kind == TYPEARRAY && t->size == 0 && op == TSIZEOF) {
			e = mkexpr(EXPRSIZEOF, &typeulong, e);
			e->u.szof.type = t;
		} else {
			/*
			XXX: __alignof__ is not the same as alignof on 32-bit archs
			this needs to be considered if we gain support for those archs
			*/
			e = mkconstexpr(&typeulong, op == TSIZEOF ? (t->kind == TYPEVOID ? 1 : t->size) : (t->kind == TYPEVOID ? 1 : t->align));
		}
		break;
	default:
		e = postfixexpr(s, NULL);
	}

	return e;
}

static struct expr *
castexpr(struct scope *s)
{
	struct type *t, *ct;
	struct decl *d;
	enum typequal tq;
	struct expr *r, *e, **end, *toeval;

	ct = NULL;
	end = &r;
	while (consume(TLPAREN)) {
		if (tok.kind == TLBRACE) {
			/* GNU statement expression */
			e = stmtexpr(s);
			expect(TRPAREN, "after statement expression");
			e = postfixexpr(s, e);
			goto done;
		}
		tq = QUALNONE;
		t = typename(s, &tq, &toeval);
		if (!t) {
			e = expr(s);
			expect(TRPAREN, "after expression to match '('");
			e = postfixexpr(s, e);
			goto done;
		}
		expect(TRPAREN, "after type name");
		if (tok.kind == TLBRACE) {
			e = mkexpr(EXPRCOMPOUND, t, NULL);
			e->toeval = toeval;
			e->qual = tq;
			e->lvalue = true;
			d = mkdecl(NULL, DECLOBJECT, t, tq, LINKNONE);
			d->u.obj.storage = s == &filescope ? SDSTATIC : SDAUTO;
			e->u.compound.decl = d;
			if (d->u.obj.storage == SDAUTO && curfunc && !t->incomplete)
				funcprealloc(curfunc, d);
			e->u.compound.init = parseinit(s, t);
			e = postfixexpr(s, decay(e));
			goto done;
		}
		if (t != &typevoid && !(t->prop & PROPSCALAR) &&
		    t->kind != TYPESTRUCT && t->kind != TYPEUNION)
			error(&tok.loc, "cast type must be scalar");
		e = mkexpr(EXPRCAST, t, NULL);
		e->toeval = toeval;
		*end = e;
		end = &e->base;
		ct = t;
	}
	e = unaryexpr(s);

done:
	if (ct && ct != &typevoid && !(e->type->prop & PROPSCALAR)) {
		/* cproc-linux: allow GCC's redundant cast to the same
		 * struct/union type, e.g. (sockptr_t) dst where bpfptr_t
		 * is a typedef of sockptr_t. */
		if ((ct->kind == TYPESTRUCT || ct->kind == TYPEUNION) &&
		    typecompatible(ct, e->type)) {
			/* keep EXPRCAST; convert() sees identical type pointer */
		} else {
			error(&tok.loc, "cast operand must have scalar type");
		}
	}
	*end = e;
	return r;
}

static int
precedence(enum tokenkind t)
{
	switch (t) {
	case TLOR:     return 0;
	case TLAND:    return 1;
	case TBOR:     return 2;
	case TXOR:     return 3;
	case TBAND:    return 4;
	case TEQL:
	case TNEQ:     return 5;
	case TLESS:
	case TGREATER:
	case TLEQ:
	case TGEQ:     return 6;
	case TSHL:
	case TSHR:     return 7;
	case TADD:
	case TSUB:     return 8;
	case TMUL:
	case TDIV:
	case TMOD:     return 9;
	}
	return -1;
}

static struct expr *
binaryexpr(struct scope *s, struct expr *l, int i)
{
	struct expr *r;
	struct location loc;
	enum tokenkind op;
	int j, k;

	if (!l)
		l = castexpr(s);
	while ((j = precedence(tok.kind)) >= i) {
		op = tok.kind;
		loc = tok.loc;
		next();
		r = castexpr(s);
		while ((k = precedence(tok.kind)) > j)
			r = binaryexpr(s, r, k);
		l = mkbinaryexpr(&loc, op, l, r);
	}
	return l;
}

static struct expr *
deadcondexpr(struct scope *s)
{
	struct func *saved = curfunc;
	struct expr *e;

	curfunc = mkdummyfunc();
	e = condexpr(s);
	delfunc(curfunc);
	curfunc = saved;
	return e;
}

static struct expr *
deadexpr(struct scope *s)
{
	struct func *saved = curfunc;
	struct expr *e;

	curfunc = mkdummyfunc();
	e = expr(s);
	delfunc(curfunc);
	curfunc = saved;
	return e;
}

struct expr *
condexpr(struct scope *s)
{
	struct expr *e, *l, *r;
	struct type *t, *lt, *rt;
	enum typequal tq;
	bool haveconst = false, condval = false;

	e = binaryexpr(s, NULL, 0);
	if (!consume(TQUESTION))
		return e;
	if (e->kind == EXPRCONST || e->kind == EXPRBINARY || e->kind == EXPRUNARY || e->kind == EXPRCAST) {
		struct expr *ev = eval(e);
		if (ev != e)
			e = ev;
		if (e->kind == EXPRCONST &&
		    (e->type->prop & (PROPINT|PROPINT128))) {
			haveconst = true;
			condval = e->type->kind == TYPEINT128
				? (e->u.constant.u | e->consthi) != 0
				: e->u.constant.u != 0;
		}
	}
	if (tok.kind == TCOLON)
		l = e;
	else if (haveconst && !condval)
		l = deadexpr(s);
	else
		l = expr(s);
	expect(TCOLON, "in conditional expression");
	if (haveconst && condval)
		r = deadcondexpr(s);
	else
		r = condexpr(s);

	lt = l->type;
	rt = r->type;
	if (lt == rt) {
		t = lt;
	} else if (lt->prop & PROPARITH && rt->prop & PROPARITH) {
		t = typecommonreal(lt, bitfieldwidth(l), rt, bitfieldwidth(r));
	} else if (lt == &typevoid && rt == &typevoid) {
		t = &typevoid;
	} else {
		l = eval(l);
		r = eval(r);
		if (nullpointer(l) && rt->kind == TYPEPOINTER) {
			t = rt;
		} else if (nullpointer(r) && lt->kind == TYPEPOINTER) {
			t = lt;
		} else if (lt->kind == TYPEPOINTER && rt->kind == TYPEPOINTER) {
			tq = lt->qual | rt->qual;
			lt = lt->base;
			rt = rt->base;
			if (lt == &typevoid || rt == &typevoid) {
				t = &typevoid;
			} else if (typecompatible(lt, rt)) {
				t = typecomposite(lt, rt);
			} else {
				error(&tok.loc, "operands of conditional operator must have compatible types");
			}
			t = mkpointertype(t, tq);
		} else {
			error(&tok.loc, "invalid operands to conditional operator");
		}
	}
	e = eval(e);
	if (e->kind == EXPRCONST && (e->type->prop & (PROPINT|PROPINT128))) {
		int condval = e->type->kind == TYPEINT128
			? (e->u.constant.u | e->consthi) != 0
			: e->u.constant.u != 0;

		return exprconvert(condval ? l : r, t);
	}
	e = mkexpr(EXPRCOND, t, e);
	e->u.cond.t = l;
	e->u.cond.f = r;
	return e;
}

unsigned long long
intconstexpr(struct scope *s, bool allowneg)
{
	struct expr *e;

	e = eval(condexpr(s));
	if (e->kind != EXPRCONST || !(e->type->prop & PROPINT))
		error(&tok.loc, "not an integer constant expression");
	if (!allowneg && e->type->u.arith.issigned && e->u.constant.u >> 63)
		error(&tok.loc, "integer constant expression cannot be negative");
	return e->u.constant.u;
}

static struct expr *
mkassignexpr(struct expr *l, struct expr *r)
{
	struct expr *e;

	e = mkexpr(EXPRASSIGN, l->type, NULL);
	e->u.assign.l = l;
	e->u.assign.r = exprassign(r, l->type);
	markobj(l, false);
	return e;
}

struct expr *
assignexpr(struct scope *s)
{
	struct expr *e, *l, *r, *tmp, *bit;
	enum tokenkind op;

	l = condexpr(s);
	if (l->kind == EXPRBINARY || l->kind == EXPRCOMMA || l->kind == EXPRCAST)
		return l;
	switch (tok.kind) {
	case TASSIGN:     op = TNONE; break;
	case TMULASSIGN:  op = TMUL;  break;
	case TDIVASSIGN:  op = TDIV;  break;
	case TMODASSIGN:  op = TMOD;  break;
	case TADDASSIGN:  op = TADD;  break;
	case TSUBASSIGN:  op = TSUB;  break;
	case TSHLASSIGN:  op = TSHL;  break;
	case TSHRASSIGN:  op = TSHR;  break;
	case TBANDASSIGN: op = TBAND; break;
	case TXORASSIGN:  op = TXOR;  break;
	case TBORASSIGN:  op = TBOR;  break;
	default:
		return l;
	}
	if (!l->lvalue)
		error(&tok.loc, "left side of assignment expression is not an lvalue");
	next();
	r = assignexpr(s);
	if (!op)
		return mkassignexpr(l, r);
	/* rewrite `E1 OP= E2` as `T = &E1, *T = *T OP E2`, where T is a temporary slot */
	if (l->kind == EXPRBITFIELD) {
		bit = l;
		l = l->base;
	} else {
		bit = NULL;
	}
	tmp = mkexpr(EXPRTEMP, mkpointertype(l->type, l->qual), NULL);
	tmp->lvalue = true;
	tmp->u.temp = NULL;
	e = mkassignexpr(tmp, mkunaryexpr(TBAND, l));
	l = mkunaryexpr(TMUL, tmp);
	if (bit) {
		bit->base = l;
		l = bit;
	}
	r = mkbinaryexpr(&tok.loc, op, l, r);
	e->next = mkassignexpr(l, r);
	return mkexpr(EXPRCOMMA, l->type, e);
}

struct expr *
expr(struct scope *s)
{
	struct expr *r, *e, **end;

	end = &r;
	for (;;) {
		e = assignexpr(s);
		*end = e;
		end = &e->next;
		if (tok.kind != TCOMMA)
			break;
		next();
	}
	if (!r->next)
		return r;
	return mkexpr(EXPRCOMMA, e->type, r);
}
