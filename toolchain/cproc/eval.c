#include <stdbool.h>
#include <stddef.h>
#include "util.h"
#include "cc.h"

enum {
	F = 1<<8,
	S = 2<<8
};

/* Integer bit-pattern decode of a double constant, via the union
 * member .u (no floating-point operation is emitted). These helpers
 * take the raw bits and are live in both host and CPROC_NO_FLOAT
 * builds. NaN decode choice (no contract: the original cast was
 * undefined behaviour, and NaN constants cannot arise under
 * CPROC_NO_FLOAT): mirror x86 -- signed result is the LLONG_MIN
 * bit pattern, unsigned result is 1ull<<63. Inf likewise uses that
 * pattern here, but callers error out on Inf before converting. */
static unsigned long long
f64magnitude(unsigned long long bits)
{
	unsigned long long exp, sig;
	int shift;

	exp = (bits >> 52) & 0x7ffull;
	if (exp == 0 || exp == 0x7ffull)
		return 0; /* subnormal/zero; Inf/NaN handled by callers */
	sig = (bits & 0x000fffffffffffffull) | (1ull << 52);
	shift = (int)exp - 1023 - 52;
	if (shift >= 0) {
		if (shift >= 64)
			return ~0ull;
		return sig << shift;
	}
	shift = -shift;
	if (shift >= 53)
		return 0;
	return sig >> shift;
}

static bool
f64signedoutofrange(unsigned long long bits)
{
	unsigned long long exp, mant;
	int e;

	exp = (bits >> 52) & 0x7ffull;
	mant = bits & 0x000fffffffffffffull;
	if (exp == 0x7ffull)
		return mant == 0; /* Inf errors, NaN does not */
	if (exp == 0)
		return false;
	e = (int)exp - 1023;
	if ((bits >> 63) == 0)
		return e >= 63;
	return e > 63 || (e == 63 && mant != 0);
}

static bool
f64unsignedoutofrange(unsigned long long bits)
{
	unsigned long long exp, mant;

	exp = (bits >> 52) & 0x7ffull;
	mant = bits & 0x000fffffffffffffull;
	if (exp == 0x7ffull)
		return mant == 0; /* Inf errors, NaN does not */
	if ((bits >> 63) != 0 && (exp != 0 || mant != 0))
		return true; /* strictly negative; negative zero is not < 0 */
	if (exp == 0)
		return false;
	return (int)exp - 1023 >= 64;
}

static unsigned long long
f64tou64(unsigned long long bits)
{
	if (((bits >> 52) & 0x7ffull) == 0x7ffull)
		return 1ull << 63; /* NaN/Inf: see choice above */
	return f64magnitude(bits);
}

static unsigned long long
f64toi64bits(unsigned long long bits)
{
	unsigned long long mag;

	if (((bits >> 52) & 0x7ffull) == 0x7ffull)
		return 1ull << 63; /* LLONG_MIN bit pattern */
	mag = f64magnitude(bits);
	if ((bits >> 63) != 0)
		return 0ull - mag;
	return mag;
}

/*
 * 128-bit constant arithmetic.  Written with two 64-bit words so the
 * compiler itself stays buildable by cproc (no host __int128 use).
 */
struct i128c {
	unsigned long long lo, hi;
};

static struct i128c
get128(struct expr *e)
{
	return (struct i128c){e->u.constant.u, e->consthi};
}

static void
put128(struct expr *e, struct i128c v)
{
	e->u.constant.u = v.lo;
	e->consthi = v.hi;
}

static bool
truth128(struct i128c v)
{
	return v.lo | v.hi;
}

static bool
consttruth(struct expr *e)
{
	return e->type->kind == TYPEINT128 ? truth128(get128(e)) : e->u.constant.u != 0;
}

static struct i128c
add128(struct i128c a, struct i128c b)
{
	struct i128c r;

	r.lo = a.lo + b.lo;
	r.hi = a.hi + b.hi + (r.lo < a.lo);
	return r;
}

static struct i128c
sub128(struct i128c a, struct i128c b)
{
	struct i128c r;

	r.lo = a.lo - b.lo;
	r.hi = a.hi - b.hi - (a.lo < b.lo);
	return r;
}

static struct i128c
neg128(struct i128c a)
{
	return sub128((struct i128c){0, 0}, a);
}

static struct i128c
mul128(struct i128c a, struct i128c b)
{
	unsigned long long al = a.lo & 0xffffffffull, ah = a.lo >> 32;
	unsigned long long bl = b.lo & 0xffffffffull, bh = b.lo >> 32;
	unsigned long long p0 = al * bl;
	unsigned long long p1 = al * bh;
	unsigned long long p2 = ah * bl;
	unsigned long long p3 = ah * bh;
	unsigned long long mid = (p0 >> 32) + (p1 & 0xffffffffull) + (p2 & 0xffffffffull);
	struct i128c r;

	r.lo = (p0 & 0xffffffffull) | (mid << 32);
	r.hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32) +
	       a.hi * b.lo + a.lo * b.hi;
	return r;
}

static struct i128c
shl128(struct i128c a, unsigned n)
{
	struct i128c r;

	if (n >= 128)
		return (struct i128c){0, 0};
	if (n == 0)
		return a;
	if (n < 64) {
		r.lo = a.lo << n;
		r.hi = a.hi << n | a.lo >> (64 - n);
	} else {
		r.lo = 0;
		r.hi = a.lo << (n - 64);
	}
	return r;
}

static struct i128c
shr128(struct i128c a, unsigned n, bool sign)
{
	struct i128c r;

	if (n >= 128)
		return sign && (long long)a.hi < 0 ? (struct i128c){~0ull, ~0ull} : (struct i128c){0, 0};
	if (n == 0)
		return a;
	if (n < 64) {
		r.lo = a.lo >> n | a.hi << (64 - n);
		r.hi = sign ? (unsigned long long)((long long)a.hi >> n) : a.hi >> n;
	} else {
		r.lo = sign ? (unsigned long long)((long long)a.hi >> (n - 64)) : a.hi >> (n - 64);
		r.hi = sign ? (unsigned long long)((long long)a.hi >> 63) : 0;
	}
	return r;
}

static int
cmp128(struct i128c a, struct i128c b, bool sign)
{
	unsigned long long ah = a.hi, bh = b.hi;

	if (sign) {
		ah ^= 1ull << 63;
		bh ^= 1ull << 63;
	}
	if (ah != bh)
		return ah < bh ? -1 : 1;
	if (a.lo != b.lo)
		return a.lo < b.lo ? -1 : 1;
	return 0;
}

static void
cast(struct expr *expr)
{
	struct type *t;
	unsigned long long m;

	t = expr->type;
	if (t->prop & PROPFLOAT) {
#ifndef CPROC_NO_FLOAT
		if (t->size == 4)
			expr->u.constant.f = (float)expr->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
	} else if (t->prop & PROPINT) {
		m = 1ull << t->u.arith.width - 1;
		expr->u.constant.u &= m | m - 1;
		if (t->u.arith.issigned)
			expr->u.constant.u = (expr->u.constant.u ^ m) - m;
	}
}

static void
unary(struct expr *expr, enum tokenkind op, struct expr *l)
{
	expr->kind = EXPRCONST;
	if (l->type->kind == TYPEINT128) {
		switch (op) {
		case TSUB: put128(expr, neg128(get128(l))); return;
		default: fatal("internal error; unknown unary expression");
		}
	}
	if (l->type->prop & PROPFLOAT)
		op |= F;
	switch (op) {
	case TSUB:      expr->u.constant.u = -l->u.constant.u; break;
	case TSUB|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.f = -l->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	default:
		fatal("internal error; unknown unary expression");
	}
	cast(expr);
}

static void
binary(struct expr *expr, enum tokenkind op, struct expr *l, struct expr *r)
{
	struct i128c a, b, v;
	bool sign;
	unsigned long long n;

	expr->kind = EXPRCONST;
	if (l->type->kind == TYPEINT128) {
		a = get128(l);
		b = get128(r);
		sign = l->type->u.arith.issigned;
		switch (op) {
		case TADD: v = add128(a, b); break;
		case TSUB: v = sub128(a, b); break;
		case TMUL: v = mul128(a, b); break;
		case TBAND: v = (struct i128c){a.lo & b.lo, a.hi & b.hi}; break;
		case TBOR:  v = (struct i128c){a.lo | b.lo, a.hi | b.hi}; break;
		case TXOR:  v = (struct i128c){a.lo ^ b.lo, a.hi ^ b.hi}; break;
		case TSHL: v = shl128(a, (unsigned)r->u.constant.u); break;
		case TSHR: v = shr128(a, (unsigned)r->u.constant.u, sign); break;
		case TLESS:    expr->u.constant.u = cmp128(a, b, sign) < 0; goto boolresult;
		case TGREATER: expr->u.constant.u = cmp128(a, b, sign) > 0; goto boolresult;
		case TLEQ:     expr->u.constant.u = cmp128(a, b, sign) <= 0; goto boolresult;
		case TGEQ:     expr->u.constant.u = cmp128(a, b, sign) >= 0; goto boolresult;
		case TEQL:     expr->u.constant.u = cmp128(a, b, sign) == 0; goto boolresult;
		case TNEQ:     expr->u.constant.u = cmp128(a, b, sign) != 0; goto boolresult;
		default:
			fatal("internal error; unimplemented 128-bit constant operation");
		}
		put128(expr, v);
		cast(expr);
		return;
	boolresult:
		expr->consthi = 0;
		cast(expr);
		return;
	}
	if (l->type->prop & PROPFLOAT)
		op |= F;
	else if (l->type->prop & PROPINT && l->type->u.arith.issigned)
		op |= S;
	switch (op) {
	case TMUL:
	case TMUL|S:     expr->u.constant.u = l->u.constant.u * r->u.constant.u; break;
	case TMUL|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.f = l->u.constant.f * r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TDIV:       expr->u.constant.u = l->u.constant.u / r->u.constant.u; break;
	case TDIV|S:     expr->u.constant.i = l->u.constant.i / r->u.constant.i; break;
	case TDIV|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.f = l->u.constant.f / r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TMOD:       expr->u.constant.u = l->u.constant.u % r->u.constant.u; break;
	case TMOD|S:     expr->u.constant.i = l->u.constant.i % r->u.constant.i; break;
	case TADD:
	case TADD|S:     expr->u.constant.u = l->u.constant.u + r->u.constant.u; break;
	case TADD|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.f = l->u.constant.f + r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TSUB:
	case TSUB|S:     expr->u.constant.u = l->u.constant.u - r->u.constant.u; break;
	case TSUB|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.f = l->u.constant.f - r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TSHL:
	case TSHL|S:     expr->u.constant.u = l->u.constant.u << (r->u.constant.u & 63); break;
	case TSHR:       expr->u.constant.u = l->u.constant.u >> (r->u.constant.u & 63); break;
	case TSHR|S:     expr->u.constant.i = l->u.constant.i >> (r->u.constant.u & 63); break;
	case TBAND:
	case TBAND|S:    expr->u.constant.u = l->u.constant.u & r->u.constant.u; break;
	case TBOR:
	case TBOR|S:     expr->u.constant.u = l->u.constant.u | r->u.constant.u; break;
	case TXOR:
	case TXOR|S:     expr->u.constant.u = l->u.constant.u ^ r->u.constant.u; break;
	case TLESS:      expr->u.constant.u = l->u.constant.u < r->u.constant.u; break;
	case TLESS|S:    expr->u.constant.u = l->u.constant.i < r->u.constant.i; break;
	case TLESS|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.u = l->u.constant.f < r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TGREATER:   expr->u.constant.u = l->u.constant.u > r->u.constant.u; break;
	case TGREATER|S: expr->u.constant.u = l->u.constant.i > r->u.constant.i; break;
	case TGREATER|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.u = l->u.constant.f > r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TLEQ:       expr->u.constant.u = l->u.constant.u <= r->u.constant.u; break;
	case TLEQ|S:     expr->u.constant.u = l->u.constant.i <= r->u.constant.i; break;
	case TLEQ|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.u = l->u.constant.f <= r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TGEQ:       expr->u.constant.u = l->u.constant.u >= r->u.constant.u; break;
	case TGEQ|S:     expr->u.constant.u = l->u.constant.i >= r->u.constant.i; break;
	case TGEQ|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.u = l->u.constant.f >= r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TEQL:
	case TEQL|S:     expr->u.constant.u = l->u.constant.u == r->u.constant.u; break;
	case TEQL|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.u = l->u.constant.f == r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	case TNEQ:
	case TNEQ|S:     expr->u.constant.u = l->u.constant.u != r->u.constant.u; break;
	case TNEQ|F:
#ifndef CPROC_NO_FLOAT
		expr->u.constant.u = l->u.constant.f != r->u.constant.f;
#else
		fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
		break;
	default:
		fatal("internal error; unknown binary expression");
	}
	cast(expr);
}

static bool evalcodegen;

/* Conservative check for side-effect-free expressions, used to fold
 * logical/bitwise idioms like "x && 0" and "flags & 0" whose result is
 * constant regardless of x. */
static bool
exprpure(struct expr *e)
{
	if (!e)
		return true;
	if (e->qual & QUALVOLATILE)
		return false;
	if (e->type && (e->type->qual & QUALVOLATILE))
		return false;
	switch (e->kind) {
	case EXPRCONST:
	case EXPRSTRING:
	case EXPRIDENT:
		return true;
	case EXPRTEMP:
		/* Statement expressions (subfn != NULL) carry arbitrary
		 * side effects; synthetic temps do not need folding. */
		return false;
	case EXPRCAST:
	case EXPRUNARY:
		return exprpure(e->base);
	case EXPRBINARY:
		return exprpure(e->u.binary.l) && exprpure(e->u.binary.r);
	case EXPRCOND:
		return exprpure(e->base) && exprpure(e->u.cond.t) && exprpure(e->u.cond.f);
	case EXPRCOMMA:
		for (e = e->base; e; e = e->next)
			if (!exprpure(e))
				return false;
		return true;
	default:
		return false;
	}
}

struct expr *
eval(struct expr *expr)
{
	struct expr *l, *r, *c;
	struct decl *d;
	struct type *t;

	t = expr->type;
	switch (expr->kind) {
	case EXPRIDENT:
		d = expr->u.ident.decl;
		if (d->kind != DECLCONST)
			break;
		expr->kind = EXPRCONST;
		expr->u.constant.u = d->u.enumconst;
		break;
	case EXPRCOMPOUND:
		d = expr->u.compound.decl;
		if (d->u.obj.storage != SDSTATIC)
			break;
		d->value = mkglobal(d);
		emitdata(d, expr->u.compound.init);
		expr->kind = EXPRIDENT;
		expr->u.ident.decl = d;
		break;
	case EXPRUNARY:
		l = eval(expr->base);
		switch (expr->op) {
		case TBAND:
			switch (l->kind) {
			case EXPRUNARY:
				if (l->op == TMUL)
					expr = eval(l->base);
				break;
			case EXPRSTRING:
				l->u.ident.decl = stringdecl(l);
				l->kind = EXPRIDENT;
				expr->base = l;
				break;
			}
			break;
		case TMUL:
			break;
		default:
			if (l->kind != EXPRCONST)
				break;
			unary(expr, expr->op, l);
			break;
		}
		break;
	case EXPRCAST:
		l = eval(expr->base);
		if (l->kind == EXPRCONST) {
			expr->kind = EXPRCONST;
			if (t->kind == TYPEINT128) {
				if (l->type->kind == TYPEINT128) {
					put128(expr, get128(l));
				} else if (l->type->prop & PROPFLOAT) {
					error(&tok.loc, "conversion of a floating-point constant to __int128 is not supported");
				} else {
					/* integer or pointer constant: widen, sign-extending
					 * when the source type is signed and negative */
					unsigned long long lo = l->u.constant.u, hi = 0;

					if ((l->type->prop & PROPINT) && l->type->u.arith.issigned &&
					    (long long)lo < 0)
						hi = ~0ull;
					put128(expr, (struct i128c){lo, hi});
				}
			} else if (l->type->kind == TYPEINT128) {
				if (t->prop & PROPFLOAT) {
					error(&tok.loc, "conversion of an __int128 constant to floating point is not supported");
				}
				/* _Bool is the truth value of the whole 128-bit
				 * constant, not of its low word. */
				expr->u.constant.u = t->kind == TYPEBOOL
					? (l->u.constant.u | l->consthi) != 0
					: l->u.constant.u;
				expr->consthi = 0;
			} else if (l->type->prop & PROPINT && t->prop & PROPFLOAT) {
#ifndef CPROC_NO_FLOAT
				if (l->type->u.arith.issigned)
					expr->u.constant.f = l->u.constant.i;
				else
					expr->u.constant.f = l->u.constant.u;
#else
				fatal("floating-point constant folding is not supported on Cproc-Linux");
#endif
			} else if (l->type->prop & PROPFLOAT && t->prop & PROPINT) {
				if (t->u.arith.issigned) {
					if (f64signedoutofrange(l->u.constant.u)) {
#ifndef CPROC_NO_FLOAT
						error(&tok.loc, "integer part of floating-point constant %g cannot be represented as signed integer", l->u.constant.f);
#else
						error(&tok.loc, "integer part of floating-point constant cannot be represented as signed integer");
#endif
					}
					expr->u.constant.u = f64toi64bits(l->u.constant.u);
				} else {
					if (f64unsignedoutofrange(l->u.constant.u)) {
#ifndef CPROC_NO_FLOAT
						error(&tok.loc, "integer part of floating-point constant %g cannot be represented as unsigned integer", l->u.constant.f);
#else
						error(&tok.loc, "integer part of floating-point constant cannot be represented as unsigned integer");
#endif
					}
					expr->u.constant.u = f64tou64(l->u.constant.u);
				}
			} else {
				expr->u.constant = l->u.constant;
			}
			cast(expr);
		} else if (l->type->kind == TYPEPOINTER) {
			/*
			A cast from a pointer to integer is not a valid constant
			expression, but C11 allows implementations to recognize
			other forms of constant expressions (6.6p10), and some
			programs expect this functionality.
			*/
			if (t->kind == TYPEPOINTER || t->prop & PROPINT && t->size == typelong.size)
				expr = l;
		}
		break;
	case EXPRCALL: {
		struct expr *ce = expr->base;
		if (!evalcodegen)
			break;
		struct expr *arg;
		bool pure = true;
		if (ce->kind == EXPRUNARY && ce->op == TBAND)
			ce = ce->base;
		if (ce->kind != EXPRIDENT ||
		    ce->u.ident.decl->kind != DECLFUNC)
			break;
		d = ce->u.ident.decl;
		if (!d->u.func.constret_valid || d->u.func.constret_void)
			break;
		for (arg = expr->u.call.args; arg; arg = arg->next)
			if (!exprpure(arg))
				pure = false;
		if (!pure)
			break;
		expr->kind = EXPRCONST;
		expr->u.constant.u = d->u.func.constret_val;
		cast(expr);
		break;
	}
	case EXPRBUILTIN: {
		if (expr->u.builtin.kind == BUILTINSTRCMP) {
			struct expr *a = expr->u.builtin.arg[0];
			struct expr *b = expr->u.builtin.arg[1];
			struct stringlit *sa = NULL, *sb = NULL;
			if (a && a->kind == EXPRUNARY && a->op == TBAND &&
			    a->base && a->base->kind == EXPRSTRING)
				sa = &a->base->u.string;
			else if (a && a->kind == EXPRSTRING)
				sa = &a->u.string;
			if (b && b->kind == EXPRUNARY && b->op == TBAND &&
			    b->base && b->base->kind == EXPRSTRING)
				sb = &b->base->u.string;
			else if (b && b->kind == EXPRSTRING)
				sb = &b->u.string;
			if (sa && sb) {
				const unsigned char *pa = sa->data;
				const unsigned char *pb = sb->data;
				size_t i = 0;
				int cmp = 0;
				for (;;) {
					unsigned char ca = i < sa->size ? pa[i] : 0;
					unsigned char cb = i < sb->size ? pb[i] : 0;
					if (ca != cb) { cmp = ca < cb ? -1 : 1; break; }
					if (!ca) break;
					i++;
				}
				expr->kind = EXPRCONST;
				expr->u.constant.i = cmp;
				cast(expr);
				break;
			}
			return expr;
		}
		/*
		 * __builtin_strlen("literal") folds to the length up to the
		 * first NUL.  Besides being an obvious optimisation this is
		 * needed for static assertions on string literals such as the
		 * kernel's MODULE_INFO embedded-NUL check, which GCC also
		 * folds.
		 */
		if (expr->u.builtin.kind == BUILTINSTRLEN) {
			struct expr *a = expr->u.builtin.arg[0];
			struct stringlit *sa = NULL;

			if (a && a->kind == EXPRUNARY && a->op == TBAND &&
			    a->base && a->base->kind == EXPRSTRING) {
				sa = &a->base->u.string;
			} else if (a && a->kind == EXPRSTRING) {
				sa = &a->u.string;
			} else if (a) {
				struct expr *ea = eval(a);

				if (ea->kind == EXPRUNARY && ea->op == TBAND &&
				    ea->base && ea->base->kind == EXPRSTRING)
					sa = &ea->base->u.string;
				else if (ea->kind == EXPRSTRING)
					sa = &ea->u.string;
			}
			if (sa) {
				const unsigned char *p = sa->data;
				size_t n = 0;

				while (n < sa->size && p[n])
					n++;
				expr->kind = EXPRCONST;
				expr->u.constant.u = n;
				cast(expr);
				break;
			}
			return expr;
		}
		switch (expr->u.builtin.kind) {
		case BUILTINBSWAP16: case BUILTINBSWAP32: case BUILTINBSWAP64:
		case BUILTINCLZ: case BUILTINCLZL: case BUILTINCLZLL:
		case BUILTINCTZ: case BUILTINCTZL: case BUILTINCTZLL:
		case BUILTINFFS: case BUILTINFFSL: case BUILTINFFSLL:
		case BUILTINPOPCOUNT: case BUILTINPOPCOUNTL: case BUILTINPOPCOUNTLL:
			break;
		default:
			return expr;
		}
		if (!expr->u.builtin.arg[0])
			break;
		l = eval(expr->u.builtin.arg[0]);
		if (l->kind != EXPRCONST || !(l->type->prop & PROPINT))
			break;
		unsigned long long x = l->u.constant.u;
		unsigned long long r = 0;
		switch (expr->u.builtin.kind) {
		case BUILTINBSWAP16:
			x &= 0xffff;
			r = ((x & 0xff) << 8) | ((x >> 8) & 0xff);
			break;
		case BUILTINBSWAP32:
			x &= 0xffffffffull;
			r = ((x & 0xff) << 24) | ((x & 0xff00) << 8) |
			    ((x >> 8) & 0xff00) | ((x >> 24) & 0xff);
			break;
		case BUILTINBSWAP64:
			r = ((x & 0x00000000000000ffull) << 56) |
			    ((x & 0x000000000000ff00ull) << 40) |
			    ((x & 0x0000000000ff0000ull) << 24) |
			    ((x & 0x00000000ff000000ull) << 8) |
			    ((x & 0x000000ff00000000ull) >> 8) |
			    ((x & 0x0000ff0000000000ull) >> 24) |
			    ((x & 0x00ff000000000000ull) >> 40) |
			    ((x & 0xff00000000000000ull) >> 56);
			break;
		case BUILTINCLZ: case BUILTINCLZL: case BUILTINCLZLL: {
			int bits = expr->u.builtin.kind == BUILTINCLZ ? 32 : 64;
			unsigned long long v = bits == 32 ? (x & 0xffffffffull) : x;
			r = bits;
			if (v) { r = 0; for (int i = bits - 1; i >= 0; i--, r++) if (v & (1ull << i)) break; }
			break;
		}
		case BUILTINCTZ: case BUILTINCTZL: case BUILTINCTZLL: {
			int bits = expr->u.builtin.kind == BUILTINCTZ ? 32 : 64;
			unsigned long long v = bits == 32 ? (x & 0xffffffffull) : x;
			r = bits;
			if (v) { r = 0; while (!(v & 1)) { v >>= 1; r++; } }
			break;
		}
		case BUILTINFFS: case BUILTINFFSL: case BUILTINFFSLL: {
			int bits = expr->u.builtin.kind == BUILTINFFS ? 32 : 64;
			unsigned long long v = bits == 32 ? (x & 0xffffffffull) : x;
			r = 0;
			if (v) { r = 1; while (!(v & 1)) { v >>= 1; r++; } }
			break;
		}
		case BUILTINPOPCOUNT: case BUILTINPOPCOUNTL: case BUILTINPOPCOUNTLL: {
			int bits = expr->u.builtin.kind == BUILTINPOPCOUNT ? 32 : 64;
			unsigned long long v = bits == 32 ? (x & 0xffffffffull) : x;
			r = 0;
			while (v) { r += v & 1; v >>= 1; }
			break;
		}
		default:
			break;
		}
		expr->kind = EXPRCONST;
		expr->u.constant.u = r;
		cast(expr);
		break;
	}
	case EXPRBINARY:
		l = eval(expr->u.binary.l);
		r = eval(expr->u.binary.r);
		expr->u.binary.l = l;
		expr->u.binary.r = r;
		switch (expr->op) {
		case TADD:
			if (r->kind == EXPRBINARY)
				c = l, l = r, r = c;
			/* fallthrough */
		case TSUB:
			if (r->kind != EXPRCONST)
				break;
			if (l->kind == EXPRCONST) {
				binary(expr, expr->op, l, r);
			} else if (l->kind == EXPRBINARY && l->type->kind == TYPEPOINTER &&
			           l->op == TADD && l->u.binary.r->kind == EXPRCONST) {
				/* (P + C1) ± C2  ->  P + (C1 ± C2); only exact for
				 * pointer arithmetic, not floating point. */
				binary(expr->u.binary.r, expr->op, l->u.binary.r, r);
				expr->op = TADD;
				expr->u.binary.l = l->u.binary.l;
			}
			break;
		case TLOR:
		case TLAND:
			if (l->kind == EXPRCONST && r->kind == EXPRCONST) {
				unsigned long long lv = consttruth(l);
				unsigned long long rv = consttruth(r);
				expr->kind = EXPRCONST;
				expr->u.constant.u = expr->op == TLAND ? (lv && rv) : (lv || rv);
				expr->consthi = 0;
				cast(expr);
				break;
			}
			if (evalcodegen && expr->op == TLOR && l->kind == EXPRCONST && consttruth(l)) {
				expr->kind = EXPRCONST;
				expr->u.constant.u = 1;
				expr->consthi = 0;
				cast(expr);
				break;
			}
			if (evalcodegen && expr->op == TLAND && l->kind == EXPRCONST && !consttruth(l)) {
				expr->kind = EXPRCONST;
				expr->u.constant.u = 0;
				expr->consthi = 0;
				cast(expr);
				break;
			}
			if (evalcodegen && r->kind == EXPRCONST) {
				if (expr->op == TLAND && !consttruth(r) && exprpure(l)) {
					expr->kind = EXPRCONST;
					expr->u.constant.u = 0;
					expr->consthi = 0;
					cast(expr);
				} else if (expr->op == TLOR && consttruth(r) && exprpure(l)) {
					expr->kind = EXPRCONST;
					expr->u.constant.u = 1;
					expr->consthi = 0;
					cast(expr);
				}
			}
			break;
		case TBAND:
		case TMUL:
			if (evalcodegen && (expr->type->prop & PROPINT) &&
			    l->kind == EXPRCONST && l->u.constant.u == 0 && exprpure(r)) {
				expr->kind = EXPRCONST;
				expr->u.constant.u = 0;
				cast(expr);
			} else if (evalcodegen && (expr->type->prop & PROPINT) &&
			           r->kind == EXPRCONST && r->u.constant.u == 0 && exprpure(l)) {
				expr->kind = EXPRCONST;
				expr->u.constant.u = 0;
				cast(expr);
			} else if (l->kind == EXPRCONST && r->kind == EXPRCONST) {
				binary(expr, expr->op, l, r);
			}
			break;
		default:
			if (l->kind != EXPRCONST || r->kind != EXPRCONST)
				break;
			binary(expr, expr->op, l, r);
		}
		break;
	}

	return expr;
}

struct expr *
evalcode(struct expr *expr)
{
	bool saved = evalcodegen;
	struct expr *e;

	evalcodegen = true;
	e = eval(expr);
	evalcodegen = saved;
	return e;
}
