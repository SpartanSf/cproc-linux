#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "cc.h"

static struct decl *tentativedefns, **tentativedefnsend = &tentativedefns;

struct qualtype {
	struct type *type;
	enum typequal qual;
	struct expr *expr;
};

enum storageclass {
	SCNONE,

	SCTYPEDEF     = 1<<1,
	SCEXTERN      = 1<<2,
	SCSTATIC      = 1<<3,
	SCAUTO        = 1<<4,
	SCREGISTER    = 1<<5,
	SCTHREADLOCAL = 1<<6,
};

enum typespec {
	SPECNONE,

	SPECVOID     = 1<<1,
	SPECCHAR     = 1<<2,
	SPECBOOL     = 1<<3,
	SPECINT      = 1<<4,
	SPECFLOAT    = 1<<5,
	SPECDOUBLE   = 1<<6,
	SPECSHORT    = 1<<7,
	SPECLONG     = 1<<8,
	SPECLONG2    = 1<<9,
	SPECSIGNED   = 1<<10,
	SPECUNSIGNED = 1<<11,
	SPECCOMPLEX  = 1<<12,
	SPECBITINT   = 1<<13,
	SPECINT128   = 1<<14,

	SPECLONGLONG = SPECLONG|SPECLONG2,
};

enum funcspec {
	FUNCNONE,

	FUNCINLINE   = 1<<1,
	FUNCNORETURN = 1<<2,
};

struct structbuilder {
	struct type *type;
	struct member **last;
	unsigned bits;  /* number of bits remaining in the last byte */
	bool pack;
};

struct decl *
mkdecl(char *name, enum declkind k, struct type *t, enum typequal tq, enum linkage linkage)
{
	struct decl *d;

	d = xalloc(sizeof(*d));
	memset(d, 0, sizeof(*d));
	d->name = name;
	d->kind = k;
	d->linkage = linkage;
	d->type = t;
	d->qual = tq;
	if (k == DECLOBJECT && t)
		d->u.obj.align = t->align;

	return d;
}

/* 6.7.1 Storage-class specifiers */
static int
storageclass(enum storageclass *sc)
{
	enum storageclass allowed, new;

	switch (tok.kind) {
	case TTYPEDEF:       new = SCTYPEDEF;     break;
	case TEXTERN:        new = SCEXTERN;      break;
	case TSTATIC:        new = SCSTATIC;      break;
	case TTHREAD_LOCAL:  new = SCTHREADLOCAL; break;
	case TAUTO:          new = SCAUTO;        break;
	case TREGISTER:      new = SCREGISTER;    break;
	default: return 0;
	}
	if (!sc)
		error(&tok.loc, "storage class not allowed in this declaration");
	switch (*sc) {
	case SCNONE:        allowed = ~SCNONE;           break;
	case SCTHREADLOCAL: allowed = SCSTATIC|SCEXTERN; break;
	case SCSTATIC:
	case SCEXTERN:      allowed = SCTHREADLOCAL;     break;
	default:            allowed = SCNONE;            break;
	}
	if (new & ~allowed)
		error(&tok.loc, "invalid combination of storage class specifiers");
	*sc |= new;
	next();

	return 1;
}

/* 6.7.3 Type qualifiers */
static int
typequal(enum typequal *tq)
{
	switch (tok.kind) {
	case TCONST:    *tq |= QUALCONST;    break;
	case TVOLATILE: *tq |= QUALVOLATILE; break;
	case TRESTRICT: *tq |= QUALRESTRICT; break;
	case T_ATOMIC: error(&tok.loc, "_Atomic type qualifier is not yet supported");
	default: return 0;
	}
	next();

	return 1;
}

/* 6.7.4 Function specifiers */
static int
funcspec(enum funcspec *fs)
{
	enum funcspec new;

	switch (tok.kind) {
	case TINLINE:    new = FUNCINLINE;   break;
	case T_NORETURN: new = FUNCNORETURN; break;
	default: return 0;
	}
	if (!fs)
		error(&tok.loc, "function specifier not allowed in this declaration");
	*fs |= new;
	next();

	return 1;
}

static void structdecl(struct scope *, struct structbuilder *);
void markstringdecl(struct decl *);
static struct qualtype declspecs(struct scope *, enum storageclass *, enum funcspec *, int *, struct attr *);

static void packenumtype(struct type *t);
static void repackstruct(struct type *t);

static struct type *
tagspec(struct scope *s)
{
	static struct type *const inttypes[][2] = {
		{&typeuint, &typeint},
		{&typeulong, &typelong},
		{&typeullong, &typellong},
	};
	struct type *t, *et;
	char *tag, *name;
	enum typekind kind;
	struct decl *d, *enumconsts;
	struct expr *e;
	struct attr a;
	enum attrkind allowedattr;
	struct structbuilder b;
	unsigned long long value, max, min;
	bool sign;
	int i;

	allowedattr = 0;
	switch (tok.kind) {
	case TSTRUCT: kind = TYPESTRUCT, allowedattr |= ATTRPACKED|ATTRALIGNED; break;
	case TUNION:  kind = TYPEUNION, allowedattr |= ATTRPACKED|ATTRALIGNED; break;
	case TENUM:   kind = TYPEENUM; break;
	default: fatal("internal error: unknown tag kind");
	}
	next();
	a = (struct attr){0};
	attr(s, &a, allowedattr);
	gnuattr(s, &a, allowedattr);
	tag = 0;
	t = NULL;
	et = NULL;
	if (tok.kind >= TIDENT) {
		tag = tokenstr(tok.kind);
		next();
	}
	if (kind == TYPEENUM && consume(TCOLON)) {
		et = declspecs(s, NULL, NULL, NULL, NULL).type;
		if (!et)
			error(&tok.loc, "no type in enum type specifier");
	}
	if (tag)
		t = scopegettag(s, tag, tok.kind != TLBRACE && tok.kind != TSEMICOLON);
	if (t) {
		if (t->kind != kind)
			error(&tok.loc, "redeclaration of tag '%s' with different kind", tag);
	} else {
		if (kind == TYPEENUM) {
			t = mktype(kind, PROPSCALAR|PROPARITH|PROPREAL|PROPINT);
			t->base = et;
		} else {
			t = mktype(kind, 0);
			t->size = 0;
			t->align = 0;
			t->u.structunion.tag = tag;
			t->u.structunion.members = NULL;
		}
		t->incomplete = true;
		if (tag)
			scopeputtag(s, tag, t);
	}
	if (tok.kind != TLBRACE)
		return t;
	if (!t->incomplete)
		error(&tok.loc, "redefinition of tag '%s'", tag);
	next();
	switch (t->kind) {
	case TYPESTRUCT:
	case TYPEUNION:
		b.type = t;
		b.last = &t->u.structunion.members;
		b.bits = 0;
		b.pack = a.kind & ATTRPACKED;
		/* cproc-linux: GNU C allows empty struct/union bodies. */
		while (tok.kind != TRBRACE)
			structdecl(s, &b);
		next();
		/* cproc-linux: trailing GNU attributes on a struct/union
		 * definition (e.g. "} __packed;") affect the tag type and must
		 * be applied before layout. */
		while (tok.kind == T__ATTRIBUTE__)
			gnuattr(s, &a, 0);
		if ((a.kind & ATTRPACKED) && !b.pack)
			repackstruct(t);
		if (!t->u.structunion.members) {
			t->size = 0;
			if (!t->align)
				t->align = 1;
		}
		if (a.kind & ATTRALIGNED && a.align > t->align)
			t->align = a.align;
		if (t->kind == TYPEUNION && a.kind & ATTRTRANSPARENT)
			t->prop |= PROPTRANSPARENT;
		if (!b.pack || a.kind & ATTRALIGNED)
			t->size = ALIGNUP(t->size, t->align);
		break;
	case TYPEENUM:
		enumconsts = NULL;
		if (et) {
			t->size = t->base->size;
			t->align = t->base->align;
			t->u.arith.issigned = t->base->u.arith.issigned;
			t->u.arith.width = t->base->u.arith.width;
			t->incomplete = false;
			et = t;
		} else {
			et = &typeint;
		}
		max = 0;
		min = 0;
		/* cproc-linux: permit C23 keyword spellings (true/false/nullptr)
		 * as enumerator names, as Linux's stddef.h defines in gnu11. */
		for (value = 0; tok.kind >= TIDENT || tok.kind == TTRUE || tok.kind == TFALSE || tok.kind == TNULLPTR; ++value) {
			name = tokenstr(tok.kind);
			next();
			attr(s, NULL, 0);
			if (consume(TASSIGN)) {
				e = eval(condexpr(s));
				if (e->kind != EXPRCONST ||
				    !(e->type->prop & (PROPINT|PROPINT128)))
					error(&tok.loc, "expected integer constant expression");
				if (e->type->kind == TYPEINT128 && e->consthi != 0)
					error(&tok.loc, "enumerator value cannot be represented in an enum type");
				value = e->u.constant.u;
				if (!t->base) {
					if (e->type->kind == TYPEINT128) {
						sign = e->type->u.arith.issigned;
						for (i = 0; i < countof(inttypes); ++i) {
							et = inttypes[i][sign];
							if (typehasint(et, value, sign))
								break;
						}
						assert(i < countof(inttypes));
					} else {
						et = typehasint(&typeint, value, e->type->u.arith.issigned) ? &typeint : e->type;
					}
				} else if (!typehasint(et, value, e->type->u.arith.issigned)) {
					goto invalid;
				}
			} else if (value == 0 && !et->u.arith.issigned || value == 1ull << 63 && et->u.arith.issigned) {
				error(&tok.loc, "no %ssigned integer type can represent enumerator value", et->u.arith.issigned ? "" : "un");
			} else if (!typehasint(et, value, et->u.arith.issigned)) {
				if (t->base) {
				invalid:
					/* fixed underlying type */
					error(&tok.loc, "enumerator '%s' value cannot be represented in underlying type", name);
				}
				sign = et->u.arith.issigned;
				for (i = 0; i < countof(inttypes); ++i) {
					et = inttypes[i][sign];
					if (typehasint(et, value, sign))
						break;
				}
				assert(i < countof(inttypes));
			}
			d = mkdecl(name, DECLCONST, et, QUALNONE, LINKNONE);
			d->u.enumconst = value;
			d->value = mkintconst(value);
			d->next = enumconsts;
			enumconsts = d;
			if (et->u.arith.issigned && value >= 1ull << 63) {
				if (-value > min)
					min = -value;
			} else if (value > max) {
				max = value;
			}
			scopeputdecl(s, d);
			if (!consume(TCOMMA))
				break;
		}
		expect(TRBRACE, "to close enum specifier");
		while (tok.kind == T__ATTRIBUTE__)
			gnuattr(s, &a, 0);
		t->emin = min;
		t->emax = max;
		if (!t->base) {
			if (a.kind & ATTRPACKED) {
				/* GNU packed enum: smallest suitable integer type. */
				packenumtype(t);
				for (d = enumconsts; d; d = d->next)
					d->type = t;
			} else if (min <= 0x80000000 && max <= 0x7fffffff) {
				t->base = min ? &typeint : &typeuint;
			} else {
				sign = min > 0;
				for (i = 0; i < countof(inttypes); ++i) {
					et = inttypes[i][sign];
					if (typehasint(et, max, false) && typehasint(et, -min, true))
						break;
				}
				if (i == countof(inttypes))
					error(&tok.loc, "no integer type can represent all enumerator values");
				t->base = et;
				for (d = enumconsts; d; d = d->next)
					d->type = t;
			}
			t->size = t->base->size;
			t->align = t->base->align;
			t->u.arith.issigned = t->base->u.arith.issigned;
			t->u.arith.width = t->base->u.arith.width;
		}
	}
	t->incomplete = false;

	return t;
}

/* cproc-linux: placeholder type for GNU __auto_type declarations. */
static struct type typeauto = { .kind = TYPENONE };

static void
packenumtype(struct type *t)
{
	unsigned long long min = t->emin, max = t->emax;

	if (min == 0) {
		if (max <= 0xff) t->base = &typeuchar;
		else if (max <= 0xffff) t->base = &typeushort;
		else if (max <= 0xffffffffull) t->base = &typeuint;
		else t->base = &typeulong;
	} else {
		if (min <= 128 && max <= 127) t->base = &typeschar;
		else if (min <= 32768 && max <= 32767) t->base = &typeshort;
		else if (min <= 2147483648ull && max <= 2147483647ull) t->base = &typeint;
		else t->base = &typelong;
	}
	t->size = t->base->size;
	t->align = t->base->align;
	t->u.arith.issigned = t->base->u.arith.issigned;
	t->u.arith.width = t->base->u.arith.width;
}

/* 6.7 Declarations */
static struct qualtype
declspecs(struct scope *s, enum storageclass *sc, enum funcspec *fs, int *align, struct attr *attrp)
{
	struct type *t, *other;
	struct attr tmpattr;
	struct decl *d;
	struct expr *e;
	enum typespec ts = SPECNONE;
	enum typequal tq = QUALNONE;
	enum tokenkind op;
	int ntypes = 0;
	unsigned long long i, bits;
	struct expr *typeofexpr = NULL;

	t = NULL;
	tmpattr = (struct attr){0};
	if (sc)
		*sc = SCNONE;
	if (fs)
		*fs = FUNCNONE;
	if (align)
		*align = 0;
	for (;;) {
		if (typequal(&tq) || storageclass(sc) || funcspec(fs))
			continue;
		op = tok.kind;
		switch (op) {
		/* 6.7.2 Type specifiers */
		case TVOID:
			t = &typevoid;
			++ntypes;
			next();
			break;
		case TCHAR:
			ts |= SPECCHAR;
			++ntypes;
			next();
			break;
		case TSHORT:
			if (ts & SPECSHORT)
				error(&tok.loc, "duplicate 'short'");
			ts |= SPECSHORT;
			next();
			break;
		case TINT:
			ts |= SPECINT;
			++ntypes;
			next();
			break;
		case TINT128:
			if (ts & SPECINT128)
				error(&tok.loc, "duplicate '__int128'");
			ts |= SPECINT128;
			++ntypes;
			next();
			break;
		case TLONG:
			if (ts & SPECLONG2)
				error(&tok.loc, "too many 'long'");
			if (ts & SPECLONG)
				ts |= SPECLONG2;
			ts |= SPECLONG;
			next();
			break;
		case TFLOAT:
			ts |= SPECFLOAT;
			++ntypes;
			next();
			break;
		case TDOUBLE:
			ts |= SPECDOUBLE;
			++ntypes;
			next();
			break;
		case TSIGNED:
			if (ts & SPECSIGNED)
				error(&tok.loc, "duplicate 'signed'");
			ts |= SPECSIGNED;
			next();
			break;
		case TUNSIGNED:
			if (ts & SPECUNSIGNED)
				error(&tok.loc, "duplicate 'unsigned'");
			ts |= SPECUNSIGNED;
			next();
			break;
		case T_BITINT:
			ts |= SPECBITINT;
			++ntypes;
			next();
			expect(TLPAREN, "after _BitInt");
			bits = intconstexpr(s, false);
			expect(TRPAREN, "after _BitInt width");
			break;
		case TBOOL:
			t = &typebool;
			++ntypes;
			next();
			break;
		case T_COMPLEX:
			error(&tok.loc, "_Complex is not yet supported");
			break;
		case T_ATOMIC:
			error(&tok.loc, "_Atomic is not yet supported");
			break;
		case TSTRUCT:
		case TUNION:
		case TENUM:
			t = tagspec(s);
			++ntypes;
			break;
		case TTYPEOF:
		case TTYPEOF_UNQUAL:
			next();
			expect(TLPAREN, "after 'typeof'");
			t = typename(s, &tq, &typeofexpr);
			if (!t) {
				e = expr(s);
				if (e->decayed)
					e = e->base;
				t = e->type;
				if (op == TTYPEOF)
					tq |= e->qual;
				if (t->prop & PROPVM)
					typeofexpr = e;
			}
			++ntypes;
			expect(TRPAREN, "to close 'typeof'");
			break;

		/* 6.7.5 Alignment specifier */
		case TALIGNAS:
			if (!align)
				error(&tok.loc, "alignment specifier not allowed in this declaration");
			next();
			expect(TLPAREN, "after 'alignas'");
			other = typename(s, NULL, NULL);
			i = other ? other->align : intconstexpr(s, false);
			if (i & i - 1 || i > INT_MAX)
				error(&tok.loc, "invalid alignment: %llu", i);
			if (i > *align)
				*align = i;
			expect(TRPAREN, "to close 'alignas' specifier");
			break;

		case T__ATTRIBUTE__:
			gnuattr(s, attrp ? attrp : &tmpattr, 0);
			break;

		default:
			if (op >= TIDENT && strcmp(tokenstr(op), "__auto_type") == 0) {
				if (t || ts)
					goto done;
				t = &typeauto;
				++ntypes;
				next();
				break;
			}
			if (op < TIDENT || t || ts)
				goto done;
			d = scopegetdecl(s, tokenstr(tok.kind), 1);
			if (!d || d->kind != DECLTYPE)
				goto done;
			t = d->type;
			tq |= d->qual;
			++ntypes;
			next();
			break;
		}
		if (ntypes > 1 || (t && ts))
			error(&tok.loc, "multiple types in declaration specifiers");
	}
done:
	switch ((int)ts) {
	case SPECNONE:                                            break;
	case SPECCHAR:                          t = &typechar;    break;
	case SPECSIGNED|SPECCHAR:               t = &typeschar;   break;
	case SPECUNSIGNED|SPECCHAR:             t = &typeuchar;   break;
	case SPECSHORT:
	case SPECSHORT|SPECINT:
	case SPECSIGNED|SPECSHORT:
	case SPECSIGNED|SPECSHORT|SPECINT:      t = &typeshort;   break;
	case SPECUNSIGNED|SPECSHORT:
	case SPECUNSIGNED|SPECSHORT|SPECINT:    t = &typeushort;  break;
	case SPECINT:
	case SPECSIGNED:
	case SPECSIGNED|SPECINT:                t = &typeint;     break;
	case SPECUNSIGNED:
	case SPECUNSIGNED|SPECINT:              t = &typeuint;    break;
	case SPECLONG:
	case SPECLONG|SPECINT:
	case SPECSIGNED|SPECLONG:
	case SPECSIGNED|SPECLONG|SPECINT:       t = &typelong;    break;
	case SPECUNSIGNED|SPECLONG:
	case SPECUNSIGNED|SPECLONG|SPECINT:     t = &typeulong;   break;
	case SPECLONGLONG:
	case SPECLONGLONG|SPECINT:
	case SPECSIGNED|SPECLONGLONG:
	case SPECSIGNED|SPECLONGLONG|SPECINT:   t = &typellong;   break;
	case SPECUNSIGNED|SPECLONGLONG:
	case SPECUNSIGNED|SPECLONGLONG|SPECINT: t = &typeullong;  break;
	case SPECBITINT:
	case SPECBITINT|SPECSIGNED:             t = mkbitinttype(bits, true); break;
	case SPECBITINT|SPECUNSIGNED:           t = mkbitinttype(bits, false); break;
	case SPECINT128:
	case SPECINT128|SPECINT:
	case SPECINT128|SPECSIGNED:
	case SPECINT128|SPECSIGNED|SPECINT:     t = &typeint128;   break;
	case SPECINT128|SPECUNSIGNED:
	case SPECINT128|SPECUNSIGNED|SPECINT:   t = &typeuint128;  break;
	case SPECFLOAT:                         t = &typefloat;   break;
	case SPECDOUBLE:                        t = &typedouble;  break;
	case SPECLONG|SPECDOUBLE:               t = &typeldouble; break;
	default:
		error(&tok.loc, "invalid combination of type specifiers");
	}
	if (tq & QUALRESTRICT) {
		/* C23 6.7.4.1p2 */
		other = t;
		while (other->kind == TYPEARRAY)
			other = other->base;
		if (!other || other->kind != TYPEPOINTER)
			error(&tok.loc, "'restrict' applied to non-pointer type");
		if (other->base->kind == TYPEFUNC)
			error(&tok.loc, "'restrict' applied to function pointer");
	}
	if (!t && (tq || sc && *sc || fs && *fs))
		error(&tok.loc, "declaration has no type specifier");
	/*
	TODO: consider delaying attribute parsing to declarator(),
	so we can tell the difference between the start of an
	attribute and an array declarator.
	*/
	attr(s, NULL, 0);

	if (attrp && t && t->kind == TYPEUNION && attrp->kind & ATTRTRANSPARENT)
		t->prop |= PROPTRANSPARENT;
	if (attrp && t && t->kind == TYPEENUM && attrp->kind & ATTRPACKED)
		packenumtype(t);
	return (struct qualtype){t, tq, typeofexpr};
}

/* 6.7.6 Declarators */
static struct decl *parameter(struct scope *);

static bool
istypename(struct scope *s, const char *name)
{
	struct decl *d;

	d = scopegetdecl(s, name, 1);
	return d && d->kind == DECLTYPE;
}

/*
When parsing a declarator, qualifiers for derived types are temporarily
stored in the `qual` field of the type itself (elsewhere this field
is used for the qualifiers of the base type). This is corrected in
declarator().
*/
static void
mergeattr(struct attr *dst, struct attr *src)
{
	if (!dst || !src)
		return;
	dst->kind |= src->kind;
	if (src->align > dst->align)
		dst->align = src->align;
	if (src->section)
		dst->section = src->section;
	if (src->alias)
		dst->alias = src->alias;
	if (src->cleanup)
		dst->cleanup = src->cleanup;
}

static void
declaratortypes(struct scope *s, struct list *result, char **name, int *align, struct scope **funcscope, bool allowabstract, struct attr *attrout)
{
	struct list *ptr;
	struct type *t;
	struct decl *d, **paramend;
	struct expr *e;
	struct attr a;
	enum typequal tq;
	int allowedattr;

	a = (struct attr){0};
	/* attributes may precede the '*' in a parenthesized declarator */
	while (tok.kind == T__ATTRIBUTE__)
		gnuattr(s, &a, 0);
	while (consume(TMUL)) {
		attr(s, &a, 0);
		while (tok.kind == T__ATTRIBUTE__)
			gnuattr(s, &a, 0);
		tq = QUALNONE;
		while (typequal(&tq))
			;
		t = mkpointertype(NULL, tq);
		listinsert(result, &t->link);
	}
	if (name)
		*name = NULL;
	/* cproc-linux: attributes may appear between '*' and the identifier,
	 * e.g. void * __attribute__((section(".x"))) name; those attach to
	 * the declared object in kernel macros. */
	while (tok.kind == T__ATTRIBUTE__)
		gnuattr(s, &a, 0);
	ptr = result->next;
	switch (tok.kind) {
	case TLPAREN:
		next();
		if (allowabstract) {
			switch (tok.kind) {
			case TMUL:
			case TLPAREN:
			case T__ATTRIBUTE__:
				break;
			default:
				if (tok.kind >= TIDENT && !istypename(s, tokenstr(tok.kind)))
					break;
				goto func;
			}
		}
		declaratortypes(s, result, name, align, funcscope, allowabstract, attrout);
		expect(TRPAREN, "after parenthesized declarator");
		allowedattr = -1;
		break;
	default:
		if (tok.kind >= TIDENT) {
			if (!name)
				error(&tok.loc, "identifier not allowed in abstract declarator");
			*name = tokenstr(tok.kind);
			next();
		} else if (!allowabstract) {
			error(&tok.loc, "expected '(' or identifier");
		}
		/*
		the aligned attribute is used in the definition of
		max_align_t from gcc/clang (used with glibc),
		dragonflybsd, freebsd, and openbsd
		*/
		allowedattr = align ? (ATTRALIGNED | ATTRCLEANUP | ATTRSECTION |
		                       ATTRWEAK | ATTRALIAS | ATTRUSED |
		                       ATTRUNUSED | ATTRNOINLINE |
		                       ATTRALWAYSINLINE | ATTRGNUINLINE |
		                       ATTRNORETURN | ATTRCOLD | ATTRHIDDEN |
		                       ATTRTRANSPARENT | ATTRPACKED) : 0;
	}
	for (;;) {
		switch (tok.kind) {
		case TLPAREN:  /* function declarator */
			next();
		func:
			t = mktype(TYPEFUNC, 0);
			t->qual = QUALNONE;
			t->u.func.isvararg = false;
			t->u.func.noproto = false;
			t->u.func.params = NULL;
			t->u.func.nparam = 0;
			paramend = &t->u.func.params;
			s = mkscope(s);
			d = NULL;
			do {
				if (consume(TELLIPSIS)) {
					t->u.func.isvararg = true;
					break;
				}
				if (tok.kind == TRPAREN)
					break;
				d = parameter(s);
				if (d->name)
					scopeputdecl(s, d);
				*paramend = d;
				paramend = &d->next;
				++t->u.func.nparam;
			} while (consume(TCOMMA));
			expect(TRPAREN, "to close function declarator");
			if (funcscope && ptr->prev == result) {
				/* we may need to re-open the scope later if this is a function definition */
				*funcscope = s;
				s = s->parent;
			} else {
				s = delscope(s);
			}
			if (t->u.func.nparam == 1 && !t->u.func.isvararg && d->type->kind == TYPEVOID && !d->name) {
				t->u.func.params = NULL;
				t->u.func.nparam = 0;
			} else if (t->u.func.nparam == 0 && !t->u.func.isvararg && stdc11) {
				/* Pre-C23 empty parameter list: no prototype. */
				t->u.func.noproto = true;
			}
			listinsert(ptr->prev, &t->link);
			allowedattr = 0;
			break;
		case TLBRACK:  /* array declarator */
			if (allowedattr != -1 && attr(s, &a, allowedattr))
				goto attr;
			next();
			t = mkarraytype(NULL, QUALNONE, 0);
			while (consume(TSTATIC) || typequal(&t->u.array.ptrqual))
				;
			if (tok.kind == TMUL && peek(TRBRACK)) {
				t->prop |= PROPVM;
				t->incomplete = false;
			} else if (!consume(TRBRACK)) {
				e = assignexpr(s);
				if (e->type->kind == TYPEINT128)
					error(&tok.loc, "array length cannot have __int128 type");
				if (!(e->type->prop & PROPINT))
					error(&tok.loc, "array length expression must have integer type");
				t->u.array.length = e;
				t->incomplete = false;
				expect(TRBRACK, "after array length");
			}
			listinsert(ptr->prev, &t->link);
			/*
			An aligned attribute after an array declarator
			applies to the array object itself (as in gcc):
			allow it here, as after the identifier above.
			*/
			allowedattr = align ? (ATTRALIGNED | ATTRCLEANUP | ATTRSECTION |
			                       ATTRWEAK | ATTRALIAS | ATTRUSED |
			                       ATTRUNUSED | ATTRNOINLINE |
			                       ATTRALWAYSINLINE | ATTRGNUINLINE |
			                       ATTRNORETURN | ATTRCOLD | ATTRHIDDEN |
			                       ATTRTRANSPARENT | ATTRPACKED) : 0;
			break;
		case T__ATTRIBUTE__:
			if (allowedattr == -1)
				error(&tok.loc, "attribute not allowed after parenthesized declarator");
			gnuattr(s, &a, allowedattr);
		attr:
			/*
			Attribute applies to the identifier if ptr->prev == result,
			otherwise to the derived type in ptr->prev. An aligned
			attribute after an array declarator applies to the array
			object, so record it in *align in that case too.
			*/
			if (ptr->prev == result ||
			    (listelement(ptr->prev, struct type, link))->kind == TYPEARRAY) {
				if (align && a.kind & ATTRALIGNED && a.align > *align)
					*align = a.align;
			}
			break;
		default:
			mergeattr(attrout, &a);
			return;
		}
	}
}

static struct qualtype
declarator(struct scope *s, struct qualtype base, char **name, int *align, struct scope **funcscope, bool allowabstract, struct attr *attrout)
{
	struct type *t;
	enum typequal tq;
	struct expr *e;
	struct list result = {&result, &result}, *l, *prev;

	if (funcscope)
		*funcscope = NULL;
	declaratortypes(s, &result, name, align, funcscope, allowabstract, attrout);
	for (l = result.prev; l != &result; l = prev) {
		prev = l->prev;
		t = listelement(l, struct type, link);
		tq = t->qual;
		t->base = base.type;
		t->qual = base.qual;
		t->prop |= base.type->prop & PROPVM;
		switch (t->kind) {
		case TYPEFUNC:
			if (base.type->kind == TYPEFUNC)
				error(&tok.loc, "function declarator specifies function return type");
			if (base.type->kind == TYPEARRAY)
				error(&tok.loc, "function declarator specifies array return type");
			break;
		case TYPEARRAY:
			if (base.type->incomplete)
				error(&tok.loc, "array element has incomplete type");
			if (base.type->kind == TYPEFUNC)
				error(&tok.loc, "array element has function type");
			if (t->u.array.ptrqual) {
				/* TODO: check if we are in a function prototype
				if (?)
					error(&tok.loc, "array type has qualifiers outside of a function prototype");
				*/
				if (prev != &result)
					error(&tok.loc, "nested array type has qualifiers");
			}
			t->align = base.type->align;
			t->size = 0;
			if (t->u.array.length) {
				e = eval(t->u.array.length);
				if (e->kind == EXPRCONST) {
					if (e->type->u.arith.issigned && e->u.constant.u >> 63)
						error(&tok.loc, "array length must be non-negative");
					if (base.type->size && e->u.constant.u > ULLONG_MAX / base.type->size)
						error(&tok.loc, "array length is too large");
					t->size = base.type->size * e->u.constant.u;
				} else {
					t->prop |= PROPVM;
					t->u.array.length = e;
					t->u.array.size = NULL;
				}
			}
			break;
		}
		base.type = t;
		base.qual = tq;
	}

	return base;
}

static struct decl *
parameter(struct scope *s)
{
	struct decl *d;
	char *name;
	struct qualtype t;
	enum storageclass sc;

	attr(s, NULL, 0);
	t = declspecs(s, &sc, NULL, NULL, NULL);
	if (!t.type)
		error(&tok.loc, "no type in parameter declaration");
	if (sc && sc != SCREGISTER)
		error(&tok.loc, "parameter declaration has invalid storage-class specifier");
	t = declarator(s, t, &name, NULL, NULL, true, NULL);
	t.type = typeadjust(t.type, &t.qual);
	d = mkdecl(name, DECLOBJECT, t.type, t.qual, LINKNONE);
	d->u.obj.storage = SDAUTO;
	return d;
}

static void
addmember(struct structbuilder *b, struct qualtype mt, char *name, int align, unsigned long long width)
{
	struct type *t = b->type;
	struct member *m;
	size_t end;

	/* cproc-linux: GNU C allows a flexible array member followed by
	 * further members (used by struct bpf_empty_prog_array etc). */
	if (mt.type->incomplete) {
		if (mt.type->kind != TYPEARRAY)
			error(&tok.loc, "struct member '%s' has incomplete type", name);
		t->prop |= PROPFLEX;
	}
	if (mt.type->prop & PROPFLEX) {
		/*
		ISO C doesn't allow structures with members containing
		FAMs, but allow it as an extension
		*/
		t->prop |= PROPFLEX;
	}
	if (mt.type->kind == TYPEFUNC)
		error(&tok.loc, "struct member '%s' has function type", name);
	if (mt.type->prop & PROPVM)
		error(&tok.loc, "struct member '%s' has variably modified type", name);
	assert(mt.type->align > 0);
	if (name || width == -1) {
		m = xalloc(sizeof(*m));
		m->type = mt.type;
		m->qual = mt.qual;
		m->name = name;
		m->reqalign = align;
		m->width = width;
		m->isbitfield = width != -1;
		m->next = NULL;
		*b->last = m;
		b->last = &m->next;
	} else {
		m = NULL;
	}
	if (width == -1) {
		m->bits.before = 0;
		m->bits.after = 0;
		if (b->pack)
			align = align ? align : 1;
		else if (align < mt.type->align)
			align = mt.type->align;
		if (t->kind == TYPESTRUCT) {
			m->offset = ALIGNUP(t->size, align);
			t->size = m->offset + mt.type->size;
		} else {
			m->offset = 0;
			if (t->size < mt.type->size)
				t->size = mt.type->size;
		}
		b->bits = 0;
	} else {  /* bit-field */
		if (!(mt.type->prop & PROPINT))
			error(&tok.loc, "bit-field '%s' has invalid type", name);
		if (align)
			error(&tok.loc, "alignment specified for bit-field '%s'", name);
		if (!width && name)
			error(&tok.loc, "bit-field '%s' with zero width must not have declarator", name);
		if (width > mt.type->u.arith.width)
			error(&tok.loc, "bit-field '%s' exceeds width of underlying type", name);
		/* cproc-linux: packed struct bit-fields keep their minimal
		 * underlying-unit layout but contribute alignment 1. */
		align = b->pack ? 1 : mt.type->align;
		if (t->kind == TYPESTRUCT) {
			/* calculate end of the storage-unit for this bit-field */
			end = ALIGNUP(t->size, mt.type->size);
			if (!width || width > (end - t->size) * 8 + b->bits) {
				/* no room, allocate a new storage-unit */
				t->size = end;
				b->bits = 0;
			}
			if (m) {
				m->offset = ALIGNDOWN(t->size - !!b->bits, mt.type->size);
				m->bits.before = (t->size - m->offset) * 8 - b->bits;
				m->bits.after = mt.type->size * 8 - width - m->bits.before;
			}
			t->size += (width - b->bits + 7) / 8;
			b->bits = (b->bits - width) % 8;
		} else if (m) {
			m->offset = 0;
			m->bits.before = 0;
			m->bits.after = mt.type->size * 8 - width;
			if (t->size < mt.type->size)
				t->size = mt.type->size;
		}
	}
	if (m && t->align < align)
		t->align = align;
}

/* Recompute member offsets after a trailing __attribute__((packed)) on a
 * struct/union definition (attributes after '}' are seen only after the
 * body was parsed with natural alignment). */
static void
repackstruct(struct type *t)
{
	struct member *m;
	unsigned long long end;
	unsigned bits = 0;

	t->size = 0;
	t->align = 1;
	for (m = t->u.structunion.members; m; m = m->next) {
		struct type *mt = m->type;
		if (!m->isbitfield) {
			int al = m->reqalign ? m->reqalign : 1;
			if (t->kind == TYPESTRUCT) {
				m->offset = ALIGNUP(t->size, al);
				t->size = m->offset + mt->size;
			} else {
				m->offset = 0;
				if (t->size < mt->size)
					t->size = mt->size;
			}
			if (t->align < al)
				t->align = al;
		} else {
			unsigned long long width = m->width;
			int al = 1;
			if (t->kind == TYPESTRUCT) {
				end = ALIGNUP(t->size, mt->size);
				if (!width || width > (end - t->size) * 8 + bits) {
					t->size = end;
					bits = 0;
				}
				m->offset = ALIGNDOWN(t->size - !!bits, mt->size);
				m->bits.before = (t->size - m->offset) * 8 - bits;
				m->bits.after = mt->size * 8 - width - m->bits.before;
				t->size += (width - bits + 7) / 8;
				bits = (bits - width) % 8;
			} else {
				m->offset = 0;
				m->bits.before = 0;
				m->bits.after = mt->size * 8 - width;
				if (t->size < mt->size)
					t->size = mt->size;
			}
			if (t->align < al)
				t->align = al;
		}
	}
}

static bool
staticassert(struct scope *s)
{
	struct stringlit msg;
	unsigned long long c;

	if (!consume(TSTATIC_ASSERT))
		return false;
	expect(TLPAREN, "after static_assert");
	c = intconstexpr(s, true);
	if (consume(TCOMMA)) {
		tokencheck(&tok, TSTRINGLIT, "after static assertion expression");
		stringconcat(&msg, true);
		if (!c)
			error(&tok.loc, "static assertion failed: %.*s", (int)(msg.size - 1), (char *)msg.data);
	} else if (!c) {
		error(&tok.loc, "static assertion failed");
	}
	expect(TRPAREN, "after static assertion");
	expect(TSEMICOLON, "after static assertion");
	return true;
}

static void
structdecl(struct scope *s, struct structbuilder *b)
{
	struct qualtype base, mt;
	struct attr a, baseattr;
	char *name;
	unsigned long long width;
	int align, basealign;

	if (staticassert(s))
		return;
	if (consume(TSEMICOLON))
		return;
	a = (struct attr){0};
	attr(s, &a, 0);
	base = declspecs(s, NULL, NULL, &align, &a);
	if (!base.type)
		error(&tok.loc, "no type in struct member declaration");
	baseattr = a;
	basealign = align;
	if ((a.kind & ATTRALIGNED) && a.align > basealign)
		basealign = a.align;
	if (tok.kind == TSEMICOLON) {
		/* GNU/MS extension (-fms-extensions): an anonymous member may
		 * name a tagged struct/union, e.g. "struct tag;".  It behaves
		 * like an unnamed C11 anonymous member for member lookup. */
		if (base.type->kind != TYPESTRUCT && base.type->kind != TYPEUNION)
			error(&tok.loc, "struct declaration must declare at least one member");
		next();
		addmember(b, base, NULL, basealign, -1);
		return;
	}
	for (;;) {
		if (consume(TCOLON)) {
			width = intconstexpr(s, false);
			addmember(b, base, NULL, 0, width);
		} else {
			align = basealign;
			a = baseattr;
			mt = declarator(s, base, &name, &align, NULL, false, &a);
			if ((a.kind & ATTRALIGNED) && a.align > align)
				align = a.align;
			width = consume(TCOLON) ? intconstexpr(s, false) : -1;
			addmember(b, mt, name, align, width);
		}
		if (tok.kind == TSEMICOLON)
			break;
		expect(TCOMMA, "or ';' after declarator");
	}
	next();
}

/* 6.7.7 Type names */
struct type *
typename(struct scope *s, enum typequal *tq, struct expr **toeval)
{
	struct qualtype t;

	t = declspecs(s, NULL, NULL, NULL, NULL);
	if (t.type) {
		t = declarator(s, t, NULL, NULL, NULL, true, NULL);
		if (tq)
			*tq |= t.qual;
		if (toeval)
			*toeval = t.expr;
	}
	return t.type;
}

static enum linkage
getlinkage(enum declkind kind, enum storageclass sc, struct decl *prior, bool filescope)
{
	if (sc & SCSTATIC)
		return filescope ? LINKINTERN : LINKNONE;
	if (sc & SCEXTERN || kind == DECLFUNC)
		return prior ? prior->linkage : LINKEXTERN;
	return filescope ? LINKEXTERN : LINKNONE;
}

static struct decl *
declcommon(struct scope *s, enum declkind kind, char *name, char *asmname, struct type *t, enum typequal tq, enum storageclass sc, struct decl *prior)
{
	struct decl *d;
	enum linkage linkage;
	const char *kindstr = kind == DECLFUNC ? "function" : "object";

	if (prior) {
		if (prior->linkage == LINKNONE)
			error(&tok.loc, "%s '%s' with no linkage redeclared", kindstr, name);
		linkage = getlinkage(kind, sc, prior, s == &filescope);
		if (prior->linkage != linkage)
			error(&tok.loc, "%s '%s' redeclared with different linkage", kindstr, name);
		if (!typecompatible(t, prior->type) || tq != prior->qual)
			error(&tok.loc, "%s '%s' redeclared with incompatible type", kindstr, name);
		if (asmname) {
			if (prior->asmname && strcmp(prior->asmname, asmname) != 0)
				error(&tok.loc, "%s '%s' redeclared with different assembler name", kindstr, name);
			/* GCC lets a later declaration attach an asm label to a
			 * previously unlabelled declaration (glibc __REDIRECT). */
			if (!prior->asmname)
				prior->asmname = asmname;
		}
		prior->type = typecomposite(t, prior->type);
		return prior;
	}
	if (s->parent)
		prior = scopegetdecl(s->parent, name, true);
	linkage = getlinkage(kind, sc, prior, s == &filescope);
	if (linkage != LINKNONE && s->parent) {
		/* XXX: should maintain map of identifiers with linkage to their declaration, and use that */
		if (s->parent != &filescope)
			prior = scopegetdecl(&filescope, name, false);
		if (prior && prior->linkage != LINKNONE) {
			if (prior->kind != kind)
				error(&tok.loc, "'%s' redeclared with different kind", name);
			if (prior->linkage != linkage)
				error(&tok.loc, "%s '%s' redeclared with different linkage", kindstr, name);
			if (!typecompatible(t, prior->type) || tq != prior->qual)
				error(&tok.loc, "%s '%s' redeclared with incompatible type", kindstr, name);
			if (!asmname)
				asmname = prior->asmname;
			else if (prior->asmname && strcmp(prior->asmname, asmname) != 0)
				error(&tok.loc, "%s '%s' redeclared with different assembler name", kindstr, name);
			else if (!prior->asmname)
				prior->asmname = asmname;
			t = typecomposite(t, prior->type);
		}
	}
	d = mkdecl(name, kind, t, tq, linkage);
	d->asmname = asmname;
	scopeputdecl(s, d);
	return d;
}

static void
defineobj(struct decl *d, struct init *init, bool hasinit, struct func *f)
{
	if (d->type->incomplete)
		error(&tok.loc, "object '%s' has incomplete type", d->name);
	if (d->u.obj.align < d->type->align)
		d->u.obj.align = d->type->align;
	if (d->u.obj.storage == SDAUTO)
		funcinit(f, d, init, hasinit);
	else
		emitdata(d, init);
	d->defined = true;
}

struct deferreddef {
	struct decl *d;
	struct deferreddef *next;
};
static struct deferreddef *deferreddefs, **deferredtail = &deferreddefs;

static void
dt_push(struct decl *d)
{
	struct deferreddef *e = xmalloc(sizeof *e);

	e->d = d;
	e->next = NULL;
	*deferredtail = e;
	deferredtail = &e->next;
}

void
emitdeferredfuncs(void)
{
	struct deferreddef *e;
	struct token savedtok, *toks;
	struct type *t;
	struct decl *p;
	struct scope *s;
	struct func *f;
	size_t n, mark;
	bool rec;

	for (e = deferreddefs; e; e = e->next) {
		struct decl *d = e->d;

		toks = d->u.func.replaytoks;
		n = d->u.func.nreplaytoks;
		t = d->u.func.bodytype;
		if (!toks || !n || toks[0].kind != TLBRACE)
			error(&tok.loc, "internal error: bad deferred body for '%s'", d->name);
		s = mkscope(&filescope);
		for (p = t->u.func.params; p; p = p->next) {
			p->value = NULL;
			p->u.obj.modified = false;
			p->u.obj.addrtaken = false;
			p->u.obj.asmoutmodified = false;
			p->u.obj.constinit_valid = false;
			p->u.obj.constsym = NULL;
			p->u.obj.constoff = 0;
			p->u.obj.inlsubst = NULL;
			if (p->name)
				scopeputdecl(s, p);
		}
		f = mkfunc(d, d->name, t, s);
		curfunc = f;
		savedtok = tok;
		mark = pp_ctxmark();
		rec = pp_record_pause();
		pp_pushtokens(toks + 1, n - 1);
		tok = toks[0];
		stmt(f, s);
		if (tok.kind != TSTOP)
			error(&savedtok.loc, "deferred body of '%s' overran its tokens", d->name);
		pp_ctxrewind(mark);
		tok = savedtok;
		pp_record_resume(rec);
		curfunc = f;
		asmimmcheck(f);
		curfunc = NULL;
		if (d->u.func.isnoreturn)
			funchlt(f);
		emitfunc(f, d->linkage == LINKEXTERN);
		s = delscope(s);
		delfunc(f);
		d->defined = true;
	}
}

bool
decl(struct scope *s, struct func *f)
{
	struct qualtype base, qt;
	struct type *t;
	enum typequal tq;
	enum storageclass sc;
	enum funcspec fs;
	struct attr a;
	struct init *init, *autoinit = NULL;
	bool hasinit;
	char *name, *asmname, *regname;
	int allowfunc = !f;
	struct decl *d, *prior;
	enum declkind kind;
	struct scope *funcscope;
	int align, basealign;
	bool wasreg = false;

	if (staticassert(s))
		return true;
	if (consume(TSEMICOLON))
		return true;
	/* GNU local label declaration: __label__ a, b; labels are scoped to
	 * the enclosing block/statement expression. */
	if (tok.kind >= TIDENT && strcmp(tokenstr(tok.kind), "__label__") == 0) {
		next();
		for (;;) {
			name = expect(TIDENT, "for __label__ declaration");
			declarelabel(f, s, name);
			if (!consume(TCOMMA))
				break;
		}
		expect(TSEMICOLON, "after __label__ declaration");
		return true;
	}
	if (tok.kind == T__ASM__) {
		if (!f) {
			parseasm(s, true);
			return true;
		}
		return false; /* inline asm statement: let stmt() handle it */
	}
	a = (struct attr){0};
	if (attr(s, &a, 0) && consume(TSEMICOLON))
		return true;
	base = declspecs(s, &sc, &fs, &align, &a);
	if (!base.type)
		return false;
	struct attr baseattr = a;
	basealign = align;
	if ((a.kind & ATTRALIGNED) && a.align > basealign)
		basealign = a.align;
	if (f) {
		if (sc == SCTHREADLOCAL)
			error(&tok.loc, "block scope declaration containing 'thread_local' must contain 'static' or 'extern'");
	} else {
		/* 6.9p2 */
		if (sc & SCAUTO)
			error(&tok.loc, "external declaration must not contain 'auto'");
		/* cproc-linux: GNU global register variables (e.g. x86
		 * current_stack_pointer asm("rsp")) are treated as pure
		 * declarations; their asm label names a register, not a symbol. */
		if (sc & SCREGISTER) {
			wasreg = true;
			sc &= ~SCREGISTER;
			sc |= SCEXTERN;
		}
	}
	if (consume(TSEMICOLON)) {
		/* XXX 6.7p2 error unless in function parameter/struct/union, or tag/enum members are declared */
		return true;
	}
	for (;;) {
		/*
		Pass &align so an aligned attribute after the declarator
		(identifier or array suffix) is recorded for the object,
		as struct members already do; typedefs and functions
		reject a nonzero align below.
		*/
		align = basealign;
		a = baseattr;
		qt = declarator(s, base, &name, &align, &funcscope, false, &a);
		if ((a.kind & ATTRALIGNED) && a.align > align)
			align = a.align;
		t = qt.type;
		tq = qt.qual;
		regname = NULL;
		if (consume(T__ASM__)) {
			struct stringlit lit;

			expect(TLPAREN, "after __asm__");
			tokencheck(&tok, TSTRINGLIT, "after __asm__");
			stringconcat(&lit, true);
			asmname = lit.data;
			expect(TRPAREN, "after assembler name");
			if (wasreg) {
				regname = asmname;
				asmname = NULL;
			} else if (sc & SCREGISTER) {
				regname = asmname;
			}
			allowfunc = 0;
		} else {
			asmname = NULL;
		}
		gnuattr(s, &a, 0);  /* appertains to identifier */
		if (base.type == &typeauto) {
			struct expr *ie;

			if (t != &typeauto)
				error(&tok.loc, "__auto_type cannot be used with a derived declarator");
			if (!f)
				error(&tok.loc, "__auto_type object must have automatic storage duration");
			if (tok.kind != TASSIGN)
				error(&tok.loc, "__auto_type object must have an initializer");
			next();
			ie = assignexpr(s);
			t = ie->type;
			qt.type = t;
			if (t->incomplete)
				error(&tok.loc, "__auto_type initializer has incomplete type");
			if (t->kind != TYPESTRUCT && t->kind != TYPEUNION)
				ie = exprassign(ie, t);
			autoinit = mkinit(0, t->size, (struct bitfield){0}, ie);
		}
		kind = sc & SCTYPEDEF ? DECLTYPE : t->kind == TYPEFUNC ? DECLFUNC : DECLOBJECT;
		prior = scopegetdecl(s, name, false);
		if (prior && prior->kind != kind)
			error(&tok.loc, "'%s' redeclared with different kind", name);
		switch (kind) {
		case DECLTYPE:
			if (a.kind & ATTRTRANSPARENT && t->kind == TYPEUNION)
				t->prop |= PROPTRANSPARENT;
			if (align && align != t->align) {
				/* GNU aligned on a typedef applies to the alias,
				 * not to the shared underlying type.  Size is
				 * unchanged (GCC _Alignof(T) changes, sizeof(T)
				 * does not). */
				struct type *nt = xalloc(sizeof *nt);
				*nt = *t;
				nt->align = align;
				nt->origin = t->origin ? t->origin : t;
				t = nt;
				qt.type = nt;
			}
			if (asmname)
				error(&tok.loc, "typedef '%s' declared with assembler label", name);
			if (!prior)
				scopeputdecl(s, mkdecl(name, DECLTYPE, t, tq, LINKNONE));
			else if (!typesame(prior->type, t) || prior->qual != tq)
				error(&tok.loc, "typedef '%s' redefined with different type", name);
			break;
		case DECLOBJECT:
			d = declcommon(s, kind, name, asmname, t, tq, sc, prior);
			if (regname)
				d->regname = regname;
			if (a.kind & ATTRCLEANUP) {
				struct decl *cf;
				struct cleanup *c;
				if (!f || (d->linkage != LINKNONE && d->linkage != LINKEXTERN) ||
				    (sc & (SCSTATIC | SCEXTERN | SCTHREADLOCAL)))
					error(&tok.loc, "cleanup attribute requires automatic storage");
				cf = scopegetdecl(s, a.cleanup, true);
				if (!cf || cf->kind != DECLFUNC)
					error(&tok.loc, "cleanup function '%s' not declared", a.cleanup);
				d->cleanupfn = cf;
				c = xalloc(sizeof(*c));
				c->decl = d;
				c->next = s->cleanups;
				s->cleanups = c;
			}
			if (a.kind & ATTRALIGNED && a.align > d->u.obj.align)
				d->u.obj.align = a.align;
			if (d->u.obj.align < align)
				d->u.obj.align = align;
			if (a.section)
				d->section = a.section;
			if (a.kind & ATTRWEAK)
				d->weak = true;
			if (a.kind & ATTRHIDDEN)
				d->hidden = true;
			if (a.kind & ATTRUSED)
				d->used = true;
			/* cproc-linux: QBE has no declaration for an undefined
			 * extern symbol, so weak/hidden attributes on an extern
			 * declaration (e.g. musl's weak hidden _DYNAMIC) were lost
			 * and the assembler emitted a strong undefined reference.
			 * Emit the assembler weak/hidden directives directly. */
			if (!f && d->weak && d->linkage == LINKEXTERN && !d->defined) {
				const char *sym = d->asmname ? d->asmname : d->name;
				size_t sl = strlen(sym), bl = 2 * sl + 32;
				char *raw = xmalloc(bl);
				int rn = 0;
				rn += snprintf(raw + rn, bl - (size_t)rn, ".weak %s\n", sym);
				if (d->hidden && rn > 0 && (size_t)rn < bl)
					rn += snprintf(raw + rn, bl - (size_t)rn, ".hidden %s\n", sym);
				if (rn > 0 && (size_t)rn < bl)
					emitrawasm(raw, (size_t)rn);
				free(raw);
			}
			if (a.alias) {
				d->aliasname = a.alias;
				if (!f)
					emitalias(d);
			}
			if (d->linkage == LINKNONE && !(sc & SCSTATIC)) {
				d->u.obj.storage = SDAUTO;
			} else {
				d->u.obj.storage = sc & SCTHREADLOCAL ? SDTHREAD : SDSTATIC;
				if (t->prop & PROPVM)
					error(&tok.loc, "object '%s' with %s storage duration cannot have variably modified type", name, d->u.obj.storage == SDSTATIC ? "static" : "thread");
				d->value = mkglobal(d);
			}

			if (base.expr)
				funcexpr(f, base.expr);
			init = NULL;
			hasinit = false;
			if (autoinit) {
				init = autoinit;
				autoinit = NULL;
				hasinit = true;
			} else if (consume(TASSIGN)) {
				if (f && d->linkage != LINKNONE)
					error(&tok.loc, "object '%s' with block scope and %s linkage cannot have initializer", name, d->linkage == LINKEXTERN ? "external" : "internal");
				if (d->defined)
					error(&tok.loc, "object '%s' redefined", name);
				if (f && d->u.obj.storage == SDAUTO && !d->type->incomplete)
					funcprealloc(f, d);
				init = parseinit(s, d->type);
				hasinit = true;
			} else if (sc & SCEXTERN) {
				break;
			} else if (d->linkage != LINKNONE && d->u.obj.storage == SDSTATIC) {
				if (!d->defined && !d->tentative) {
					d->tentative = true;
					*tentativedefnsend = d;
					tentativedefnsend = &d->next;
				}
				break;
			}
			defineobj(d, init, hasinit, f);
			break;
		case DECLFUNC:
			/* GNU __function_aligned is accepted; QBE handles
			 * function alignment defaults for exported symbols. */
			(void)align;
			if (f && sc && sc != SCEXTERN)  /* 6.7.1p7 */
				error(&tok.loc, "function '%s' with block scope may only have storage class 'extern'", name);
			d = declcommon(s, kind, name, asmname, t, tq, sc, prior);
			d->value = mkglobal(d);
			if (a.section)
				d->section = a.section;
			if (a.kind & ATTRWEAK)
				d->weak = true;
			if (a.kind & ATTRHIDDEN)
				d->hidden = true;
			if (a.kind & ATTRUSED)
				d->used = true;
			if (a.kind & ATTRNOINLINE)
				d->u.func.noinlineattr = true;
			if (a.kind & ATTRALWAYSINLINE) {
				fs |= FUNCINLINE;
				d->u.func.alwaysinline = true;
			}
			if (fs & FUNCINLINE)
				d->u.func.inlinefn = true;
			if (a.alias) {
				d->aliasname = a.alias;
				if (!f)
					emitalias(d);
			}
			if (a.kind & ATTRGNUINLINE) {
				fs |= FUNCINLINE;
				d->u.func.gnuinline = true;
			}
			d->u.func.inlinedefn = d->linkage == LINKEXTERN && (fs & FUNCINLINE) && !(sc & SCEXTERN) && (!prior || prior->u.func.inlinedefn);
			/* Inline-only definitions (static inline, gnu_inline extern inline,
			 * or a C99 inline definition not preceded by an extern declaration)
			 * are local copies emitted only if referenced.  A plain inline
			 * definition preceded by an extern declaration is an ordinary
			 * external definition (e.g. cyc2ns_read_begin in tsc.c). */
			d->u.func.inlineonly = (fs & FUNCINLINE) &&
				(d->linkage == LINKINTERN || (sc & SCEXTERN) || d->u.func.inlinedefn);
			d->u.func.isnoreturn = fs & FUNCNORETURN || a.kind & ATTRNORETURN;
			if (tok.kind == TLBRACE) {
				if (!allowfunc)
					error(&tok.loc, "function definition not allowed");
				if (d->defined)
					error(&tok.loc, "function '%s' redefined", name);
				/* re-open scope from function declarator */
				assert(funcscope);
				s = funcscope;
				f = mkfunc(d, name, t, s);
				curfunc = f;
				pp_record_begin();
				stmt(f, s);
				{
					struct token *btoks;
					size_t nbtoks;

					btoks = pp_record_end(&nbtoks);
					if (fs & FUNCINLINE) {
						d->u.func.bodytoks = btoks;
						d->u.func.nbodytoks = nbtoks;
						funcnoteinline(f);
					} else if (d->u.func.deferbody) {
						d->u.func.replaytoks = btoks;
						d->u.func.nreplaytoks = nbtoks;
						d->u.func.bodytype = t;
						dt_push(d);
						d->defined = true;
						curfunc = NULL;
						s = delscope(s);
						delfunc(f);
						/* The body will be parsed again from
						 * the recorded tokens; uses noted for
						 * this first pass are stale. */
						asmimmpurge();
						return true;
					} else {
						free(btoks);
					}
				}
				/* cproc-linux: reject asm "i" operands that were
				 * folded from a local that the body later mutates.
				 * Runs while curfunc is still set so that the
				 * diagnostic is attached to this body (and dropped
				 * with an unused inline-only definition). */
				asmimmcheck(f);
				curfunc = NULL;
				if (d->u.func.isnoreturn)
					funchlt(f);
				/* cproc-linux: emit inline-only definitions conditionally
				 * (as local copies) if referenced anywhere in this TU. */
				emitfunc(f, d->linkage == LINKEXTERN);
				s = delscope(s);
				delfunc(f);
				d->defined = true;
				return true;
			} else if (funcscope) {
				delscope(funcscope);
			}
			break;
		}
		if (consume(TSEMICOLON))
			return true;
		expect(TCOMMA, "or ';' after declarator");
		allowfunc = 0;
	}
}

struct decl *
stringdecl(struct expr *expr)
{
	static struct map strings;
	struct mapkey key;
	struct decl *d;
	size_t i;

	if (!strings.len)
		mapinit(&strings, 64);
	assert(expr->kind == EXPRSTRING);
	mapkey(&key, expr->u.string.data, expr->u.string.size);
	if (mapput(&strings, &key, &i)) {
		d = mkdecl("string", DECLOBJECT, expr->type, QUALNONE, LINKNONE);
		markstringdecl(d);
		d->value = mkglobal(d);
		emitdata(d, mkinit(0, expr->type->size, (struct bitfield){0}, expr));
		strings.vals[i].p = d;
	} else {
		d = strings.vals[i].p;
	}
	return d;
}

void
emittentativedefns(void)
{
	struct decl *d;

	for (d = tentativedefns; d; d = d->next) {
		if (!d->defined)
			defineobj(d, NULL, false, NULL);
	}
}
