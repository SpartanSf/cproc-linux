#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "util.h"
#include "cc.h"

#define INTTYPE(k, n, s, p) { \
	.kind = k, .size = n, .align = n, \
	.u.arith = {.issigned = s, .width = n * 8}, \
	.prop = PROPSCALAR|PROPARITH|PROPREAL|PROPINT|p, \
}
/* 128-bit integer types are not PROPINT: the PROPINT-only paths assume a
 * value that fits in one QBE temporary (size <= 8), whereas __int128 is
 * represented as a 16-byte aggregate.  Integer contexts that do accept
 * 128-bit values check PROPINT|PROPINT128 explicitly. */
#define INTTYPE128(k, n, s) { \
	.kind = k, .size = n, .align = n, \
	.u.arith = {.issigned = s, .width = n * 8}, \
	.prop = PROPSCALAR|PROPARITH|PROPREAL|PROPINT128, \
}
#define FLTTYPE(k, n) { \
	.kind = k, .size = n, .align = n, \
	.prop = PROPSCALAR|PROPARITH|PROPREAL|PROPFLOAT, \
}

struct type typevoid    = {.kind = TYPEVOID, .incomplete = true};

struct type typebool    = INTTYPE(TYPEBOOL, 1, false, 0);

struct type typechar    = INTTYPE(TYPECHAR, 1, true, PROPCHAR);
struct type typeschar   = INTTYPE(TYPECHAR, 1, true, PROPCHAR);
struct type typeuchar   = INTTYPE(TYPECHAR, 1, false, PROPCHAR);

struct type typeshort   = INTTYPE(TYPESHORT, 2, true, 0);
struct type typeushort  = INTTYPE(TYPESHORT, 2, false, 0);

struct type typeint     = INTTYPE(TYPEINT, 4, true, 0);
struct type typeuint    = INTTYPE(TYPEINT, 4, false, 0);

struct type typelong    = INTTYPE(TYPELONG, 8, true, 0);
struct type typeulong   = INTTYPE(TYPELONG, 8, false, 0);

struct type typellong   = INTTYPE(TYPELLONG, 8, true, 0);
struct type typeullong  = INTTYPE(TYPELLONG, 8, false, 0);

/*
 * __int128: 16-byte unsigned/signed integer.  PROPINT128 (not PROPINT)
 * so the 8-byte-or-less integer paths never see it; the backend
 * represents a value of this type as a 16-byte aggregate.
 */
struct type typeint128  = INTTYPE128(TYPEINT128, 16, true);
struct type typeuint128 = INTTYPE128(TYPEINT128, 16, false);

struct type typefloat   = FLTTYPE(TYPEFLOAT, 4);
struct type typedouble  = FLTTYPE(TYPEDOUBLE, 8);
struct type typeldouble = FLTTYPE(TYPELDOUBLE, 16);

struct type typenullptr = {.kind = TYPENULLPTR, .size = 8, .align = 8, .prop = PROPSCALAR};

struct type *typeadjvalist;

/* Cproc-Linux patch: target pointer size (8 = LP64 default), set by
 * targinit (targ.c) before parsing for ILP32 targets (i386). */
int cproc_target_ptrsize = 8;

struct type *
mktype(enum typekind kind, enum typeprop prop)
{
	struct type *t;

	t = xalloc(sizeof(*t));
	memset(t, 0, sizeof(*t));
	t->kind = kind;
	t->prop = prop;
	t->value = NULL;
	t->incomplete = false;

	return t;
}

struct type *
mkpointertype(struct type *base, enum typequal qual)
{
	struct type *t;

	t = mktype(TYPEPOINTER, PROPSCALAR);
	t->base = base;
	t->qual = qual;
	t->size = cproc_target_ptrsize;
	t->align = cproc_target_ptrsize;
	if (base)
		t->prop |= base->prop & PROPVM;

	return t;
}

struct type *
mkarraytype(struct type *base, enum typequal qual, unsigned long long len)
{
	struct type *t;

	t = mktype(TYPEARRAY, 0);
	t->base = base;
	t->qual = qual;
	t->u.array.length = NULL;
	t->u.array.ptrqual = QUALNONE;
	t->u.array.size = NULL;
	t->incomplete = !len;
	if (t->base) {
		t->align = t->base->align;
		t->size = t->base->size * len;  /* XXX: overflow? */
	}

	return t;
}

struct type *
mkbitinttype(int width, bool sign)
{
	struct type *t;

	t = mktype(TYPEBITINT, PROPSCALAR | PROPARITH | PROPREAL | PROPINT);
	t->u.arith.issigned = sign;
	t->u.arith.width = width;
	if (width < 1 + sign || width > 64)
		error(&tok.loc, "invalid %s _BitInt width %d", sign ? "signed" : "unsigned", width);

	/* calculate byte size */
	t->size = 1;
	while (t->size * 8 < width)
		t->size <<= 1;
	/* i386 SysV caps member alignment at 4 (cproc_target_ptrsize
	 * is 4 there, 8 on the LP64 targets), so a 64-bit _BitInt
	 * aligns to 4 on i386 like long long/double, not 8. */
	t->align = t->size < (size_t)cproc_target_ptrsize ?
		t->size : (size_t)cproc_target_ptrsize;

	return t;
}

/*
We define type rank using the number of bits in the type shifted
left by 4. The least significant 4 bits are used to establish a
ranking between integer types with the same width (such as long and
long long on 64-bit platforms).
*/
static int
typerank(struct type *t)
{
	if (t->kind == TYPEENUM)
		t = t->base;
	if (t->kind == TYPEINT128)
		return 0x501;
	assert(t->prop & PROPINT);
	switch (t->kind) {
	case TYPEBOOL:   return 0;
	case TYPECHAR:   return 0x081;
	case TYPESHORT:  return 0x101;
	case TYPEINT:    return 0x201;
	case TYPELONG:   return t->size << 3 + 4 | 0x1;
	case TYPELLONG:  return 0x402;
	case TYPEBITINT: return t->u.arith.width << 4;
	}
	fatal("internal error; unhandled integer type");
	return -1;
}

bool
typecompatible(struct type *t1, struct type *t2)
{
	struct decl *p1, *p2;
	struct expr *e1, *e2;

	if (t1 == t2)
		return true;
	if (t1->origin)
		t1 = t1->origin;
	if (t2->origin)
		t2 = t2->origin;
	if (t1 == t2)
		return true;
	if (t1->kind != t2->kind) {
		/*
		enum types are compatible with their underlying
		type, but not with each other (unless they are the
		same type)
		*/
		return t1->kind == TYPEENUM && t2 == t1->base ||
		       t2->kind == TYPEENUM && t1 == t2->base;
	}
	switch (t1->kind) {
	case TYPEBITINT:
		return t1->u.arith.width == t2->u.arith.width && t1->u.arith.issigned == t2->u.arith.issigned;
	case TYPEINT128:
		return t1->u.arith.issigned == t2->u.arith.issigned;
	case TYPEPOINTER:
		goto derived;
	case TYPEARRAY:
		if (t1->incomplete || t2->incomplete)
			goto derived;
		e1 = t1->u.array.length;
		e2 = t2->u.array.length;
		if (e1 && e2 && e1->kind == EXPRCONST && e2->kind == EXPRCONST && e1->u.constant.u != e2->u.constant.u)
			return false;
		goto derived;
	case TYPEFUNC:
		if (t1->u.func.isvararg != t2->u.func.isvararg)
			return false;
		if (t1->u.func.noproto || t2->u.func.noproto) {
			/* C11 6.7.6.3p15: with an empty (no-prototype)
			 * parameter list on one side, each parameter of the
			 * prototype must be compatible with its default
			 * promotion, and the prototype cannot be variadic. */
			struct type *proto = t1->u.func.noproto ? t2 : t1;

			if (proto->u.func.isvararg)
				return false;
			for (p1 = proto->u.func.params; p1; p1 = p1->next)
				if (!typecompatible(p1->type,
				                    typepromote(p1->type, -1)))
					return false;
			goto derived;
		}
		for (p1 = t1->u.func.params, p2 = t2->u.func.params; p1 && p2; p1 = p1->next, p2 = p2->next) {
			if (!typecompatible(p1->type, p2->type))
				return false;
		}
		if (p1 || p2)
			return false;
		goto derived;
	derived:
		return t1->qual == t2->qual && typecompatible(t1->base, t2->base);
	}
	return false;
}

bool
typesame(struct type *t1, struct type *t2)
{
	/* XXX: implement */
	return typecompatible(t1, t2);
}

struct type *
typecomposite(struct type *t1, struct type *t2)
{
	/* XXX: implement 6.2.7 */
	/* XXX: merge with typecompatible? */
	return t1;
}

struct type *
typepromote(struct type *t, unsigned width)
{
	if (t == &typefloat)
		return &typedouble;
	if (t->kind == TYPEBITINT)
		return t;
	if (t->prop & PROPINT && (typerank(t) <= typerank(&typeint) || width <= typeint.size * 8)) {
		if (width == -1)
			width = t->size * 8;
		return width - t->u.arith.issigned < typeint.size * 8 ? &typeint : &typeuint;
	}
	return t;
}

struct type *
typecommonreal(struct type *t1, unsigned w1, struct type *t2, unsigned w2)
{
	struct type *tmp;

	assert(t1->prop & PROPREAL && t2->prop & PROPREAL);
	if (t1 == &typeldouble || t2 == &typeldouble)
		return &typeldouble;
	if (t1 == &typedouble || t2 == &typedouble)
		return &typedouble;
	if (t1 == &typefloat || t2 == &typefloat)
		return &typefloat;
	t1 = typepromote(t1, w1);
	t2 = typepromote(t2, w2);
	if (t1 == t2)
		return t1;
	if (t1->u.arith.issigned == t2->u.arith.issigned)
		return typerank(t1) > typerank(t2) ? t1 : t2;
	if (t1->u.arith.issigned) {
		tmp = t1;
		t1 = t2;
		t2 = tmp;
	}
	/* t1 is unsigned and t2 is signed */
	if (typerank(t1) >= typerank(t2))
		return t1;
	/* t1 has a lower rank than t2 */
	if (t1->u.arith.width < t2->u.arith.width)
		return t2;
	switch (t2->kind) {
	case TYPEINT: return &typeuint;
	case TYPELONG: return &typeulong;
	case TYPELLONG: return &typellong;
	}
	fatal("internal error; could not find common real type");
	return NULL;
}

/* function parameter type adjustment (C11 6.7.6.3p7) */
struct type *
typeadjust(struct type *t, enum typequal *tq)
{
	enum typequal ptrqual;

	switch (t->kind) {
	case TYPEARRAY:
		ptrqual = t->u.array.ptrqual;
		t = mkpointertype(t->base, *tq | t->qual);
		*tq = ptrqual;
		break;
	case TYPEFUNC:
		assert(*tq == QUALNONE);
		t = mkpointertype(t, QUALNONE);
		break;
	}

	return t;
}

struct member *
typemember(struct type *t, const char *name, unsigned long long *offset)
{
	struct member *m, *sub;

	assert(t->kind == TYPESTRUCT || t->kind == TYPEUNION);
	for (m = t->u.structunion.members; m; m = m->next) {
		if (m->name) {
			if (strcmp(m->name, name) == 0) {
				*offset += m->offset;
				return m;
			}
		} else {
			sub = typemember(m->type, name, offset);
			if (sub) {
				*offset += m->offset;
				return sub;
			}
		}
	}
	return NULL;
}

bool
typehasint(struct type *t, unsigned long long i, bool sign)
{
	assert(t->prop & PROPINT);
	if (sign && i >= -1ull << 63)
		return t->u.arith.issigned && i >= -1ull << (t->size << 3) - 1;
	return i <= 0xffffffffffffffffull >> (8 - t->size << 3) + t->u.arith.issigned;
}
