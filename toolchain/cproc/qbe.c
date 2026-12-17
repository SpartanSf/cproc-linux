#include <assert.h>
#include <ctype.h>
#include <inttypes.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "cc.h"
#include "x86asm.h"

extern int cproc_target_ptrsize; /* type.c; 4 only on the ILP32 target */

/* Fast growable output buffer for QBE text emission.  Replaces stdio
 * printf/putc calls and per-inline-function open_memstream captures. */
struct outbuf {
	char *buf;
	size_t len, cap;
};
static struct outbuf *out;

/* cproc-linux: active frontend inline-expansion context (see stmt.c) */
struct inlctx *inlcur;

struct asmimm {
	char *sym;
	long long off;
};
static bool asmimm_resolve1(struct expr *, struct asmimm *, bool);
static bool asmimm_readsmutableauto(struct expr *);

static void
ob_grow(size_t need)
{
	size_t cap = out->cap ? out->cap : 256;

	while (cap - out->len < need) {
		if (cap > (size_t)-1 / 2)
			fatal("output buffer too large");
		cap *= 2;
	}
	out->buf = xreallocarray(out->buf, cap, 1);
	out->cap = cap;
}

static inline void
ob_putc(char c)
{
	if (out->len == out->cap)
		ob_grow(1);
	out->buf[out->len++] = c;
}

static inline void
ob_putn(const char *s, size_t n)
{
	if (out->cap - out->len < n)
		ob_grow(n);
	memcpy(out->buf + out->len, s, n);
	out->len += n;
}

static void
ob_puts(const char *s)
{
	ob_putn(s, strlen(s));
}

static void
ob_puts_nl(const char *s)
{
	ob_puts(s);
	ob_putc('\n');
}

static inline void
ob_putu(unsigned long long v)
{
	char tmp[24];
	char *p = tmp + sizeof tmp;

	do {
		*--p = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	ob_putn(p, (size_t)(tmp + sizeof tmp - p));
}

static inline void
ob_putoct3(unsigned c)
{
	ob_putc('\\');
	ob_putc((char)('0' + ((c >> 6) & 7)));
	ob_putc((char)('0' + ((c >> 3) & 7)));
	ob_putc((char)('0' + (c & 7)));
}

static void
ob_printf(const char *fmt, ...)
{
	va_list ap, ap2;
	char tmp[512];
	int n;

	va_start(ap, fmt);
	va_copy(ap2, ap);
	n = vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	if (n < 0) {
		va_end(ap2);
		return;
	}
	if ((size_t)n < sizeof tmp) {
		ob_putn(tmp, (size_t)n);
		va_end(ap2);
		return;
	}
	char *dyn = xmalloc((size_t)n + 1);
	vsnprintf(dyn, (size_t)n + 1, fmt, ap2);
	va_end(ap2);
	ob_putn(dyn, (size_t)n);
	free(dyn);
}

#define printf ob_printf
#define fprintf(f, ...) ob_printf(__VA_ARGS__)
#define putchar(c) ob_putc(c)
#define puts(s) ob_puts_nl(s)
#define fputs(s, f) ob_puts(s)
#define fputc(c, f) ob_putc(c)

struct value {
	enum {
		VALUE_NONE,
		VALUE_GLOBAL,
		VALUE_INTCONST,
		VALUE_FLTCONST,
		VALUE_DBLCONST,
		VALUE_TEMP,
		VALUE_TYPE,
		VALUE_LABEL,

		VALUE_EXTERN = 1<<4,
		VALUE_THREAD = 1<<5,
		VALUE_QUOTE = 1<<6,
	} kind;
	unsigned id;
	union {
		char *name;
		unsigned long long i;
		double f;
	} u;
	char cls; /* QBE class of temp result ('w', 'l', ...) or 0 */
};

struct lvalue {
	struct value *addr;
	struct bitfield bits;
};

enum instkind {
	INONE,

#define OP(op, name) op,
#include "ops.h"
#undef OP

	IARG,
	IVARARG,
};

struct qbetype {
	char base, data;
	enum instkind load, store;
};

struct inst {
	enum instkind kind;
	int class;
	int vol;	/* Cproc-Linux patch: emit the QBE `volatile` keyword */
	struct value res, *arg[2];
};

struct jump {
	enum {
		JUMP_NONE,
		JUMP_JMP,
		JUMP_JNZ,
		JUMP_RET,
		JUMP_HLT,
	} kind;
	struct value *arg;
	struct block *blk[2];
};

struct block {
	struct value label;
	struct array insts;
	struct {
		int class;
		struct block *blk[2];
		struct value *val[2];
		struct value res;
	} phi;
	struct jump jump;

	struct block *next;
};

struct switchcase {
	struct treenode node;
	struct block *body;
};

struct pendinggoto {
	struct block *blk;
	struct scope *scope;
	struct gotolabel *go;
	struct pendinggoto *next;
};

/* QBE data emitted while parsing a function body (static locals, string
 * literals, ...).  Deferred until we know whether an inline-only function
 * is actually emitted, and dropped entirely if it is not. */
struct datatext {
	char *text;
	size_t len;
	struct datatext *next;
};

/* Deferred string-literal data.  Strings are deduplicated per TU, so the
 * first reference may occur in a function that is later dropped; emit the
 * data only if the final kept QBE output still references its symbol. */
struct stringdata {
	char *text;
	size_t len;
	unsigned id;
	int used;
	struct stringdata *next;
};
static struct stringdata *stringdatas, **stringdatatail = &stringdatas;
static struct stringdata **stringmap;
static size_t stringmap_cap;

/* Set of decls explicitly created by stringdecl() (string literals). */
static struct decl **stringdeclset;
static size_t stringdeclset_cap, stringdeclset_len;

void
markstringdecl(struct decl *d)
{
	size_t i;

	if (!stringdeclset_cap || stringdeclset_len * 2 >= stringdeclset_cap) {
		struct decl **old = stringdeclset;
		size_t oldcap = stringdeclset_cap;
		size_t newcap = oldcap ? oldcap * 2 : 64;

		stringdeclset = xreallocarray(NULL, newcap, sizeof *stringdeclset);
		memset(stringdeclset, 0, newcap * sizeof *stringdeclset);
		stringdeclset_cap = newcap;
		stringdeclset_len = 0;
		for (i = 0; i < oldcap; i++) {
			struct decl *e = old[i];
			size_t j;

			if (!e)
				continue;
			j = ((uintptr_t)e >> 4) & (newcap - 1);
			while (stringdeclset[j])
				j = (j + 1) & (newcap - 1);
			stringdeclset[j] = e;
			stringdeclset_len++;
		}
		free(old);
	}
	i = ((uintptr_t)d >> 4) & (stringdeclset_cap - 1);
	while (stringdeclset[i]) {
		if (stringdeclset[i] == d)
			return;
		i = (i + 1) & (stringdeclset_cap - 1);
	}
	stringdeclset[i] = d;
	stringdeclset_len++;
}

struct func {
	struct decl *decl, *namedecl;
	struct func *root; /* outermost function for deferred stmtexpr bodies */
	struct pendinggoto *pendinggotos;
	struct datatext *deferred;
	char *name;
	struct value *paramtemps;
	struct type *type;
	struct block *start, *end;
	struct map gotos;
	unsigned lastid;
	bool hasvolatileasm;
};

/* Cproc-Linux patch: pointer class in emitted IL is 'l' on every target —
 * QBE's IL type system fixes alloc results and load/store addresses
 * at Kl (parse.c optab: alloc4 T(e,l,...), load argcls m=Kl), even on
 * i386 where an l temp is a register pair whose low half carries the
 * 32-bit address.  The ILP32 adaptation for the i386 target therefore
 * lives in qbetype() below (4-byte load/store/data width for pointer
 * types, l-class values: the i386 backend zero-extends loadw into
 * the pair, and usecheck admits Kl temps where Kw is expected, so
 * storew of a pointer value truncates to the low half) and in
 * convert()/EXPRBINARY extuw steps (w integer -> l pointer value). */
static const int ptrclass = 'l';

void
switchcase(struct switchcases *cases, unsigned long long i, struct block *b)
{
	struct switchcase *c;

	c = treeinsert(&cases->root, i, sizeof(*c));
	if (!c->node.new)
		error(&tok.loc, "multiple 'case' labels with same value");
	c->body = b;
}

void
switchcaserange(struct switchcases *cases, unsigned long long lo,
                unsigned long long hi, struct block *b)
{
	struct switchrange *r;

	if (lo > hi)
		error(&tok.loc, "empty case range");
	for (r = cases->ranges; r; r = r->next)
		if (lo <= r->hi && r->lo <= hi)
			error(&tok.loc, "overlapping case ranges");
	r = xmalloc(sizeof(*r));
	r->lo = lo;
	r->hi = hi;
	r->body = b;
	r->next = NULL;
	*cases->rangestail = r;
	cases->rangestail = &r->next;
}

/* values */

struct block *
mkblock(char *name)
{
	static unsigned id;
	struct block *b;

	b = xalloc(sizeof(*b));
	b->label.kind = VALUE_LABEL;
	b->label.u.name = name;
	b->label.id = ++id;
	b->insts = (struct array){0};
	b->jump.kind = JUMP_NONE;
	b->phi.res.kind = VALUE_NONE;
	b->next = NULL;

	return b;
}

struct value *
mkglobal(struct decl *d)
{
	static unsigned id;
	struct value *v;

	v = xalloc(sizeof(*v));
	v->kind = VALUE_GLOBAL;
	/* Match upstream: external-linkage symbols use QBE's `extern`
	 * addressing form (GOT-aware on targets that need it). */
	if (d->linkage == LINKEXTERN)
		v->kind |= VALUE_EXTERN;
	if (d->kind == DECLOBJECT && d->u.obj.storage == SDTHREAD)
		v->kind |= VALUE_THREAD;
	if (d->asmname) {
		v->kind |= VALUE_QUOTE;
		v->u.name = d->asmname;
		v->id = 0;
	} else {
		v->u.name = d->name;
		v->id = d->linkage == LINKNONE ? ++id : 0;
	}

	return v;
}

struct value *
mkintconst(unsigned long long n)
{
	struct value *v;

	v = xalloc(sizeof(*v));
	v->kind = VALUE_INTCONST;
	v->u.i = n;
	v->cls = 0;

	return v;
}

/* True when v is already a valid Kl-class address/value operand (an
 * allocation/address temp, a symbol constant or an integer constant),
 * so the ILP32 w->l extuw step is unnecessary. */
static bool
value_isl(struct value *v)
{
	char kind;

	if (!v)
		return false;
	kind = v->kind & 0xf;
	return v->cls == 'l' || kind == VALUE_GLOBAL || kind == VALUE_INTCONST;
}

static struct value *
#ifndef CPROC_NO_FLOAT
mkfltconst(int kind, double n)
#else
mkfltconst(int kind, unsigned long long n)
#endif
{
	struct value *v;

	v = xalloc(sizeof(*v));
	v->kind = kind;
#ifndef CPROC_NO_FLOAT
	v->u.f = n;
#else
	v->u.i = n;
#endif

	return v;
}

static struct qbetype
qbetype(struct type *t)
{
	static const struct qbetype
		ub = {'w', 'b', ILOADUB, ISTOREB},
		sb = {'w', 'b', ILOADSB, ISTOREB},
		uh = {'w', 'h', ILOADUH, ISTOREH},
		sh = {'w', 'h', ILOADSH, ISTOREH},
		w = {'w', 'w', ILOADW, ISTOREW},
		l = {'l', 'l', ILOADL, ISTOREL},
		s = {'s', 's', ILOADS, ISTORES},
		d = {'d', 'd', ILOADD, ISTORED},
		v = {0};

	if (t == &typevoid)
		return v;
	/* __int128 is an aggregate: its expressions are 16-byte addresses. */
	if (t->kind == TYPEINT128)
		return l;
	if (!(t->prop & PROPSCALAR))
		return l;
	/* Cproc-Linux patch: on an ILP32 target (frontend pointer size 4) a
	 * pointer VALUE is a w-class temp — loadw/storew width, w data
	 * class (struct layouts stay 4-byte-per-pointer), and w
	 * function params/returns/call args so pointers occupy single
	 * 4-byte SysV stack slots at asm boundaries (asmhelp.S helpers
	 * like __sync_lock_test_and_set(ptr, val) read val at esp+8;
	 * an l-class pointer arg would put val at esp+12 and the high
	 * half of the pointer where val belongs).  Addresses proper
	 * (alloc results, globals, member addresses) remain Kl temps;
	 * dereference sites extuw a w pointer value to Kl (TMUL in
	 * funcexpr/funclval), and Kl temps are usable as Kw operands
	 * anywhere (usecheck), so mixed sites stay consistent. */
	if (t->kind == TYPEPOINTER && t->size != 8) {
		static const struct qbetype p4 = {'w', 'w', ILOADW, ISTOREW};
		return p4;
	}
	switch (t->size) {
	case 1: return t->u.arith.issigned ? sb : ub;
	case 2: return t->u.arith.issigned ? sh : uh;
	case 4: return t->prop & PROPFLOAT ? s : w;
	case 8: return t->prop & PROPFLOAT ? d : l;
	case 16: fatal("long double is not yet supported");
	}
	assert(0);
}

/* functions */

static void emittype(struct type *);
static void emitname(struct value *);
static void emitvalue(struct value *);

static unsigned tempseq;

static void
functemp(struct func *f, struct value *v)
{
	(void)f;
	v->kind = VALUE_TEMP;
	v->u.name = NULL;
	v->id = ++tempseq;
	v->cls = 0;
}

static const char *const instname[] = {
#define OP(op, name) [op] = name,
#include "ops.h"
#undef OP
};
static const unsigned char instnamelen[] = {
#define OP(op, name) [op] = sizeof(name) - 1,
#include "ops.h"
#undef OP
};

static struct inst *
mkinst(struct func *f, int op, int class, struct value *arg0, struct value *arg1)
{
	struct inst *inst;

	inst = xalloc(sizeof(*inst));
	inst->kind = op;
	inst->class = class;
	inst->vol = 0;
	inst->arg[0] = arg0;
	inst->arg[1] = arg1;
	if (class && op != IARG) {
		functemp(f, &inst->res);
		inst->res.cls = class;
	} else
		inst->res.kind = VALUE_NONE;
	return inst;
}

/* Cproc-Linux patch: funcinstv is funcinst plus a volatile flag so the
 * emitter writes the QBE `volatile` keyword (loads/stores only). */
static bool funcinst_startmode;

static struct value *
funcinstv(struct func *f, int op, int class, struct value *arg0, struct value *arg1, int vol)
{
	struct inst *inst;
	struct block *b;

	if (f->end->jump.kind && !funcinst_startmode) {
		b = mkblock("dead");
		funclabel(f, b);
	}
	inst = mkinst(f, op, class, arg0, arg1);
	inst->vol = vol;
	arrayaddptr(&f->end->insts, inst);
	return &inst->res;
}

static struct value *
funcinst(struct func *f, int op, int class, struct value *arg0, struct value *arg1)
{
	return funcinstv(f, op, class, arg0, arg1, 0);
}

static struct value *
funcbits(struct func *f, struct type *t, struct value *v, struct bitfield b)
{
	int class, bits;

	class = t->size <= 4 ? 'w' : 'l';
	bits = b.after;
	if (!bits && t->kind == TYPEBITINT)
		bits = t->size * 8 - t->u.arith.width;
	if (bits) {
		bits += (t->size + 3 & -4) - t->size << 3;
		v = funcinst(f, ISHL, class, v, mkintconst(bits));
	}
	bits += b.before;
	if (bits)
		v = funcinst(f, t->u.arith.issigned ? ISAR : ISHR, class, v, mkintconst(bits));
	return v;
}

/*
 * __int128 support.  A 128-bit value is represented exactly like the
 * kernel's struct fallback for u128: a 16-byte, 16-byte-aligned object,
 * and an expression of that type is its address.  That reuses the
 * existing aggregate code paths for assignment, function arguments,
 * return values and asm "m" operands, and it matches the SysV ABI for
 * __int128 (two INTEGER eightbytes: passed in two registers, returned
 * in rax:rdx).  Arithmetic is lowered to 64-bit QBE operations here.
 */

/* Allocate n bytes in the function's start block (QBE allocs live there). */
static struct value *
funcallocbytes(struct func *f, unsigned long long n, int align)
{
	struct block *end = f->end;
	bool saved = funcinst_startmode;
	struct value *v;

	funcinst_startmode = true;
	f->end = f->start;
	v = funcinst(f, align >= 16 ? IALLOC16 : align >= 8 ? IALLOC8 : IALLOC4,
	             ptrclass, mkintconst(n), NULL);
	f->end = end;
	funcinst_startmode = saved;
	return v;
}

/* Load word 0 (low) or 1 (high) of a 128-bit value, given its address. */
static struct value *
int128word(struct func *f, struct value *addr, int hi)
{
	if (hi)
		addr = funcinst(f, IADD, ptrclass, addr, mkintconst(8));
	return funcinst(f, ILOADL, 'l', addr, NULL);
}

/* Materialise a 128-bit value from two 64-bit words; returns its address. */
static struct value *
mkint128(struct func *f, struct value *lo, struct value *hi)
{
	struct value *p;

	p = funcallocbytes(f, 16, 16);
	funcinst(f, ISTOREL, 0, lo, p);
	funcinst(f, ISTOREL, 0, hi, funcinst(f, IADD, ptrclass, p, mkintconst(8)));
	return p;
}

static struct value *
int128zero(struct func *f)
{
	return mkint128(f, mkintconst(0), mkintconst(0));
}

/* Zero-extend a 'w' comparison result to a 64-bit word. */
static struct value *
int128bool64(struct func *f, struct value *v)
{
	return funcinst(f, IEXTUW, 'l', v, NULL);
}

static struct value *
int128add(struct func *f, struct value *a, struct value *b, bool sub)
{
	struct value *al = int128word(f, a, 0), *ah = int128word(f, a, 1);
	struct value *bl = int128word(f, b, 0), *bh = int128word(f, b, 1);
	struct value *lo, *hi, *carry;

	if (sub) {
		lo = funcinst(f, ISUB, 'l', al, bl);
		carry = int128bool64(f, funcinst(f, ICULTL, 'w', al, bl));
		hi = funcinst(f, ISUB, 'l',
			funcinst(f, ISUB, 'l', ah, bh), carry);
	} else {
		lo = funcinst(f, IADD, 'l', al, bl);
		carry = int128bool64(f, funcinst(f, ICULTL, 'w', lo, al));
		hi = funcinst(f, IADD, 'l',
			funcinst(f, IADD, 'l', ah, bh), carry);
	}
	return mkint128(f, lo, hi);
}

static struct value *
int128neg(struct func *f, struct value *a)
{
	struct value *al = int128word(f, a, 0), *ah = int128word(f, a, 1);
	struct value *lo, *hi, *borrow;

	lo = funcinst(f, ISUB, 'l', mkintconst(0), al);
	borrow = int128bool64(f, funcinst(f, ICNEL, 'w', al, mkintconst(0)));
	hi = funcinst(f, ISUB, 'l',
		funcinst(f, ISUB, 'l', mkintconst(0), ah), borrow);
	return mkint128(f, lo, hi);
}

static struct value *
int128bit(struct func *f, struct value *a, struct value *b, enum instkind op)
{
	struct value *lo, *hi;

	lo = funcinst(f, op, 'l', int128word(f, a, 0), int128word(f, b, 0));
	hi = funcinst(f, op, 'l', int128word(f, a, 1), int128word(f, b, 1));
	return mkint128(f, lo, hi);
}

/* High 64 bits of the unsigned 64x64->128 product (four 32-bit mulu's). */
static struct value *
mulhu64(struct func *f, struct value *x, struct value *y)
{
	struct value *m = mkintconst(0xffffffffull);
	struct value *xl, *xh, *yl, *yh, *p0, *p1, *p2, *p3, *mid;

	xl = funcinst(f, IAND, 'l', x, m);
	xh = funcinst(f, ISHR, 'l', x, mkintconst(32));
	yl = funcinst(f, IAND, 'l', y, m);
	yh = funcinst(f, ISHR, 'l', y, mkintconst(32));
	p0 = funcinst(f, IMUL, 'l', xl, yl);
	p1 = funcinst(f, IMUL, 'l', xl, yh);
	p2 = funcinst(f, IMUL, 'l', xh, yl);
	p3 = funcinst(f, IMUL, 'l', xh, yh);
	mid = funcinst(f, IADD, 'l',
		funcinst(f, ISHR, 'l', p0, mkintconst(32)),
		funcinst(f, IADD, 'l',
			funcinst(f, IAND, 'l', p1, m),
			funcinst(f, IAND, 'l', p2, m)));
	return funcinst(f, IADD, 'l', p3,
		funcinst(f, IADD, 'l',
			funcinst(f, ISHR, 'l', p1, mkintconst(32)),
			funcinst(f, IADD, 'l',
				funcinst(f, ISHR, 'l', p2, mkintconst(32)),
				funcinst(f, ISHR, 'l', mid, mkintconst(32)))));
}

static struct value *
int128mul(struct func *f, struct value *a, struct value *b)
{
	struct value *al = int128word(f, a, 0), *ah = int128word(f, a, 1);
	struct value *bl = int128word(f, b, 0), *bh = int128word(f, b, 1);
	struct value *lo, *hi;

	lo = funcinst(f, IMUL, 'l', al, bl);
	hi = funcinst(f, IADD, 'l',
		funcinst(f, IADD, 'l',
			funcinst(f, IMUL, 'l', ah, bl),
			funcinst(f, IMUL, 'l', al, bh)),
		mulhu64(f, al, bl));
	return mkint128(f, lo, hi);
}

/* n < 64 constant shift helpers (n == 0 handled by the caller). */
static struct value *
int128shift_const(struct func *f, struct value *a, unsigned long long n,
                  bool left, bool sign)
{
	struct value *al = int128word(f, a, 0), *ah = int128word(f, a, 1);
	struct value *lo, *hi, *fill;

	if (n == 0)
		return a;
	if (left) {
		if (n >= 128)
			return int128zero(f);
		if (n < 64) {
			lo = funcinst(f, ISHL, 'l', al, mkintconst(n));
			hi = funcinst(f, IOR, 'l',
				funcinst(f, ISHL, 'l', ah, mkintconst(n)),
				funcinst(f, ISHR, 'l', al, mkintconst(64 - n)));
		} else {
			lo = mkintconst(0);
			hi = funcinst(f, ISHL, 'l', al, mkintconst(n - 64));
		}
		return mkint128(f, lo, hi);
	}
	fill = sign
		? funcinst(f, ISAR, 'l', ah, mkintconst(63))
		: mkintconst(0);
	if (n >= 128)
		return mkint128(f, fill, fill);
	if (n < 64) {
		lo = funcinst(f, IOR, 'l',
			funcinst(f, ISHR, 'l', al, mkintconst(n)),
			funcinst(f, ISHL, 'l', ah, mkintconst(64 - n)));
		hi = funcinst(f, sign ? ISAR : ISHR, 'l', ah, mkintconst(n));
	} else {
		lo = funcinst(f, sign ? ISAR : ISHR, 'l', ah, mkintconst(n - 64));
		hi = fill;
	}
	return mkint128(f, lo, hi);
}

/* Bitwise select of two 64-bit values (no control flow). */
static struct value *
selectconst64(struct func *f, struct value *cond, struct value *yes, struct value *no)
{
	struct value *m, *inv;

	m = funcinst(f, ISUB, 'l', mkintconst(0), int128bool64(f, cond));
	inv = funcinst(f, IXOR, 'l', m, mkintconst(-1ull));
	return funcinst(f, IOR, 'l',
		funcinst(f, IAND, 'l', yes, m),
		funcinst(f, IAND, 'l', no, inv));
}

/*
 * Variable shift amount: branch-free selection of the three ranges
 * (0, 1..63, >=64).  Shifts by >= 128 are undefined in C.
 */
static struct value *
int128shift_var(struct func *f, struct value *a, struct value *n,
                bool left, bool sign)
{
	struct value *al = int128word(f, a, 0), *ah = int128word(f, a, 1);
	struct value *lt64, *eq0, *nm, *inv;
	struct value *lo, *hi, *lo_lt, *hi_lt, *lo_ge, *hi_ge;

	lt64 = funcinst(f, ICULTL, 'w', n, mkintconst(64));
	eq0 = funcinst(f, ICEQL, 'w', n, mkintconst(0));
	/* QBE requires shift counts below the width; keep every amount a
	 * 6-bit value.  nm is n for n < 64 and n - 64 for 64 <= n < 128. */
	nm = funcinst(f, IAND, 'l', n, mkintconst(63));
	inv = funcinst(f, IAND, 'l',
		funcinst(f, ISUB, 'l', mkintconst(64), nm), mkintconst(63));

	if (left) {
		lo_lt = funcinst(f, ISHL, 'l', al, nm);
		hi_lt = funcinst(f, IOR, 'l',
			funcinst(f, ISHL, 'l', ah, nm),
			funcinst(f, ISHR, 'l', al, inv));
		lo_ge = mkintconst(0);
		hi_ge = funcinst(f, ISHL, 'l', al, nm);
	} else {
		lo_lt = funcinst(f, IOR, 'l',
			funcinst(f, ISHR, 'l', al, nm),
			funcinst(f, ISHL, 'l', ah, inv));
		hi_lt = funcinst(f, sign ? ISAR : ISHR, 'l', ah, nm);
		lo_ge = funcinst(f, sign ? ISAR : ISHR, 'l', ah, nm);
		hi_ge = sign
			? funcinst(f, ISAR, 'l', ah, mkintconst(63))
			: mkintconst(0);
	}
	lo = selectconst64(f, lt64, lo_lt, lo_ge);
	hi = selectconst64(f, lt64, hi_lt, hi_ge);
	/* n == 0: the value is unchanged */
	hi = selectconst64(f, eq0, ah, hi);
	lo = selectconst64(f, eq0, al, lo);
	return mkint128(f, lo, hi);
}

/* Compare two 128-bit values, returning a 'w' boolean. */
static struct value *
int128cmp(struct func *f, enum tokenkind op, struct value *a, struct value *b,
          bool sign)
{
	struct value *al = int128word(f, a, 0), *ah = int128word(f, a, 1);
	struct value *bl = int128word(f, b, 0), *bh = int128word(f, b, 1);
	struct value *hieq, *hilt, *higt, *lolt, *logt, *lt, *gt, *eq;

	if (sign) {
		ah = funcinst(f, IXOR, 'l', ah, mkintconst(1ull << 63));
		bh = funcinst(f, IXOR, 'l', bh, mkintconst(1ull << 63));
	}
	eq = funcinst(f, IAND, 'w',
		funcinst(f, ICEQL, 'w', ah, bh),
		funcinst(f, ICEQL, 'w', al, bl));
	if (op == TEQL)
		return eq;
	if (op == TNEQ)
		return funcinst(f, IXOR, 'w', eq, mkintconst(1));
	hieq = funcinst(f, ICEQL, 'w', ah, bh);
	hilt = funcinst(f, ICULTL, 'w', ah, bh);
	higt = funcinst(f, ICULTL, 'w', bh, ah);
	lolt = funcinst(f, ICULTL, 'w', al, bl);
	logt = funcinst(f, ICULTL, 'w', bl, al);
	lt = funcinst(f, IOR, 'w', hilt, funcinst(f, IAND, 'w', hieq, lolt));
	gt = funcinst(f, IOR, 'w', higt, funcinst(f, IAND, 'w', hieq, logt));
	switch (op) {
	case TLESS:    return lt;
	case TGREATER: return gt;
	case TLEQ:     return funcinst(f, IOR, 'w', lt, eq);
	case TGEQ:     return funcinst(f, IOR, 'w', gt, eq);
	default:       fatal("internal error; bad 128-bit comparison");
	}
	return NULL;
}

static struct value *
convert(struct func *f, struct type *dst, struct type *src, struct value *l)
{
	enum instkind op;
	struct value *r = NULL;
	int class;
	/* Cproc-Linux patch: original pointer-ness, before the typeulong
	 * mapping below erases it (needed for the ILP32 extuw step). */
	int dstptr = dst->kind == TYPEPOINTER;
	int srcptr = src->kind == TYPEPOINTER;

	if (src == dst)
		return l;
	if (srcptr)
		src = &typeulong;
	if (dstptr)
		dst = &typeulong;
	if (dst->kind == TYPEVOID)
		return NULL;
	if (dst->kind == TYPEINT128) {
		struct value *lo, *hi;

		if (src->kind == TYPEINT128)
			return l;
		if (!(src->prop & PROPINT))
			error(&tok.loc, "conversion from floating point to __int128 is not supported");
		lo = convert(f, src->u.arith.issigned ? &typelong : &typeulong, src, l);
		hi = src->u.arith.issigned
			? funcinst(f, ISAR, 'l', lo, mkintconst(63))
			: mkintconst(0);
		return mkint128(f, lo, hi);
	}
	if (src->kind == TYPEINT128) {
		struct value *lo = int128word(f, l, 0), *hi;

		if (dst->kind == TYPEBOOL) {
			hi = int128word(f, l, 1);
			return funcinst(f, ICNEL, 'w',
				funcinst(f, IOR, 'l', lo, hi), mkintconst(0));
		}
		if (!(dst->prop & PROPINT))
			error(&tok.loc, "conversion from __int128 to floating point is not supported");
		/* truncation: consumers use the narrower class */
		return lo;
	}
	if (!(src->prop & PROPREAL) || !(dst->prop & PROPREAL))
		fatal("internal error; unsupported conversion");
	if (dst->kind == TYPEBOOL) {
		class = 'w';
		if (src->prop & PROPINT) {
			r = mkintconst(0);
			switch (src->size) {
			case 1: op = ICNEW; if (src->kind != TYPEBITINT) l = funcinst(f, IEXTUB, 'w', l, NULL); break;
			case 2: op = ICNEW; if (src->kind != TYPEBITINT) l = funcinst(f, IEXTUH, 'w', l, NULL); break;
			case 4: op = ICNEW; break;
			case 8: op = ICNEL; break;
			default: fatal("internal error; unknown integer conversion");
			}
		} else {
			assert(src->prop & PROPFLOAT);
			switch (src->size) {
			case 4: op = ICNES, r = mkfltconst(VALUE_FLTCONST, 0); break;
			case 8: op = ICNED, r = mkfltconst(VALUE_DBLCONST, 0); break;
			default: fatal("internal error; unknown floating point conversion");
			}
		}
	} else if (dst->prop & PROPINT) {
		class = dst->size == 8 ? 'l' : 'w';
		if (src->prop & PROPINT) {
			if (dst->u.arith.width <= src->u.arith.width) {
				if (dst->kind == TYPEBITINT)
					return funcbits(f, dst, l, (struct bitfield){0});
				return l;
			}
			if (src->kind == TYPEBITINT && (src->size == 8 || dst->size == 4))
				return l;
			switch (src->size) {
			case 4: op = src->u.arith.issigned ? IEXTSW : IEXTUW; break;
			case 2: op = src->u.arith.issigned ? IEXTSH : IEXTUH; break;
			case 1: op = src->u.arith.issigned ? IEXTSB : IEXTUB; break;
			default: fatal("internal error; unknown integer conversion");
			}
		} else {
			if (dst->u.arith.issigned)
				op = src->size == 8 ? IDTOSI : ISTOSI;
			else
				op = src->size == 8 ? IDTOUI : ISTOUI;
		}
	} else {
		class = dst->size == 8 ? 'd' : 's';
		if (src->prop & PROPINT) {
			if (src->size < 4)
				l = convert(f, src->u.arith.issigned ? &typeint : &typeuint, src, l);
			if (src->u.arith.issigned)
				op = src->size == 8 ? ISLTOF : ISWTOF;
			else
				op = src->size == 8 ? IULTOF : IUWTOF;
		} else {
			assert(src->prop & PROPFLOAT);
			if (src->size == dst->size)
				return l;
			op = src->size < dst->size ? IEXTS : ITRUNCD;
		}
	}

	return funcinst(f, op, class, l, r);
}

static void
calcvla(struct func *f, struct type *t)
{
	struct value *length, *basesize;

	if (!(t->prop & PROPVM))
		return;
	if (t->base)
		calcvla(f, t->base);
	if (t->kind == TYPEFUNC || t->size)
		return;
	assert(t->kind == TYPEARRAY);
	if (!t->u.array.size) {
		assert(t->base->size || t->base->kind == TYPEARRAY);
		assert(t->u.array.length);
		length = convert(f, &typeulong, t->u.array.length->type, funcexpr(f, t->u.array.length));
		basesize = t->base->size ? mkintconst(t->base->size) : t->base->u.array.size;
		t->u.array.size = funcinst(f, IMUL, 'l', length, basesize);
	}
}

static void funcalloc(struct func *, struct decl *);

void
funcprealloc(struct func *f, struct decl *d)
{
	if (!d->value)
		funcalloc(f, d);
}

static void
funcalloc(struct func *f, struct decl *d)
{
	enum instkind op;
	struct block *end;
	struct value *v;
	int align;

	assert(!d->type->incomplete);
	bool vla = (d->type->prop & PROPVM) != 0;
	calcvla(f, d->type);
	end = f->end;
	{
		bool saved = funcinst_startmode;
		if (!vla) {
			funcinst_startmode = true;
			f->end = f->start;
		}
		if (d->type->size) {
			v = mkintconst(d->type->size);
		} else if (d->type->kind == TYPEARRAY && d->type->u.array.size) {
			v = d->type->u.array.size;
		} else {
			/* zero-sized object (e.g. empty struct/array): allocate one byte */
			v = mkintconst(1);
		}
		align = d->u.obj.align;
		if (align > 16) {
			/* QBE only provides 16-byte stack allocation, and
			 * kernel builds (-mpreferred-stack-boundary=3) allow
			 * the frame base to be only 8-byte aligned.  Reserve
			 * align-1 extra bytes and round the pointer up so the
			 * result is aligned regardless of the base alignment. */
			v = funcinst(f, IADD, ptrclass, v, mkintconst(align - 1));
			v = funcinst(f, IALLOC16, ptrclass, v, NULL);
			v = funcinst(f, IADD, ptrclass, v, mkintconst(align - 1));
			v = funcinst(f, IAND, ptrclass, v, mkintconst(-align));
		} else {
			switch (align) {
			case 1:
			case 2:
			case 4:  op = IALLOC4; break;
			case 8:  op = IALLOC8; break;
			default: op = IALLOC16; break;
			}
			v = funcinst(f, op, ptrclass, v, NULL);
		}
		d->value = v;
		if (!vla) {
			f->end = end;
			funcinst_startmode = saved;
		}
	}
}

static void
emitmemcall(struct func *f, const char *name, struct value *dst,
            struct value *src, unsigned long long size)
{
	struct type *pt = mkpointertype(&typevoid, QUALNONE);
	struct value *callee, *sz;
	int pcls = qbetype(pt).base;
	int scls = qbetype(&typeulong).base;

	callee = xmalloc(sizeof(*callee));
	*callee = (struct value){.kind = VALUE_GLOBAL|VALUE_EXTERN,
	                         .u.name = (char *)name};
	funcinst(f, ICALL, 0, callee, NULL);
	funcinst(f, IARG, pcls, dst, NULL);
	if (src)
		funcinst(f, IARG, pcls, src, NULL);
	else
		funcinst(f, IARG, qbetype(&typeint).base, mkintconst(0), NULL);
	sz = mkintconst(size);
	funcinst(f, IARG, scls, sz, NULL);
}

static struct value *
addoff(struct func *f, struct value *p, unsigned long long off)
{
	if (!off)
		return p;
	return funcinst(f, IADD, ptrclass, p, mkintconst(off));
}

static void
copymem_const(struct func *f, struct value *dst, struct value *src,
              unsigned long long size)
{
	static const int widths[] = { 8, 4, 2, 1 };
	unsigned long long off = 0;
	int w;

	for (w = 0; w < 4; w++) {
		int ws = widths[w];
		while (size - off >= (unsigned long long)ws) {
			struct value *s = addoff(f, src, off);
			struct value *d = addoff(f, dst, off);
			struct value *tmp;
			enum instkind ld, st;
			int cls;

			switch (ws) {
			case 8: ld = ILOADL; st = ISTOREL; cls = 'l'; break;
			case 4: ld = ILOADW; st = ISTOREW; cls = 'w'; break;
			case 2: ld = ILOADUH; st = ISTOREH; cls = 'w'; break;
			default: ld = ILOADUB; st = ISTOREB; cls = 'w'; break;
			}
			tmp = funcinstv(f, ld, cls, s, NULL, 0);
			funcinstv(f, st, 0, tmp, d, 0);
			off += (unsigned long long)ws;
		}
	}
}

static void
setmem_const(struct func *f, struct value *dst, unsigned char c,
             unsigned long long size, int vol)
{
	static const int widths[] = { 8, 4, 2, 1 };
	unsigned long long off = 0;
	int w;

	for (w = 0; w < 4; w++) {
		int ws = widths[w];
		unsigned long long pat = 0;
		enum instkind st;
		int i;

		for (i = 0; i < ws; i++)
			pat = (pat << 8) | c;
		switch (ws) {
		case 8: st = ISTOREL; break;
		case 4: st = ISTOREW; break;
		case 2: st = ISTOREH; break;
		default: st = ISTOREB; break;
		}
		while (size - off >= (unsigned long long)ws) {
			struct value *d = addoff(f, dst, off);
			funcinstv(f, st, 0, mkintconst(pat), d, vol);
			off += (unsigned long long)ws;
		}
	}
}

static bool
type_has_volatile(struct type *t)
{
	struct member *m;

	if (!t)
		return false;
	if (t->qual & QUALVOLATILE)
		return true;
	if (t->kind == TYPEARRAY)
		return type_has_volatile(t->base);
	if (t->kind == TYPESTRUCT || t->kind == TYPEUNION) {
		for (m = t->u.structunion.members; m; m = m->next)
			if ((m->qual & QUALVOLATILE) || type_has_volatile(m->type))
				return true;
	}
	return false;
}

static void
funccopy(struct func *f, struct value *dst, struct value *src,
         unsigned long long size, int align, int srcvol, int dstvol)
{
	enum instkind load, store;
	int class, ws;
	struct value *tmp, *s, *d;
	unsigned long long off;

	if (size == 0)
		return;
	if (size >= 64 && !srcvol && !dstvol) {
		emitmemcall(f, "memcpy", dst, src, size);
		return;
	}
	if (!srcvol && !dstvol) {
		copymem_const(f, dst, src, size);
		return;
	}
	off = 0;
	while (off < size) {
		unsigned long long rem = size - off;

		if (align >= 8 && rem >= 8) {
			load = ILOADL; store = ISTOREL; class = 'l'; ws = 8;
		} else if (align >= 4 && rem >= 4) {
			load = ILOADW; store = ISTOREW; class = 'w'; ws = 4;
		} else if (align >= 2 && rem >= 2) {
			load = ILOADUH; store = ISTOREH; class = 'w'; ws = 2;
		} else {
			load = ILOADUB; store = ISTOREB; class = 'w'; ws = 1;
		}
		s = addoff(f, src, off);
		d = addoff(f, dst, off);
		tmp = funcinstv(f, load, class, s, NULL, srcvol);
		funcinstv(f, store, 0, tmp, d, dstvol);
		off += (unsigned long long)ws;
	}
}

static struct value *
funcstore(struct func *f, struct type *t, enum typequal tq, struct lvalue lval,
          struct value *v, enum typequal srcq)
{
	struct value *r;
	enum typeprop tp;
	unsigned long long mask;
	struct qbetype qt;
	int bits;

	/* Cproc-Linux patch: volatile stores are emitted with the QBE
	 * `volatile` keyword instead of being rejected. */
	if (tq & QUALCONST)
		error(&tok.loc, "cannot store to 'const' object");
	tp = t->prop;
	assert(!lval.bits.before && !lval.bits.after || tp & PROPINT);
	r = v;
	switch (t->kind) {
	case TYPESTRUCT:
	case TYPEUNION:
	case TYPEARRAY: {
		bool tv = type_has_volatile(t);
		int sv = (srcq & QUALVOLATILE) || tv;
		int dv = (tq & QUALVOLATILE) || tv;

		funccopy(f, lval.addr, v, t->size, t->align, sv, dv);
		break;
	}
	case TYPEINT128: {
		int sv = (srcq & QUALVOLATILE) != 0;
		int dv = (tq & QUALVOLATILE) != 0;

		funccopy(f, lval.addr, v, 16, 16, sv, dv);
		break;
	}
	case TYPEPOINTER:
		t = &typeulong;
		/* fallthrough */
	default:
		assert(tp & PROPSCALAR);
		qt = qbetype(t);
		bits = lval.bits.before + lval.bits.after;
		if (bits) {
			mask = 0xffffffffffffffffu >> 64 - t->size * 8 + bits << lval.bits.before;
			v = funcinst(f, ISHL, qt.base, v, mkintconst(lval.bits.before));
			r = funcbits(f, t, v, lval.bits);
			v = funcinst(f, IAND, qt.base, v, mkintconst(mask));
			v = funcinst(f, IOR, qt.base, v,
				funcinst(f, IAND, qt.base,
					funcinstv(f, qt.load, qt.base, lval.addr, NULL, (tq & QUALVOLATILE) != 0),
					mkintconst(~mask)
				)
			);
		}
		funcinstv(f, qt.store, 0, v, lval.addr, (tq & QUALVOLATILE) != 0);
		break;
	}
	return r;
}

static struct value *
funcload(struct func *f, struct type *t, enum typequal tq, struct lvalue lval)
{
	struct value *v;
	struct qbetype qt;

	switch (t->kind) {
	case TYPESTRUCT:
	case TYPEUNION:
	case TYPEARRAY:
	case TYPEINT128:
		return lval.addr;
	}
	qt = qbetype(t);
	/* Cproc-Linux patch: volatile loads get the QBE `volatile` keyword.
	 * Pointer loads on ILP32 are plain loadw (w result, matching
	 * the w pointer-value class; see qbetype). */
	v = funcinstv(f, qt.load, qt.base, lval.addr, NULL, (tq & QUALVOLATILE) != 0);
	return funcbits(f, t, v, lval.bits);
}

struct func *
mkfunc(struct decl *decl, char *name, struct type *t, struct scope *s)
{
	struct func *f;
	struct decl *d;
	struct value *v;

	f = xalloc(sizeof(*f));
	memset(f, 0, sizeof(*f));
	f->decl = decl;
	f->root = NULL;
	f->pendinggotos = NULL;
	f->deferred = NULL;
	f->name = name;
	f->type = t;
	f->start = f->end = mkblock("start");
	f->lastid = 0;
	mapinit(&f->gotos, 8);
	emittype(t->base);

	/* allocate space for parameters */
	f->paramtemps = xreallocarray(NULL, t->u.func.nparam, sizeof *f->paramtemps);
	for (d = t->u.func.params, v = f->paramtemps; d; d = d->next, ++v) {
		emittype(d->type);
		functemp(f, v);
		if(!d->name)
			continue;
		if (d->type->value) {
			d->value = v;
		} else {
			funcalloc(f, d);
			/* Initializing a parameter's local slot is not a
			 * modification of a const-qualified object; only
			 * preserve volatile for the storing itself. */
			funcstore(f, d->type, d->qual & QUALVOLATILE,
			          (struct lvalue){d->value}, v, QUALNONE);
		}
	}

	t = mkarraytype(&typechar, QUALCONST, strlen(name) + 1);
	d = mkdecl("__func__", DECLOBJECT, t, QUALNONE, LINKNONE);
	d->u.obj.storage = SDSTATIC;
	d->value = mkglobal(d);
	scopeputdecl(s, d);
	f->namedecl = d;

	funclabel(f, mkblock("body"));

	return f;
}

struct func *
mkstmtfunc(struct func *outer)
{
	struct func *f;

	f = xalloc(sizeof(*f));
	memset(f, 0, sizeof(*f));
	f->root = outer->root ? outer->root : outer;
	f->name = f->root->name;
	/* A statement expression may contain `return'; it returns from the
	 * enclosing function, so it needs the outer function's type/decl. */
	f->type = outer->type;
	f->decl = outer->decl;
	f->start = f->end = mkblock("stmt_start");
	mapinit(&f->gotos, 4);
	return f;
}

/* Splice a deferred statement-expression function into f at the current
 * emission point.  Allocations move to f's entry block; the body's blocks
 * become the continuation of the current block. */
void
funcemitsub(struct func *f, struct func *sub)
{
	struct block *b = f->end;
	struct inst **ip;
	size_t n, w = 0;

	funcresolvegotos(sub);
	ip = sub->start->insts.val;
	n = sub->start->insts.len / sizeof *ip;
	for (size_t i = 0; i < n; i++) {
		enum instkind k = ip[i]->kind;
		if (k == IALLOC4 || k == IALLOC8 || k == IALLOC16) {
			arrayaddptr(&f->start->insts, ip[i]);
		} else {
			ip[w++] = ip[i];
		}
	}
	sub->start->insts.len = w * sizeof *ip;

	if (b->jump.kind) {
		funclabel(f, mkblock("stmt_dead"));
		b = f->end;
	}
	b->jump.kind = JUMP_JMP;
	b->jump.blk[0] = sub->start;
	b->next = sub->start;
	f->end = sub->end;
}

struct func *
mkdummyfunc(void)
{
	static struct decl dd;
	static struct type dt;
	struct func *f;

	f = xalloc(sizeof(*f));
	f->decl = &dd;
	f->root = NULL;
	f->pendinggotos = NULL;
	f->namedecl = NULL;
	f->name = "<dead>";
	f->type = &dt;
	f->start = f->end = mkblock("dead_start");
	f->lastid = 0;
	mapinit(&f->gotos, 8);
	return f;
}

void
delfunc(struct func *f)
{
	struct block *b;
	struct inst **inst;

	while (b = f->start) {
		f->start = b->next;
		free(b->insts.val);
	}
	mapfree(&f->gotos, free);
}

struct type *
functype(struct func *f)
{
	return f->type;
}

void
funclabel(struct func *f, struct block *b)
{
	f->end->next = b;
	f->end = b;
}

struct block *
funcgetend(struct func *f)
{
	return f->end;
}

void
funcsetend(struct func *f, struct block *b)
{
	f->end = b;
}

void
funcappendchain(struct func *f, struct block *head, struct block *tail)
{
	f->end->next = head;
	f->end = tail;
}

void
funcjmp(struct func *f, struct block *l)
{
	struct block *b = f->end;

	if (!b->jump.kind) {
		b->jump.kind = JUMP_JMP;
		b->jump.blk[0] = l;
	}
}

void
funcjnz(struct func *f, struct value *v, struct type *t, struct block *l1, struct block *l2)
{
	struct block *b = f->end;

	if (b->jump.kind)
		return;
	if (v->kind == VALUE_INTCONST) {
		funcjmp(f, v->u.i ? l1 : l2);
		return;
	}
	if (t && t->kind == TYPEINT128) {
		/* true when either 64-bit word is non-zero; compare each word
		 * before branching because QBE's jnz tests the low 32 bits. */
		struct value *lo = int128word(f, v, 0);
		struct value *hi = int128word(f, v, 1);
		v = funcinst(f, IOR, 'w',
			funcinst(f, ICNEL, 'w', lo, mkintconst(0)),
			funcinst(f, ICNEL, 'w', hi, mkintconst(0)));
		t = NULL;
	}
	if (t && v->kind != VALUE_INTCONST) {
		assert(t->prop & PROPSCALAR);
		/*
		Ideally we would just do this conversion unconditionally,
		but QBE is not currently able to optimize the conversion
		away for int.
		*/
		if (t->prop & PROPINT && t->size < 4)
			v = convert(f, &typeint, t, v);
		else if (t->prop & PROPFLOAT || t->size > 4 ||
		         (t->size == 4 && v->cls == 'l'))
			v = convert(f, &typebool, t, v);
	}
	b->jump.kind = JUMP_JNZ;
	b->jump.arg = v;
	b->jump.blk[0] = l1;
	b->jump.blk[1] = l2;
}

void
funcret(struct func *f, struct value *v)
{
	struct block *b = f->end;

	if (!b->jump.kind) {
		b->jump.kind = JUMP_RET;
		b->jump.arg = v;
	}
}

/* Return from an expanded inline body: store the result in the call's
 * result slot and branch to its continuation block. */
void
funcinlret(struct func *f, struct value *v)
{
	struct block *b = f->end;

	if (b->jump.kind)
		return;
	if (inlcur && inlcur->slot && v) {
		v = convert(f, &typeulong, inlcur->rettype, v);
		funcinst(f, ISTOREL, 0, v, inlcur->slot);
	}
	if (inlcur)
		funcjmp(f, inlcur->cont);
	else
		funcret(f, v);
}

void
funchlt(struct func *f)
{
	struct block *b = f->end;

	if (!b->jump.kind)
		b->jump.kind = JUMP_HLT;
}

struct gotolabel *
funcgoto(struct func *f, char *name)
{
	struct gotolabel *g;
	struct func *rf = f->root ? f->root : f;
	struct mapkey key;
	size_t idx;

	mapkey(&key, name, strlen(name));
	if (mapput(&rf->gotos, &key, &idx)) {
		g = xmalloc(sizeof(*g));
		g->label = mkblock(name);
		g->scope = NULL;
		rf->gotos.vals[idx].p = g;
	}

	return rf->gotos.vals[idx].p;
}

void
funcruncleanup(struct func *f, struct scope *s)
{
	struct cleanup *c;

	if (!f || !s)
		return;
	/* Scope cleanup list is in reverse declaration order already. */
	for (c = s->cleanups; c; c = c->next) {
		struct decl *d = c->decl;
		struct value *callee;

		if (!d || !d->cleanupfn || !d->value)
			continue;
		callee = d->cleanupfn->value;
		if (!callee)
			continue;
		funcinst(f, ICALL, 0, callee, NULL);
		funcinst(f, IARG, 'l', d->value, NULL);
	}
}

void
funcgotoscope(struct func *f, struct gotolabel *g, struct scope *s)
{
	struct pendinggoto *pg = xmalloc(sizeof(*pg));

	pg->blk = f->end;
	pg->scope = s;
	pg->go = g;
	pg->next = f->pendinggotos;
	f->pendinggotos = pg;
	funcjmp(f, g->label);
}

static bool
scopeinchain(struct scope *s, struct scope *anc)
{
	for (; s; s = s->parent)
		if (s == anc)
			return true;
	return false;
}

void
funcnoteinline(struct func *f)
{
	struct decl *d = f->decl;
	struct decl *pd;
	unsigned long long bit;
	int pi = 0;

	for (pd = f->type->u.func.params; pd; pd = pd->next, pi++) {
		if (pi >= 64)
			break;
		bit = 1ull << pi;
		if (pd->u.obj.modified || pd->u.obj.addrtaken)
			d->u.func.parammod |= bit;
		if (pd->u.obj.asmoutmodified)
			d->u.func.paramasmout |= bit;
	}
}

void
funcresolvegotos(struct func *f)
{
	struct pendinggoto *pg;

	while ((pg = f->pendinggotos)) {
		struct block *save = f->end;
		bool ssave = funcinst_startmode;
		struct scope *cur = pg->scope;
		struct scope *target = pg->go ? pg->go->scope : NULL;
		struct scope *stop = NULL;

		f->pendinggotos = pg->next;
		if (target) {
			/* Jumping out of nested scopes runs their cleanups;
			 * jumps into another branch of a shared parent (e.g.
			 * scoped_guard's goto from a statement expression)
			 * must keep the shared ancestor's cleanups alive. */
			for (cur = pg->scope; cur; cur = cur->parent)
				if (scopeinchain(target, cur)) {
					stop = cur;
					break;
				}
		}
		f->end = pg->blk;
		funcinst_startmode = true;
		for (cur = pg->scope; cur && cur != stop; cur = cur->parent)
			funcruncleanup(f, cur);
		f->end = save;
		funcinst_startmode = ssave;
		free(pg);
	}
}

static struct lvalue
funclval(struct func *f, struct expr *e)
{
	struct lvalue lval = {0};
	struct decl *d;

	if (e->kind == EXPRBITFIELD) {
		lval.bits = e->u.bitfield.bits;
		e = e->base;
	}
	switch (e->kind) {
	case EXPRIDENT:
		d = e->u.ident.decl;
		if (d->kind != DECLOBJECT && d->kind != DECLFUNC)
			error(&tok.loc, "identifier '%s' is not an object or function", d->name);
			{
			struct func *rf = f->root ? f->root : f;
			if (d == rf->namedecl) {
				fputs("data ", stdout);
				emitname(d->value);
				printf(" = { b \"%s\", b 0 }\n", rf->name);
				rf->namedecl = NULL;
			}
		}
		lval.addr = d->value;
		break;
	case EXPRSTRING:
		d = stringdecl(e);
		lval.addr = d->value;
		break;
	case EXPRCOMPOUND:
		if (e->toeval)
			funcexpr(f, e->toeval);
		d = e->u.compound.decl;
		funcinit(f, d, e->u.compound.init, true);
		lval.addr = d->value;
		break;
	case EXPRUNARY:
		if (e->op != TMUL)
			error(&tok.loc, "expression is not an object");
		lval.addr = funcexpr(f, e->base);
		break;
	default:
		if (e->type->kind != TYPESTRUCT && e->type->kind != TYPEUNION &&
		    e->type->kind != TYPEINT128)
			error(&tok.loc, "expression is not an object");
		lval.addr = funcexpr(f, e);
	}
	return lval;
}

/* returns the expression value in the true branch */
static bool
evalscalar(struct expr *e, unsigned long long *v)
{
	e = evalcode(e);
	if (e->kind == EXPRCONST && ((e->type->prop & PROPINT) || e->type->kind == TYPEPOINTER)) {
		*v = e->u.constant.u;
		return true;
	}
	return false;
}

struct value *
funcbranch(struct func *f, struct expr *e, struct block *bt, struct block *bf)
{
	static struct value one = {.kind = VALUE_INTCONST, .u.i = 1};
	struct expr *l, *r;
	struct value *v;
	struct block *b;
	unsigned long long cv;

	/* Maybe we we could do something for EXPRCOND as well. */
	switch (e->kind) {
	case EXPRBINARY:
		l = e->u.binary.l;
		r = e->u.binary.r;
		switch (e->op) {
		case TEQL:
		case TNEQ:
			r = evalcode(r);
			if (r->kind == EXPRCONST && r->type->prop & PROPINT && r->u.constant.u == 0) {
				if (e->op == TEQL)
					b = bt, bt = bf, bf = b;
				funcbranch(f, l, bt, bf);
				return &one;
			}
			break;
		case TLOR:
		case TLAND:
			if (evalscalar(l, &cv)) {
				if (e->op == TLAND) {
					if (cv)
						return funcbranch(f, r, bt, bf);
					funcjmp(f, bf);
					return &one;
				} else {
					if (cv) {
						funcjmp(f, bt);
						return &one;
					}
					return funcbranch(f, r, bt, bf);
				}
			}
			if (e->op == TLOR) {
				b = mkblock("logic_or");
				funcbranch(f, l, bt, b);
			} else {
				b = mkblock("logic_and");
				funcbranch(f, l, b, bf);
			}
			funclabel(f, b);
			funcbranch(f, r, bt, bf);
			return &one;
		}
		break;
	case EXPRCOMMA:
		for (e = e->base; e->next; e = e->next)
			funcexpr(f, e);
		return funcbranch(f, e, bt, bf);
	}
	if (evalscalar(e, &cv)) {
		funcjmp(f, cv ? bt : bf);
		return &one;
	}
	v = funcexpr(f, e);
	funcjnz(f, v, e->type, bt, bf);
	return v;
}
static struct value *
ovf_compare_unsigned(struct func *f, struct type *t, int op, struct value *a, struct value *b)
{
	return funcinst(f, op, 'w', a, b);
}

static struct value *
ovf_signed_lt_zero(struct func *f, struct type *t, struct value *v)
{
	return funcinst(f, t->size <= 4 ? ICSLTW : ICSLTL, 'w', v, mkintconst(0));
}

static struct value *
emit_cond_mask(struct func *f, int cls, struct value *cond)
{
	struct value *m;

	if (cls == 'l')
		cond = funcinst(f, IEXTUW, 'l', cond, NULL);
	m = funcinst(f, ISUB, cls, mkintconst(0), cond);
	return m;
}

static struct value *
emit_select_mask(struct func *f, int cls, struct value *cond, struct value *yes, struct value *no)
{
	struct value *m, *inv;

	m = emit_cond_mask(f, cls, cond);
	inv = funcinst(f, IXOR, cls, m, mkintconst(-1ull));
	return funcinst(f, IOR, cls,
		funcinst(f, IAND, cls, yes, m),
		funcinst(f, IAND, cls, no, inv));
}

static struct value *
emit_clz_ctz(struct func *f, struct value *x, int bits, int isctz)
{
	int cls = bits <= 32 ? 'w' : 'l';
	struct value *n = mkintconst(0);
	struct value *shifted, *cond, *m, *tmp;
	int shifts[] = {32, 16, 8, 4, 2, 1};
	int start = bits <= 32 ? 1 : 0;

	for (int i = start; i < 6; i++) {
		int sh = shifts[i];
		unsigned long long mask;
		if (isctz)
			mask = (1ull << sh) - 1;
		else
			mask = ((1ull << sh) - 1) << (bits - sh);
		if (bits <= 32)
			mask &= 0xffffffffull;
		cond = funcinst(f, cls == 'w' ? ICEQW : ICEQL, 'w',
			funcinst(f, IAND, cls, x, mkintconst(mask)),
			mkintconst(0));
		shifted = funcinst(f, isctz ? ISHR : ISHL, cls, x, mkintconst(sh));
		x = emit_select_mask(f, cls, cond, shifted, x);
		m = emit_cond_mask(f, cls, cond);
		tmp = funcinst(f, IAND, cls, m, mkintconst(sh));
		n = funcinst(f, IADD, cls, n, tmp);
	}
	/* x == 0 after shifts only if original was zero: result = bits */
	cond = funcinst(f, cls == 'w' ? ICEQW : ICEQL, 'w', x, mkintconst(0));
	m = emit_cond_mask(f, cls, cond);
	n = funcinst(f, IADD, cls, n, funcinst(f, IAND, cls, m, mkintconst(1)));
	return n;
}

static struct value *
emit_popcount(struct func *f, struct value *x, int bits)
{
	int cls = bits <= 32 ? 'w' : 'l';
	unsigned long long m1, m2, m4, h01;
	struct value *t;

	if (bits <= 32) {
		m1 = 0x55555555ull; m2 = 0x33333333ull;
		m4 = 0x0f0f0f0full; h01 = 0x01010101ull;
	} else {
		m1 = 0x5555555555555555ull; m2 = 0x3333333333333333ull;
		m4 = 0x0f0f0f0f0f0f0f0full; h01 = 0x0101010101010101ull;
	}
	t = funcinst(f, ISHR, cls, x, mkintconst(1));
	t = funcinst(f, IAND, cls, t, mkintconst(m1));
	x = funcinst(f, ISUB, cls, x, t);
	t = funcinst(f, ISHR, cls, x, mkintconst(2));
	t = funcinst(f, IAND, cls, t, mkintconst(m2));
	x = funcinst(f, IADD, cls, funcinst(f, IAND, cls, x, mkintconst(m2)), t);
	t = funcinst(f, ISHR, cls, x, mkintconst(4));
	x = funcinst(f, IAND, cls, funcinst(f, IADD, cls, x, t), mkintconst(m4));
	x = funcinst(f, IMUL, cls, x, mkintconst(h01));
	return funcinst(f, ISHR, cls, x, mkintconst(bits <= 32 ? 24 : 56));
}

static struct value *
emit_bswap(struct func *f, struct value *x, int bits)
{
	int cls = bits <= 32 ? 'w' : 'l';
	struct value *a, *b;

	if (bits == 16) {
		a = funcinst(f, IAND, 'w', x, mkintconst(0xff));
		a = funcinst(f, ISHL, 'w', a, mkintconst(8));
		b = funcinst(f, IAND, 'w', funcinst(f, ISHR, 'w', x, mkintconst(8)), mkintconst(0xff));
		return funcinst(f, IOR, 'w', a, b);
	}
	if (bits == 32) {
		a = funcinst(f, IAND, 'w', x, mkintconst(0xffff));
		a = funcinst(f, ISHL, 'w', a, mkintconst(16));
		b = funcinst(f, IAND, 'w', funcinst(f, ISHR, 'w', x, mkintconst(16)), mkintconst(0xffff));
		x = funcinst(f, IOR, 'w', a, b);
		a = funcinst(f, IAND, 'w', x, mkintconst(0x00ff00ff));
		a = funcinst(f, ISHL, 'w', a, mkintconst(8));
		b = funcinst(f, IAND, 'w', x, mkintconst(0xff00ff00));
		b = funcinst(f, ISHR, 'w', b, mkintconst(8));
		return funcinst(f, IOR, 'w', a, b);
	}
	/* 64-bit */
	a = funcinst(f, IAND, 'l', x, mkintconst(0x00000000ffffffffull));
	a = funcinst(f, ISHL, 'l', a, mkintconst(32));
	b = funcinst(f, IAND, 'l', x, mkintconst(0xffffffff00000000ull));
	b = funcinst(f, ISHR, 'l', b, mkintconst(32));
	x = funcinst(f, IOR, 'l', a, b);
	a = funcinst(f, IAND, 'l', x, mkintconst(0x0000ffff0000ffffull));
	a = funcinst(f, ISHL, 'l', a, mkintconst(16));
	b = funcinst(f, IAND, 'l', x, mkintconst(0xffff0000ffff0000ull));
	b = funcinst(f, ISHR, 'l', b, mkintconst(16));
	x = funcinst(f, IOR, 'l', a, b);
	a = funcinst(f, IAND, 'l', x, mkintconst(0x00ff00ff00ff00ffull));
	a = funcinst(f, ISHL, 'l', a, mkintconst(8));
	b = funcinst(f, IAND, 'l', x, mkintconst(0xff00ff00ff00ff00ull));
	b = funcinst(f, ISHR, 'l', b, mkintconst(8));
	return funcinst(f, IOR, 'l', a, b);
}

static struct value *
emit_bitop_builtin(struct func *f, struct expr *e)
{
	enum builtinkind k = e->u.builtin.kind;
	struct expr *a = e->u.builtin.arg[0];
	struct value *v;
	int bits = 32, isctz = 0, isffs = 0, ispop = 0, isbswap = 0;

	switch (k) {
	case BUILTINCLZ: bits = 32; break;
	case BUILTINCLZL: case BUILTINCLZLL: bits = 64; break;
	case BUILTINCTZ: bits = 32; isctz = 1; break;
	case BUILTINCTZL: case BUILTINCTZLL: bits = 64; isctz = 1; break;
	case BUILTINFFS: bits = 32; isctz = 1; isffs = 1; break;
	case BUILTINFFSL: case BUILTINFFSLL: bits = 64; isctz = 1; isffs = 1; break;
	case BUILTINPOPCOUNT: bits = 32; ispop = 1; break;
	case BUILTINPOPCOUNTL: case BUILTINPOPCOUNTLL: bits = 64; ispop = 1; break;
	case BUILTINBSWAP16: bits = 16; isbswap = 1; break;
	case BUILTINBSWAP32: bits = 32; isbswap = 1; break;
	case BUILTINBSWAP64: bits = 64; isbswap = 1; break;
	default: fatal("internal error: bad bit builtin");
	}
	v = funcexpr(f, a);
	if (isbswap) {
		v = convert(f, bits <= 32 ? &typeuint : &typeulong, a->type, v);
		return emit_bswap(f, v, bits);
	}
	v = convert(f, bits <= 32 ? &typeuint : &typeulong, a->type, v);
	if (ispop)
		return emit_popcount(f, v, bits);
	v = emit_clz_ctz(f, v, bits, isctz);
	if (isffs) {
		struct value *cond, *mask, *res;
		cond = funcinst(f, bits <= 32 ? ICNEW : ICNEL, 'w', v, mkintconst(0));
		/* note: v is ctz result; zero-input gave bits; ffs should be 0 */
		/* recompute based on original? original zero iff ctz >= bits */
		cond = funcinst(f, bits <= 32 ? ICULTW : ICULTL, 'w', v, mkintconst(bits));
		mask = emit_cond_mask(f, bits <= 32 ? 'w' : 'l', cond);
		res = funcinst(f, IADD, bits <= 32 ? 'w' : 'l', v, mkintconst(1));
		res = funcinst(f, IAND, bits <= 32 ? 'w' : 'l', res, mask);
		return res;
	}
	return v;
}

static struct value *
emit_libc_builtin(struct func *f, struct expr *e)
{
	const char *name;
	struct type *argtypes[3];
	int nargs = 0;
	struct value *v;
	struct expr *a;
	struct value *args[3];
	struct value *callee;

	switch (e->u.builtin.kind) {
	case BUILTINMEMCMP: name = "memcmp"; nargs = 3;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE);
		argtypes[2] = &typeulong; break;
	case BUILTINMEMCPY: name = "memcpy"; nargs = 3;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE);
		argtypes[2] = &typeulong; break;
	case BUILTINMEMMOVE: name = "memmove"; nargs = 3;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE);
		argtypes[2] = &typeulong; break;
	case BUILTINMEMSET: name = "memset"; nargs = 3;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = &typeint;
		argtypes[2] = &typeulong; break;
	case BUILTINMEMCHR: name = "memchr"; nargs = 3;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = &typeint;
		argtypes[2] = &typeulong; break;
	case BUILTINSTRCPY: name = "strcpy"; nargs = 2;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE); break;
	case BUILTINSTRNCPY: name = "strncpy"; nargs = 3;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE);
		argtypes[2] = &typeulong; break;
	case BUILTINSTRCAT: name = "strcat"; nargs = 2;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE); break;
	case BUILTINSTRNCAT: name = "strncat"; nargs = 3;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE);
		argtypes[2] = &typeulong; break;
	case BUILTINSTRCMP: name = "strcmp"; nargs = 2;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE);
		argtypes[1] = mkpointertype(&typevoid, QUALNONE); break;
	case BUILTINSTRLEN: name = "strlen"; nargs = 1;
		argtypes[0] = mkpointertype(&typevoid, QUALNONE); break;
	default: fatal("internal error: bad libc builtin");
	}
	if (e->u.builtin.kind == BUILTINMEMCPY
	|| e->u.builtin.kind == BUILTINMEMSET) {
		struct expr *se = eval(e->u.builtin.arg[2]);
		unsigned long long sz;

		if (se->kind == EXPRCONST && (se->type->prop & PROPINT)
		&& se->type->size <= 8) {
			sz = se->u.constant.u;
			if (e->u.builtin.kind == BUILTINMEMSET) {
				struct expr *ve = eval(e->u.builtin.arg[1]);
				if (sz <= 64 && ve->kind == EXPRCONST
				&& (ve->type->prop & PROPINT)) {
					unsigned char c = (unsigned char)ve->u.constant.u;
					args[0] = convert(f, argtypes[0],
						e->u.builtin.arg[0]->type,
						funcexpr(f, e->u.builtin.arg[0]));
					if (sz)
						setmem_const(f, args[0], c, sz, 0);
					return convert(f, e->type,
						argtypes[0], args[0]);
				}
			} else if (sz <= 64) {
				args[0] = convert(f, argtypes[0],
					e->u.builtin.arg[0]->type,
					funcexpr(f, e->u.builtin.arg[0]));
				args[1] = convert(f, argtypes[1],
					e->u.builtin.arg[1]->type,
					funcexpr(f, e->u.builtin.arg[1]));
				if (sz)
					copymem_const(f, args[0], args[1], sz);
				return convert(f, e->type,
					argtypes[0], args[0]);
			}
		}
	}
	for (int i = 0; i < nargs; i++) {
		a = e->u.builtin.arg[i];
		args[i] = convert(f, argtypes[i], a->type, funcexpr(f, a));
	}
	callee = xmalloc(sizeof(*callee));
	*callee = (struct value){.kind = VALUE_GLOBAL|VALUE_EXTERN, .u.name = (char *)name};
	emittype(e->type);
	v = funcinst(f, ICALL, qbetype(e->type).base, callee, NULL);
	for (int i = 0; i < nargs; i++)
		funcinst(f, IARG, qbetype(argtypes[i]).base, args[i], NULL);
	return v;
}

static struct value *
emit_overflow_builtin(struct func *f, struct expr *e)
{
	enum builtinkind kind = e->u.builtin.kind;
	struct expr *ea = e->u.builtin.arg[0], *eb = e->u.builtin.arg[1], *ed = e->u.builtin.arg[2];
	struct type *t = ed->type->base;
	struct value *va, *vb, *vd, *res, *ovf, *tmp;
	int cls, isunsigned;
	char op_suf;

	if (!(t->prop & PROPINT) || t->size < 4 || t->size > 8)
		error(&tok.loc, "overflow builtin result type must be 4 or 8 byte integer");
	if (t->size <= 4)
		t = t->u.arith.issigned ? &typeint : &typeuint;
	else
		t = t->u.arith.issigned ? &typelong : &typeulong;
	cls = qbetype(t).base;
	isunsigned = !t->u.arith.issigned;
	(void)op_suf;
	va = funcexpr(f, ea);
	vb = funcexpr(f, eb);
	va = convert(f, t, ea->type, va);
	vb = convert(f, t, eb->type, vb);
	vd = funcexpr(f, ed);

	if (kind == BUILTINADDOVERFLOW) {
		res = funcinst(f, IADD, cls, va, vb);
		funcstore(f, t, QUALNONE, (struct lvalue){vd}, res, QUALNONE);
		if (isunsigned) {
			ovf = funcinst(f, t->size <= 4 ? ICULTW : ICULTL, 'w', res, va);
		} else {
			tmp = funcinst(f, IAND, cls,
				funcinst(f, IXOR, cls, va, res),
				funcinst(f, IXOR, cls, vb, res));
			ovf = ovf_signed_lt_zero(f, t, tmp);
		}
		return ovf;
	}
	if (kind == BUILTINSUBOF) {
		res = funcinst(f, ISUB, cls, va, vb);
		funcstore(f, t, QUALNONE, (struct lvalue){vd}, res, QUALNONE);
		if (isunsigned) {
			ovf = funcinst(f, t->size <= 4 ? ICULTW : ICULTL, 'w', va, vb);
		} else {
			tmp = funcinst(f, IAND, cls,
				funcinst(f, IXOR, cls, va, vb),
				funcinst(f, IXOR, cls, va, res));
			ovf = ovf_signed_lt_zero(f, t, tmp);
		}
		return ovf;
	}
	/* multiplication */
	res = funcinst(f, IMUL, cls, va, vb);
	funcstore(f, t, QUALNONE, (struct lvalue){vd}, res, QUALNONE);
	if (isunsigned) {
		struct block *bz = mkblock("mul_ovf_zero");
		struct block *bc = mkblock("mul_ovf_calc");
		struct block *bj = mkblock("mul_ovf_join");
		struct value *cmp, *q, *ne;

		cmp = funcinst(f, t->size <= 4 ? ICEQW : ICEQL, 'w', va, mkintconst(0));
		funcjnz(f, cmp, NULL, bz, bc);
		funclabel(f, bz);
		funcjmp(f, bj);
		funclabel(f, bc);
		q = funcinst(f, IUDIV, cls, res, va);
		ne = funcinst(f, t->size <= 4 ? ICNEW : ICNEL, 'w', q, vb);
		funcjmp(f, bj);
		funclabel(f, bj);
		bj->phi.class = 'w';
		bj->phi.blk[0] = bz;
		bj->phi.val[0] = mkintconst(0);
		bj->phi.blk[1] = bc;
		bj->phi.val[1] = ne;
		functemp(f, &bj->phi.res);
		return &bj->phi.res;
	} else {
		struct block *bz = mkblock("mul_ovf_zero");
		struct block *bn = mkblock("mul_ovf_notzero");
		struct block *bneg = mkblock("mul_ovf_neg1");
		struct block *bc = mkblock("mul_ovf_calc");
		struct block *binner = mkblock("mul_ovf_inner");
		struct block *bj = mkblock("mul_ovf_join");
		struct value *cmp, *cmp2, *q, *ne, *ismin, *inner;

		cmp = funcinst(f, t->size <= 4 ? ICEQW : ICEQL, 'w', va, mkintconst(0));
		funcjnz(f, cmp, NULL, bz, bn);
		funclabel(f, bz);
		funcjmp(f, bj);
		funclabel(f, bn);
		cmp2 = funcinst(f, t->size <= 4 ? ICEQW : ICEQL, 'w', va, mkintconst(-1ull));
		funcjnz(f, cmp2, NULL, bneg, bc);
		funclabel(f, bneg);
		if (t->size <= 4)
			ismin = funcinst(f, ICEQW, 'w', vb, mkintconst(0x80000000ull));
		else
			ismin = funcinst(f, ICEQL, 'w', vb, mkintconst(0x8000000000000000ull));
		funcjmp(f, binner);
		funclabel(f, bc);
		q = funcinst(f, IDIV, cls, res, va);
		ne = funcinst(f, t->size <= 4 ? ICNEW : ICNEL, 'w', q, vb);
		funcjmp(f, binner);
		funclabel(f, binner);
		binner->phi.class = 'w';
		binner->phi.blk[0] = bneg;
		binner->phi.val[0] = ismin;
		binner->phi.blk[1] = bc;
		binner->phi.val[1] = ne;
		functemp(f, &binner->phi.res);
		inner = &binner->phi.res;
		funcjmp(f, bj);
		funclabel(f, bj);
		bj->phi.class = 'w';
		bj->phi.blk[0] = bz;
		bj->phi.val[0] = mkintconst(0);
		bj->phi.blk[1] = binner;
		bj->phi.val[1] = inner;
		functemp(f, &bj->phi.res);
		return &bj->phi.res;
	}
}

static void zero(struct func *, struct value *, int, unsigned long long, unsigned long long, int);

static struct value *asmreadstack(struct func *, struct type *);
static struct value *asmreadframe(struct func *, struct type *, unsigned long long, bool);

static bool inline_expand(struct func *, struct expr *, struct decl *,
                         struct value **);
static bool inline_expand_inner(struct func *, struct expr *, struct decl *,
                                struct value **);
static unsigned long long expr_parammask(struct expr *, struct func *);

struct value *
funcexpr(struct func *f, struct expr *e)
{
	enum instkind op = INONE;
	struct decl *d;
	struct value *l, *r, *v, **argvals;
	struct lvalue lval;
	struct expr *arg;
	struct block *b[3];
	struct type *t, *functype;
	size_t i;

	if (e->kind == EXPRCAST || e->kind == EXPRBINARY || e->kind == EXPRUNARY) {
		struct type *et = e->type;
		if ((et->prop & (PROPINT|PROPFLOAT)) ||
		    et->kind == TYPEPOINTER || et->kind == TYPEINT128) {
			struct expr *ev = evalcode(e);
			if (ev->kind != EXPRCONST ||
			    (ev->type->prop & (PROPINT|PROPFLOAT)) ||
			    ev->type->kind == TYPEPOINTER ||
			    ev->type->kind == TYPEINT128)
				e = ev;
		}
	}
	calcvla(f, e->type);
	switch (e->kind) {
	case EXPRIDENT:
		d = e->u.ident.decl;
		switch (d->kind) {
		case DECLOBJECT:
			if (d->regname) {
				const char *rn = d->regname;
				if (rn[0] == '%')
					rn++;
				if ((cproc_target_ptrsize == 4 && strcmp(rn, "esp") == 0) ||
				    (cproc_target_ptrsize != 4 && strcmp(rn, "rsp") == 0))
					return asmreadstack(f, e->type);
			}
			return funcload(f, e->type, e->qual, (struct lvalue){d->value});
		case DECLCONST:  return d->value;
		default:
			fatal("unimplemented declaration kind %d", d->kind);
		}
		break;
	case EXPRCONST:
		t = e->type;
		if (t->kind == TYPEINT128)
			return mkint128(f, mkintconst(e->u.constant.u),
			               mkintconst(e->consthi));
		if (t->prop & PROPINT || t->kind == TYPEPOINTER)
			return mkintconst(e->u.constant.u);
#ifndef CPROC_NO_FLOAT
		if (t->prop & PROPFLOAT)
			return mkfltconst(t->size == 4 ? VALUE_FLTCONST : VALUE_DBLCONST,
			                 e->u.constant.f);
#endif
		fatal("unsupported constant type");
	case EXPRBITFIELD:
	case EXPRCOMPOUND:
		lval = funclval(f, e);
		return funcload(f, e->type, e->qual, lval);
	case EXPRINCDEC:
		lval = funclval(f, e->base);
		l = funcload(f, e->base->type, e->base->qual, lval);
		t = e->type;
		if (t->kind == TYPEINT128) {
			struct value *one = mkint128(f, mkintconst(1), mkintconst(0));
			struct value *old = mkint128(f, int128word(f, l, 0),
			                              int128word(f, l, 1));

			v = int128add(f, old, one, e->op == TDEC);
			v = funcstore(f, e->type, e->qual, lval, v, QUALNONE);
			return e->u.incdec.post ? old : v;
		}
		if (t->kind == TYPEPOINTER) {
			if (t->base->kind == TYPEARRAY && t->base->size == 0) {
				r = t->base->u.array.size ? t->base->u.array.size : mkintconst(0);
			} else {
				r = mkintconst(t->base->size);
			}
		} else if (t->prop & PROPINT) {
			r = mkintconst(1);
		} else if (t->prop & PROPFLOAT) {
#ifndef CPROC_NO_FLOAT
			r = mkfltconst(t->size == 4 ? VALUE_FLTCONST : VALUE_DBLCONST, 1);
#else
			r = mkfltconst(t->size == 4 ? VALUE_FLTCONST : VALUE_DBLCONST, 0x3ff0000000000000ull);
#endif
		} else {
			fatal("not a scalar");
		}
		v = funcinst(f, e->op == TINC ? IADD : ISUB, qbetype(t).base, l, r);
		v = funcstore(f, e->type, e->qual, lval, v, QUALNONE);
		return e->u.incdec.post ? l : v;
	case EXPRCALL:
		{
			struct expr *ce0 = e->base;
			struct decl *td0 = NULL;

			if (ce0->kind == EXPRUNARY && ce0->op == TBAND)
				ce0 = ce0->base;
			if (ce0->kind == EXPRIDENT &&
			    ce0->u.ident.decl->kind == DECLFUNC)
				td0 = ce0->u.ident.decl;
			if (td0 && td0->u.func.alwaysinline && !td0->defined &&
			    !td0->u.func.bodytoks &&
			    f && f->decl && f->decl != td0)
				f->decl->u.func.deferbody = true;
			if (td0 && td0->u.func.needsinline &&
			    td0->u.func.bodytoks && td0->u.func.nbodytoks) {
				struct value *iv = NULL;

				if (inline_expand(f, e, td0, &iv))
					return iv;
			}
		}
		/* cproc-linux: recognize ordinary calls to the standard
		 * memory primitives; GCC folds constant-size calls to
		 * inline stores/moves (the kernel has ~1k such calls). */
		{
			struct expr *ce0 = e->base;
			struct decl *d0 = NULL;

			if (ce0->kind == EXPRUNARY && ce0->op == TBAND)
				ce0 = ce0->base;
			if (ce0->kind == EXPRIDENT
			&& ce0->u.ident.decl->kind == DECLFUNC)
				d0 = ce0->u.ident.decl;
			if (d0 && d0->linkage == LINKEXTERN
			&& e->u.call.nargs == 3
			&& (!strcmp(d0->name, "memcpy")
			    || !strcmp(d0->name, "memset"))) {
				struct expr *a0 = e->u.call.args;
				struct expr *a1 = a0 ? a0->next : NULL;
				struct expr *a2 = a1 ? a1->next : NULL;
				struct expr *se = a2 ? eval(a2) : NULL;
				unsigned long long sz = 0;
				int ok = se && se->kind == EXPRCONST
					&& (se->type->prop & PROPINT)
					&& se->type->size <= 8;

				if (ok) {
					sz = se->u.constant.u;
					ok = sz <= 64;
				}
				if (ok && !strcmp(d0->name, "memset")) {
					struct expr *ve = eval(a1);
					if (ve->kind == EXPRCONST
					&& (ve->type->prop & PROPINT)) {
						unsigned char c = (unsigned char)ve->u.constant.u;
						struct value *dv = funcexpr(f, a0);
						if (sz)
							setmem_const(f, dv, c, sz, 0);
						return dv;
					}
				} else if (ok) {
					struct value *dv = funcexpr(f, a0);
					struct value *sv = funcexpr(f, a1);
					if (sz)
						copymem_const(f, dv, sv, sz);
					return dv;
				}
			}
		}
		argvals = xreallocarray(NULL, e->u.call.nargs, sizeof(argvals[0]));
		for (arg = e->u.call.args, i = 0; arg; arg = arg->next, ++i) {
			emittype(arg->type);
			argvals[i] = funcexpr(f, arg);
		}
		{
			struct decl *target = NULL;
			struct expr *ce = e->base;
			if (ce->kind == EXPRUNARY && ce->op == TBAND)
				ce = ce->base;
			if (ce->kind == EXPRIDENT && ce->u.ident.decl->kind == DECLFUNC)
				target = ce->u.ident.decl;
			if (target && target->u.func.constret_valid) {
				if (target->u.func.constret_void)
					return NULL;
				return mkintconst(target->u.func.constret_val);
			}
		}
		t = e->type;
		emittype(t);
		{
			struct value *callee = funcexpr(f, e->base);
			v = funcinst(f, ICALL, qbetype(t).base, callee, t->value);
		}
		functype = e->base->type->base;
		for (arg = e->u.call.args, i = 0; arg; arg = arg->next, ++i) {
			if (functype->u.func.isvararg && i == functype->u.func.nparam)
				funcinst(f, IVARARG, 0, NULL, NULL);
			t = arg->type;
			funcinst(f, IARG, qbetype(t).base, argvals[i], t->value);
		}
		e = e->base;
		if (e->kind == EXPRUNARY && e->op == TBAND) {
			e = e->base;
			if (e->kind == EXPRIDENT && e->u.ident.decl->u.func.isnoreturn)
				funchlt(f);
		}
		return v;
	case EXPRUNARY:
		switch (e->op) {
		case TBAND:
			lval = funclval(f, e->base);
			return lval.addr;
		case TMUL:
			r = funcexpr(f, e->base);
			return funcload(f, e->type, e->qual, (struct lvalue){r});
		case TSUB:
			r = funcexpr(f, e->base);
			if (e->type->kind == TYPEINT128)
				return int128neg(f, r);
			return funcinst(f, INEG, qbetype(e->type).base, r, NULL);
		}
		fatal("internal error; unknown unary expression");
		break;
	case EXPRCAST:
		if (e->toeval)
			funcexpr(f, e->toeval);
		if (e->type->kind == TYPEUNION &&
		    !typecompatible(e->type, e->base->type)) {
			struct member *m = NULL;
			if (e->type->prop & PROPTRANSPARENT) {
				for (m = e->type->u.structunion.members; m; m = m->next)
					if (typecompatible(e->base->type, m->type))
						break;
			} else {
				for (m = e->type->u.structunion.members; m; m = m->next)
					if (typecompatible(e->base->type, m->type))
						break;
				if (!m)
					fatal("internal error; unsupported conversion");
			}
			{
				struct decl tmp;
				struct type *mt = m ? m->type : e->base->type;
				struct lvalue dst;
				memset(&tmp, 0, sizeof tmp);
				tmp.type = e->type;
				tmp.u.obj.align = e->type->align;
				funcalloc(f, &tmp);
				zero(f, tmp.value, e->type->align, 0, e->type->size, 0);
				dst.addr = tmp.value;
				v = funcexpr(f, e->base);
				funcstore(f, mt, QUALNONE, dst, v, e->base->qual);
				return tmp.value;
			}
		}
		l = funcexpr(f, e->base);
		return convert(f, e->type, e->base->type, l);
	case EXPRBINARY:
		if (e->op == TLOR || e->op == TLAND) {
			b[0] = mkblock("logic_true");
			b[1] = mkblock("logic_false");
			b[2] = mkblock("logic_join");

			funcbranch(f, e, b[0], b[1]);
			funclabel(f, b[0]);
			funcjmp(f, b[2]);
			funclabel(f, b[1]);

			b[2]->phi.class = 'w';
			b[2]->phi.blk[0] = b[0];
			b[2]->phi.val[0] = mkintconst(1);
			b[2]->phi.blk[1] = b[1];
			b[2]->phi.val[1] = mkintconst(0);
			functemp(f, &b[2]->phi.res);
			funclabel(f, b[2]);

			return &b[2]->phi.res;
		}
		l = funcexpr(f, e->u.binary.l);
		r = funcexpr(f, e->u.binary.r);
		t = e->u.binary.l->type;
		if (t->kind == TYPEPOINTER)
			t = &typeulong;
		if (t->kind == TYPEINT128) {
			switch (e->op) {
			case TADD:
			case TSUB:
				return int128add(f, l, r, e->op == TSUB);
			case TMUL:
				return int128mul(f, l, r);
			case TBAND:
				return int128bit(f, l, r, IAND);
			case TBOR:
				return int128bit(f, l, r, IOR);
			case TXOR:
				return int128bit(f, l, r, IXOR);
			case TSHL:
			case TSHR: {
				struct expr *re = evalcode(e->u.binary.r);
				bool sign = t->u.arith.issigned;

				if (re->kind == EXPRCONST)
					return int128shift_const(f, l, re->u.constant.u,
					                         e->op == TSHL, sign);
				r = convert(f, &typeulong, e->u.binary.r->type, r);
				return int128shift_var(f, l, r, e->op == TSHL, sign);
			}
			case TLESS:
			case TGREATER:
			case TLEQ:
			case TGEQ:
			case TEQL:
			case TNEQ:
				return int128cmp(f, e->op, l, r, t->u.arith.issigned);
			default:
				fatal("internal error; unsupported __int128 operator");
			}
		}
		/* Cproc-Linux patch: pointer arithmetic on ILP32 runs in w
		 * (addw; Kl address operands are admitted as Kw by
		 * usecheck and the i386 backend operates on the low
		 * halves).  No extuw needed here — dereference sites
		 * (TMUL) extend the w result to a Kl address. */
		switch (e->op) {
		case TMUL:
			op = IMUL;
			break;
		case TDIV:
			op = !(t->prop & PROPINT) || t->u.arith.issigned ? IDIV : IUDIV;
			break;
		case TMOD:
			op = t->u.arith.issigned ? IREM : IUREM;
			break;
		case TADD:
			op = IADD;
			break;
		case TSUB:
			op = ISUB;
			break;
		case TSHL:
			op = ISHL;
			break;
		case TSHR:
			op = t->u.arith.issigned ? ISAR : ISHR;
			break;
		case TBOR:
			op = IOR;
			break;
		case TBAND:
			op = IAND;
			break;
		case TXOR:
			op = IXOR;
			break;
		case TLESS:
			if (t->size <= 4)
				op = t->prop & PROPFLOAT ? ICLTS : t->u.arith.issigned ? ICSLTW : ICULTW;
			else
				op = t->prop & PROPFLOAT ? ICLTD : t->u.arith.issigned ? ICSLTL : ICULTL;
			break;
		case TGREATER:
			if (t->size <= 4)
				op = t->prop & PROPFLOAT ? ICGTS : t->u.arith.issigned ? ICSGTW : ICUGTW;
			else
				op = t->prop & PROPFLOAT ? ICGTD : t->u.arith.issigned ? ICSGTL : ICUGTL;
			break;
		case TLEQ:
			if (t->size <= 4)
				op = t->prop & PROPFLOAT ? ICLES : t->u.arith.issigned ? ICSLEW : ICULEW;
			else
				op = t->prop & PROPFLOAT ? ICLED : t->u.arith.issigned ? ICSLEL : ICULEL;
			break;
		case TGEQ:
			if (t->size <= 4)
				op = t->prop & PROPFLOAT ? ICGES : t->u.arith.issigned ? ICSGEW : ICUGEW;
			else
				op = t->prop & PROPFLOAT ? ICGED : t->u.arith.issigned ? ICSGEL : ICUGEL;
			break;
		case TEQL:
			if (t->size <= 4)
				op = t->prop & PROPFLOAT ? ICEQS : ICEQW;
			else
				op = t->prop & PROPFLOAT ? ICEQD : ICEQL;
			break;
		case TNEQ:
			if (t->size <= 4)
				op = t->prop & PROPFLOAT ? ICNES : ICNEW;
			else
				op = t->prop & PROPFLOAT ? ICNED : ICNEL;
			break;
		}
		if (op == INONE)
			fatal("internal error; unimplemented binary expression");
		v = funcinst(f, op, qbetype(e->type).base, l, r);
		if (t->kind == TYPEBITINT)
			v = funcbits(f, t, v, (struct bitfield){0});
		return v;
	case EXPRCOND:
		b[0] = mkblock("cond_true");
		b[1] = mkblock("cond_false");
		b[2] = mkblock("cond_join");

		v = funcbranch(f, e->base, b[0], b[1]);

		funclabel(f, b[0]);
		if (e->u.cond.t != e->base)
			v = funcexpr(f, e->u.cond.t);
		b[2]->phi.val[0] = convert(f, e->type, e->u.cond.t->type, v);
		b[2]->phi.blk[0] = f->end;
		funcjmp(f, b[2]);

		funclabel(f, b[1]);
		v = funcexpr(f, e->u.cond.f);
		b[2]->phi.val[1] = convert(f, e->type, e->u.cond.f->type, v);
		b[2]->phi.blk[1] = f->end;

		funclabel(f, b[2]);
		if (e->type == &typevoid)
			return NULL;
		functemp(f, &b[2]->phi.res);
		b[2]->phi.class = qbetype(e->type).base;
		return &b[2]->phi.res;
	case EXPRASSIGN:
		r = funcexpr(f, e->u.assign.r);
		if (e->u.assign.l->kind == EXPRTEMP) {
			e->u.assign.l->u.temp = r;
		} else {
			lval = funclval(f, e->u.assign.l);
			r = funcstore(f, e->u.assign.l->type, e->u.assign.l->qual, lval, r,
			              e->u.assign.r->qual);
		}
		return r;
	case EXPRCOMMA:
		for (e = e->base; e->next; e = e->next)
			funcexpr(f, e);
		return funcexpr(f, e);
	case EXPRBUILTIN:
		switch (e->u.builtin.kind) {
		case BUILTINVASTART:
			l = funcexpr(f, e->base);
			funcinst(f, IVASTART, 0, l, NULL);
			break;
		case BUILTINVAARG:
			if (e->toeval)
				funcexpr(f, e->toeval);
			/* https://todo.sr.ht/~mcf/cproc/52 */
			if (!(e->type->prop & PROPSCALAR))
				error(&tok.loc, "va_arg with non-scalar type is not yet supported");
			l = funcexpr(f, e->base);
			return funcinst(f, IVAARG, qbetype(e->type).base, l, NULL);
		case BUILTINALLOCA:
			l = funcexpr(f, e->base);
			return funcinst(f, IALLOC16, ptrclass, l, NULL);
		case BUILTINFRAMEADDR:
			return asmreadframe(f, e->type,
				e->base->kind == EXPRCONST ? e->base->u.constant.u : 0,
				false);
		case BUILTINUNREACHABLE:
			funchlt(f);
			return NULL;
		case BUILTINADDOVERFLOW:
		case BUILTINSUBOF:
		case BUILTINMULOF:
			return emit_overflow_builtin(f, e);
		case BUILTINCLZ: case BUILTINCLZL: case BUILTINCLZLL:
		case BUILTINCTZ: case BUILTINCTZL: case BUILTINCTZLL:
		case BUILTINFFS: case BUILTINFFSL: case BUILTINFFSLL:
		case BUILTINPOPCOUNT: case BUILTINPOPCOUNTL: case BUILTINPOPCOUNTLL:
		case BUILTINBSWAP16: case BUILTINBSWAP32: case BUILTINBSWAP64:
			return emit_bitop_builtin(f, e);
		case BUILTINPREFETCH:
			/* Arguments are evaluated for side effects; the
			 * prefetch hint itself is allowed to be a no-op. */
			for (int i = 0; i < 3 && e->u.builtin.arg[i]; i++)
				funcexpr(f, e->u.builtin.arg[i]);
			return NULL;
		case BUILTINTRAP:
			funchlt(f);
			return NULL;
		case BUILTINRETADDR:
			return asmreadframe(f, e->type,
				e->base && e->base->kind == EXPRCONST ? e->base->u.constant.u : 0,
				true);
		case BUILTINMEMCMP:
		case BUILTINMEMCPY:
		case BUILTINMEMSET:
		case BUILTINMEMMOVE:
		case BUILTINMEMCHR:
		case BUILTINSTRCPY:
		case BUILTINSTRNCPY:
		case BUILTINSTRCAT:
		case BUILTINSTRNCAT:
		case BUILTINSTRCMP:
		case BUILTINSTRLEN:
			return emit_libc_builtin(f, e);
		default:
			fatal("internal error: unimplemented builtin");
		}
		return NULL;
	case EXPRTEMP:
		if (e->subfn) {
			funcemitsub(f, e->subfn);
			e->subfn = NULL;
		}
		return e->u.temp;
	case EXPRSIZEOF:
		t = e->u.szof.type;
		assert(t->kind == TYPEARRAY);
		calcvla(f, t);
		/* if the sizeof operand has VLA type, we must evaluate it */
		if (e->base)
			funcexpr(f, e->base);
		if (!t->u.array.size)
			return mkintconst(t->size);
		return t->u.array.size;
	}
	fatal("unimplemented expression %d", e->kind);
	return NULL;
}

static void
zero(struct func *func, struct value *addr, int align, unsigned long long offset,
     unsigned long long end, int vol)
{
	struct value *tmp;

	if (align < 1)
		align = 1;
	if (align > 8)
		align = 8;
	if (end > offset && end - offset >= 64 && !vol) {
		tmp = offset ? funcinst(func, IADD, ptrclass, addr,
		                       mkintconst(offset)) : addr;
		emitmemcall(func, "memset", tmp, NULL, end - offset);
		return;
	}
	if (end > offset)
		setmem_const(func, addoff(func, addr, offset), 0, end - offset, vol);
}

void
funcinit(struct func *func, struct decl *d, struct init *init, bool hasinit)
{
	struct lvalue dst;
	struct value *src, *v;
	unsigned long long offset = 0, max = 0;
	size_t i, w;
	int dv = (d->qual & QUALVOLATILE) || type_has_volatile(d->type);
	enum typequal dstq = dv ? QUALVOLATILE : QUALNONE;
	bool hasnext;

	if (!d->value)
		funcalloc(func, d);
	if (!hasinit)
		return;
	for (; init; init = init->next) {
		hasnext = init->next != NULL;
		zero(func, d->value, d->type->align, offset, init->start, dv);
		dst.bits = init->bits;
		if (init->expr->kind == EXPRSTRING) {
			w = init->expr->type->base->size;
			for (i = 0; i < init->expr->u.string.size && i * w < init->end - init->start; ++i) {
				v = mkintconst(init->start + i * w);
				dst.addr = funcinst(func, IADD, ptrclass, d->value, v);
				switch (w) {
				case 1: v = mkintconst(((unsigned char *)init->expr->u.string.data)[i]); break;
				case 2: v = mkintconst(((uint_least16_t *)init->expr->u.string.data)[i]); break;
				case 4: v = mkintconst(((uint_least32_t *)init->expr->u.string.data)[i]); break;
				}
				funcstore(func, init->expr->type->base, dstq, dst, v, QUALNONE);
			}
			offset = init->start + i * w;
		} else {
			if (offset < init->end && (dst.bits.before || dst.bits.after))
				zero(func, d->value, d->type->align, offset, init->end, dv);
			dst.addr = d->value;
			/*
			QBE's memopt does not eliminate the store for ptr + 0,
			so only emit the add if the offset is non-zero
			*/
			if (init->start > 0)
				dst.addr = funcinst(func, IADD, ptrclass, dst.addr, mkintconst(init->start));
			/*
			 * cproc-linux: remember a scalar object initialised with
			 * a constant.  asm "i" operands may then use the value,
			 * matching GCC's constant propagation into asm operands
			 * (which the kernel depends on for WARN flag words that
			 * GCC folds through a local __flags variable).
			 */
			if (!hasnext && !dv && d->u.obj.storage == SDAUTO &&
			    !d->u.obj.constinit_valid && d->type->size > 0 &&
			    d->type->size <= 8 &&
			    ((d->type->prop & PROPINT) ||
			     d->type->kind == TYPEPOINTER) &&
			    init->start == 0 && init->end == d->type->size &&
			    !init->bits.before && !init->bits.after) {
				struct expr *ce = eval(init->expr);
				struct asmimm im;

				if (ce->kind == EXPRCONST &&
				    ((ce->type->prop & PROPINT) ||
				     ce->type->kind == TYPEPOINTER)) {
					d->u.obj.constinit_valid = true;
					d->u.obj.constinit = ce->u.constant.u;
				} else if (!asmimm_readsmutableauto(ce) &&
				           asmimm_resolve1(ce, &im, false)) {
					d->u.obj.constinit_valid = true;
					if (im.sym) {
						d->u.obj.constsym = im.sym;
						d->u.obj.constoff = im.off;
					} else {
						d->u.obj.constinit =
							(unsigned long long)im.off;
					}
				}
			}
			src = funcexpr(func, init->expr);
			funcstore(func, init->expr->type, dstq, dst, src,
			          init->expr->qual);
			offset = init->end;
		}
		if (max < offset)
			max = offset;
	}
	zero(func, d->value, d->type->align, max, d->type->size, dv);
}

static void
casesearch(struct func *f, int class, struct value *v, struct switchcase *c,
           struct block *defaultlabel, unsigned long long min,
           unsigned long long max)
{
	struct value *res, *key;
	struct block *ne, *l, *r;
	struct switchcase *lc, *rc;
	unsigned long long lmin, lmax, rmin, rmax;
	int buildl, buildr;

	if (!c || min > max) {
		funcjmp(f, defaultlabel);
		return;
	}
	if (min == max) {
		funcjmp(f, c->body);
		return;
	}
	ne = NULL;
	lc = c->node.child[0];
	rc = c->node.child[1];
	lmin = min;
	lmax = c->node.key - 1;
	rmin = c->node.key + 1;
	rmax = max;
	buildl = buildr = 0;
	if (!lc || lmin > lmax)
		l = defaultlabel;
	else if (lmin == lmax)
		l = lc->body;
	else {
		l = mkblock("switch_lt");
		buildl = 1;
	}
	if (!rc || rmin > rmax)
		r = defaultlabel;
	else if (rmin == rmax)
		r = rc->body;
	else {
		r = mkblock("switch_gt");
		buildr = 1;
	}
	key = mkintconst(c->node.key);
	if (l == r && l == defaultlabel) {
		res = funcinst(f, class == 'w' ? ICEQW : ICEQL, 'w', v, key);
		funcjnz(f, res, NULL, c->body, l);
	} else {
		ne = mkblock("switch_ne");
		res = funcinst(f, class == 'w' ? ICEQW : ICEQL, 'w', v, key);
		funcjnz(f, res, NULL, c->body, ne);
		funclabel(f, ne);
		res = funcinst(f, class == 'w' ? ICULTW : ICULTL, 'w', v, key);
		funcjnz(f, res, NULL, l, r);
	}
	if (buildl) {
		funclabel(f, l);
		casesearch(f, class, v, lc, defaultlabel, lmin, lmax);
	}
	if (buildr) {
		funclabel(f, r);
		casesearch(f, class, v, rc, defaultlabel, rmin, rmax);
	}
}

void
funcswitch(struct func *f, struct value *v, struct switchcases *c, struct block *defaultlabel)
{
	int class = qbetype(c->type).base;
	struct switchrange *r;

	/* Large case ranges are tested directly instead of being expanded
	 * into every value (e.g. case 0x70000000 ... 0x7fffffff). */
	for (r = c->ranges; r; r = r->next) {
		struct block *in = mkblock("switch_range_in");
		struct block *after = mkblock("switch_range_after");
		struct block *next = mkblock("switch_range_next");
		struct value *lo, *hi, *cmp;

		lo = mkintconst(r->lo);
		hi = mkintconst(r->hi);
		cmp = funcinst(f, class == 'w' ? ICUGEW : ICUGEL, 'w', v, lo);
		funcjnz(f, cmp, NULL, in, next);
		funclabel(f, in);
		cmp = funcinst(f, class == 'w' ? ICULEW : ICULEL, 'w', v, hi);
		funcjnz(f, cmp, NULL, r->body, after);
		funclabel(f, after);
		funcjmp(f, next);
		funclabel(f, next);
	}
	casesearch(f, class, v, c->root, defaultlabel, 0, -1);
}

/* emit */

static void
emitname(struct value *v)
{
	static const char sigil[] = {
		[VALUE_TEMP] = '%',
		[VALUE_GLOBAL] = '$',
		[VALUE_TYPE] = ':',
		[VALUE_LABEL] = '@',
	};
	int kind;

	kind = v->kind & 0xf;
	if (kind >= countof(sigil) || !sigil[kind])
		fatal("invalid value");
	ob_putc(sigil[kind]);
	if (kind == VALUE_GLOBAL && v->id)
		ob_putn(".L", 2);
	if (v->kind & VALUE_QUOTE)
		ob_putc('"');
	if (v->u.name)
		ob_puts(v->u.name);
	if (v->kind & VALUE_QUOTE)
		ob_putc('"');
	if (v->id) {
		ob_putc('.');
		ob_putu(v->id);
	}
}

static void
emitvalue(struct value *v)
{
	switch (v->kind & 0xf) {
	case VALUE_INTCONST:
		ob_putu(v->u.i);
		break;
	case VALUE_TEMP:
		ob_putn("%.", 2);
		ob_putu(v->id);
		break;
#ifndef CPROC_NO_FLOAT
	case VALUE_FLTCONST:
		printf("s_%.17g", v->u.f);
		break;
	case VALUE_DBLCONST:
		printf("d_%.17g", v->u.f);
		break;
#else
	case VALUE_FLTCONST:
	case VALUE_DBLCONST:
		fatal("floating-point constants are not supported on Cproc-Linux");
#endif
	case VALUE_GLOBAL:
		if (v->kind & VALUE_EXTERN)
			ob_putn("extern ", 7);
		if (v->kind & VALUE_THREAD)
			ob_putn("thread ", 7);
		/* fallthrough */
	default:
		emitname(v);
		break;
	}
}

static void
emitclass(int class, struct value *v)
{
	if (v && v->kind == VALUE_TYPE)
		emitname(v);
	else if (class)
		ob_putc(class);
	else
		fatal("type has no QBE representation");
}

/* XXX: need to consider _Alignas on struct members */
static void
emittype(struct type *t)
{
	static unsigned id;
	struct member *m, *other;
	struct type *sub;
	unsigned long long off;

	if (t->kind == TYPEINT128) {
		if (t->value)
			return;
		t->value = xalloc(sizeof(*t->value));
		t->value->kind = VALUE_TYPE;
		t->value->u.name = t->u.arith.issigned ? "int128" : "uint128";
		t->value->id = ++id;
		fputs("type ", stdout);
		emitname(t->value);
		/* The alignment matters: it is what makes QBE lay out
		 * enclosing struct types the same way cproc does (16-byte
		 * aligned member, size rounded to 16). */
		fputs(" = align 16 { l, l }\n", stdout);
		return;
	}
	if (t->value || t->kind != TYPESTRUCT && t->kind != TYPEUNION)
		return;
	t->value = xalloc(sizeof(*t->value));
	t->value->kind = VALUE_TYPE;
	t->value->u.name = t->u.structunion.tag;
	t->value->id = ++id;
	for (m = t->u.structunion.members; m; m = m->next) {
		for (sub = m->type; sub->kind == TYPEARRAY; sub = sub->base)
			;
		emittype(sub);
	}
	fputs("type ", stdout);
	emitname(t->value);
	if (t == targ->typevalist) {
		ob_putn(" = align ", 9);
		ob_putu((unsigned)t->align);
		ob_putn(" { ", 3);
		ob_putu(t->size);
		ob_putn(" }\n", 3);
		return;
	}
	fputs(" = { ", stdout);
	for (m = t->u.structunion.members, off = 0; m;) {
		if (t->kind == TYPESTRUCT) {
			/* look for a subsequent member with a larger storage unit */
			for (other = m->next; other; other = other->next) {
				if (other->offset >= ALIGNUP(m->offset + 1, 8))
					break;
				if (other->offset <= m->offset)
					m = other;
			}
			off = m->offset + m->type->size;
		} else {
			fputs("{ ", stdout);
		}
		for (sub = m->type; sub->kind == TYPEARRAY; sub = sub->base)
			;
		emitclass(qbetype(sub).data, sub->value);
		if (m->type->size > sub->size) {
			ob_putc(' ');
			ob_putu(m->type->size / sub->size);
		}
		if (t->kind == TYPESTRUCT) {
			fputs(", ", stdout);
			/* skip subsequent members contained within the same storage unit */
			do m = m->next;
			while (m && m->offset < off);
		} else {
			fputs(" } ", stdout);
			m = m->next;
		}
	}
	puts("}");
}

static struct inst **
emitinst(struct inst **instp, struct inst **instend)
{
	int op, first;
	struct inst *inst = *instp;

	ob_putc('\t');
	assert(inst->kind < countof(instname));
	if (inst->res.kind) {
		emitvalue(&inst->res);
		ob_putn(" =", 2);
		emitclass(inst->class, inst->arg[1]);
		ob_putc(' ');
	}
	ob_putn(instname[inst->kind], instnamelen[inst->kind]);
	ob_putc(' ');
	if (!inst->arg[0] || inst->kind == IBARRIER) {
		ob_putc('\n');
		return instp + 1;
	}
	/* Cproc-Linux patch: `loadw volatile %p` / `storew volatile %v, %p` */
	if (inst->vol)
		ob_putn("volatile ", 9);
	emitvalue(inst->arg[0]);
	++instp;
	op = inst->kind;
	switch (op) {
	case ICALL:
		ob_putc('(');
		for (first = 1; instp != instend; ++instp) {
			inst = *instp;
			if (inst->kind == IVARARG) {
				ob_putn(", ...", 5);
				continue;
			}
			if (inst->kind != IARG)
				break;
			if (first)
				first = 0;
			else
				ob_putn(", ", 2);
			emitclass(inst->class, inst->arg[1]);
			ob_putc(' ');
			emitvalue(inst->arg[0]);
		}
		ob_putc(')');
		break;
	default:
		if (inst->arg[1]) {
			ob_putn(", ", 2);
			emitvalue(inst->arg[1]);
		}
	}
	ob_putc('\n');
	return instp;
}

static void
emitjump(struct jump *j)
{
	switch (j->kind) {
	case JUMP_NONE:
		break;
	case JUMP_RET:
		ob_putn("\tret", 4);
		if (j->arg) {
			ob_putc(' ');
			emitvalue(j->arg);
		}
		ob_putc('\n');
		break;
	case JUMP_JMP:
		ob_putn("\tjmp ", 5);
		emitname(&j->blk[0]->label);
		ob_putc('\n');
		break;
	case JUMP_JNZ:
		ob_putn("\tjnz ", 5);
		emitvalue(j->arg);
		ob_putn(", ", 2);
		emitname(&j->blk[0]->label);
		ob_putn(", ", 2);
		emitname(&j->blk[1]->label);
		ob_putc('\n');
		break;
	case JUMP_HLT:
		ob_putn("\thlt\n", 5);
		break;
	default:
		assert(0);
	}
}

/* cproc-linux: inline-only function deferral/filtering.
 * Definitions with inline/always_inline/gnu_inline are captured separately
 * and emitted only if referenced from the rest of the translation unit
 * (transitively).  This avoids emitting unused header static inlines (which
 * bloat objects and break vDSO links with --no-undefined) and lets gnu_inline
 * extern inline definitions be local copies instead of duplicate globals. */
struct inlinefn {
	char *name;
	size_t namelen;
	char *body;
	size_t len;
	struct datatext *deferred;
	bool emit;
	bool used;
	struct inlinefn *next;
	struct inlinefn *hnext;
};
static struct inlinefn *inlinefns, **inlinetail = &inlinefns;
static struct inlinefn **inlinefn_buckets, **inlinefn_tails;
static size_t inlinefn_nbuckets;

static unsigned long
inlinefn_hash(const char *s, size_t n)
{
	unsigned long h = 0x811c9dc5;
	for (size_t i = 0; i < n; i++)
		h = (h ^ (unsigned char)s[i]) * 0x1000193;
	return h;
}

static void
inlinefn_buildmap(void)
{
	size_t n = 0, cap = 64;
	struct inlinefn *f;

	for (f = inlinefns; f; f = f->next)
		n++;
	while (cap < n * 2 + 1)
		cap *= 2;
	inlinefn_buckets = xreallocarray(NULL, cap, sizeof(*inlinefn_buckets));
	inlinefn_tails = xreallocarray(NULL, cap, sizeof(*inlinefn_tails));
	for (size_t i = 0; i < cap; i++)
		inlinefn_buckets[i] = inlinefn_tails[i] = NULL;
	inlinefn_nbuckets = cap;
	for (f = inlinefns; f; f = f->next) {
		size_t b = inlinefn_hash(f->name, f->namelen) & (cap - 1);
		f->hnext = NULL;
		if (!inlinefn_buckets[b])
			inlinefn_buckets[b] = f;
		else
			inlinefn_tails[b]->hnext = f;
		inlinefn_tails[b] = f;
	}
}
static FILE *realout;
static struct outbuf mainoutbuf;
static struct outbuf rawoutbuf;
static char *mainbuf;
static size_t mainlen;


static bool
is_local_slot(const char *tok, size_t toklen,
              const char **slots, const size_t *slotlens, size_t nslots)
{
	for (size_t i = 0; i < nslots; i++)
		if (slotlens[i] == toklen && memcmp(slots[i], tok, toklen) == 0)
			return true;
	return false;
}

static bool
is_const_tok(const char *tok, size_t len)
{
	if (len == 0)
		return false;
	size_t i = 0;
	if (tok[0] == '-')
		i++;
	if (i >= len)
		return false;
	for (; i < len; i++)
		if (tok[i] < '0' || tok[i] > '9')
			return false;
	return true;
}

struct qblk {
	const char *label;
	size_t label_len;
	size_t ins_start;
	size_t ins_end;
	bool reachable;
};

static void
qbe_reachable(const char *buf, size_t len, struct qblk **out, size_t *nout)
{
	struct qblk *blks = NULL;
	size_t nblks = 0, capblks = 0;
	const char *p = buf, *end = buf + len;

	*out = NULL;
	*nout = 0;
	while (p < end) {
		const char *nl = memchr(p, '\n', end - p);
		size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
		if (ll > 1 && p[0] == '@') {
			const char *ls = p;
			size_t llen = ll;
			const char *le = ls + llen;
			while (le > ls && (le[-1] == '\r' || le[-1] == ' ' || le[-1] == '\t'))
				le--;
			if (nblks >= capblks) {
				capblks = capblks ? capblks * 2 : 64;
				blks = xreallocarray(blks, capblks, sizeof(*blks));
			}
			blks[nblks].label = ls;
			blks[nblks].label_len = le - ls;
			blks[nblks].ins_start = nl ? (size_t)(nl + 1 - buf) : len;
			blks[nblks].ins_end = len;
			blks[nblks].reachable = false;
			if (nblks > 0)
				blks[nblks - 1].ins_end = (size_t)(p - buf);
			nblks++;
		}
		p = nl ? nl + 1 : end;
	}
	if (nblks == 0) {
		free(blks);
		return;
	}
	size_t *stack = xmalloc(nblks * sizeof(*stack));
	size_t nstack = 0;
	blks[0].reachable = true;
	stack[nstack++] = 0;
	while (nstack) {
		size_t bi = stack[--nstack];
		struct qblk *b = &blks[bi];
		bool has_term = false;
		const char *q = buf + b->ins_start, *bend = buf + b->ins_end;
		while (q < bend) {
			const char *nl = memchr(q, '\n', bend - q);
			size_t ll = nl ? (size_t)(nl - q) : (size_t)(bend - q);
			const char *s = q;
			size_t sl = ll;
			if (sl > 0 && s[0] == '\t') {
				s++; sl--;
			}
			const char *kw = s;
			size_t kwl = 0;
			while (kwl < sl && kw[kwl] != ' ' && kw[kwl] != '\t')
				kwl++;
			bool isbranch = false;
			if (kwl == 3 && memcmp(kw, "jmp", 3) == 0)
				isbranch = true;
			else if (kwl == 3 && memcmp(kw, "jnz", 3) == 0)
				isbranch = true;
			else if (kwl == 6 && memcmp(kw, "switch", 6) == 0)
				isbranch = true;
			if (isbranch) {
				has_term = true;
				for (size_t i = 0; i < sl; i++) {
					if (s[i] != '@')
						continue;
					size_t j = i + 1;
					while (j < sl && s[j] != ' ' && s[j] != '\t' && s[j] != ',' && s[j] != '\r')
						j++;
					size_t tl = j - i;
					for (size_t k = 0; k < nblks; k++) {
						if (!blks[k].reachable && blks[k].label_len == tl &&
						    memcmp(blks[k].label, s + i, tl) == 0) {
							blks[k].reachable = true;
							stack[nstack++] = k;
						}
					}
					i = j - 1;
				}
			} else if ((kwl == 3 && memcmp(kw, "ret", 3) == 0) ||
			           (kwl == 3 && memcmp(kw, "hlt", 3) == 0)) {
				has_term = true;
			}
			if (!nl)
				break;
			q = nl + 1;
		}
		if (!has_term && bi + 1 < nblks && !blks[bi + 1].reachable) {
			blks[bi + 1].reachable = true;
			stack[nstack++] = bi + 1;
		}
	}
	free(stack);
	*out = blks;
	*nout = nblks;
}

static void
classify_inline_body(struct func *f, const char *buf, size_t len)
{
	struct type *rt = f->type->base;
	bool retvoid = rt == &typevoid;
	bool have_ret = false;
	unsigned long long val = 0;
	struct qblk *blks;
	size_t nblks;
	const char *safe[1024];
	size_t safelen[1024], nsafe = 0;

	if (f->hasvolatileasm)
		return;
	/*
	 * A function that needs a constant argument has no usable out-of-line
	 * body: its asm statement was skipped while the body was captured,
	 * because the parameter-dependent immediate operands could not be
	 * resolved there.  The captured text is therefore not a faithful
	 * summary of the function -- most importantly, a skipped asm goto
	 * leaves its target labels reachable by fallthrough, which would make
	 * an "always returns 1" body look like a pure constant return and let
	 * call sites be folded to that constant, dropping the asm entirely.
	 */
	if (f->decl->u.func.needsinline)
		return;
	if (!retvoid && !(rt->prop & PROPINT) && rt->kind != TYPEPOINTER)
		return;
	qbe_reachable(buf, len, &blks, &nblks);
	if (!blks)
		return;
	for (size_t bi = 0; bi < nblks; bi++) {
		if (!blks[bi].reachable)
			continue;
		const char *p = buf + blks[bi].ins_start;
		const char *bend = buf + blks[bi].ins_end;
		while (p < bend) {
			const char *nl = memchr(p, '\n', bend - p);
			size_t ll = nl ? (size_t)(nl - p) : (size_t)(bend - p);
			if (ll > 0 && p[0] == '\t') {
				const char *s = p + 1;
				size_t rl = ll - 1;
				while (rl > 0 && (s[rl-1] == '\r' || s[rl-1] == ' '))
					rl--;
				/* Volatile loads/stores/asm have observable side effects. */
				for (size_t q = 0; q + 8 <= rl; q++) {
					if (memcmp(s + q, "volatile", 8) == 0 &&
					    (q == 0 || s[q-1] == ' ' || s[q-1] == '\t') &&
					    (q + 8 == rl || s[q+8] == ' ' || s[q+8] == '\t'))
						goto reject;
				}
				if (rl >= 3 && memcmp(s, "ret", 3) == 0) {
					if (have_ret)
						goto reject;
					if (rl == 3 || (rl == 4 && s[3] == ' ')) {
						if (!retvoid)
							goto reject;
						have_ret = true;
					} else if (rl > 4 && s[3] == ' ') {
						char tmp[64];
						size_t vn = rl - 4, j;
						if (retvoid || vn >= sizeof tmp)
							goto reject;
						for (j = 0; j < vn && s[4+j] >= '0' && s[4+j] <= '9'; j++)
							tmp[j] = s[4+j];
						if (j != vn)
							goto reject;
						tmp[j] = 0;
						val = strtoull(tmp, NULL, 10);
						have_ret = true;
					} else {
						goto reject;
					}
				} else if (rl >= 3 && memcmp(s, "jmp", 3) == 0 &&
				           (rl == 3 || s[3] == ' ')) {
					/* unconditional jump: target is also inspected */
				} else if (rl > 5 && memcmp(s, "store", 5) == 0) {
					const char *c = NULL, *q;
					for (q = s; q < s + rl; q++)
						if (*q == ',')
							c = q;
					if (!c)
						goto reject;
					c++;
					while (c < s + rl && (*c == ' ' || *c == '\t'))
						c++;
					if (c >= s + rl || *c != '%')
						goto reject;
					const char *de = c;
					while (de < s + rl && *de != ' ' && *de != '\t')
						de++;
					if (!is_local_slot(c, de - c, safe, safelen, nsafe))
						goto reject;
				} else if (rl > 4 && s[0] == '%') {
					bool addrsafe_dest = false;
					const char *eq = memchr(s, '=', rl);
					if (!eq)
						goto reject;
					const char *de = eq;
					while (de > s && (de[-1] == ' ' || de[-1] == '\t'))
						de--;
					const char *op = eq + 1;
					while (op < s + rl && (*op == ' ' || *op == '\t'))
						op++;
					if (op < s + rl && (*op == 'l' || *op == 'w' || *op == 's' || *op == 'd' || *op == ':'))
						op++;
					while (op < s + rl && (*op == ' ' || *op == '\t'))
						op++;
					const char *oe = op;
					while (oe < s + rl && *oe != ' ' && *oe != '\t')
						oe++;
					size_t oplen = oe - op;
					if (oplen >= 5 && memcmp(op, "alloc", 5) == 0) {
						/* local slot allocation */
						addrsafe_dest = true;
					} else if (oplen >= 4 && memcmp(op, "load", 4) == 0) {
						const char *q = oe;
						while (q < s + rl && (*q == ' ' || *q == '\t'))
							q++;
						if (q >= s + rl || *q != '%')
							goto reject;
						const char *ae = q;
						while (ae < s + rl && *ae != ' ' && *ae != '\t' && *ae != ',')
							ae++;
						if (!is_local_slot(q, ae - q, safe, safelen, nsafe))
							goto reject;
						/* A loaded value is arbitrary data (e.g. a
						 * pointer parameter spilled to a local
						 * slot), never a provably-local address. */
						addrsafe_dest = false;
					} else {
						static const char *const pureops[] = {
							"add", "sub", "mul", "and", "or", "xor",
							"shl", "shr", "sar", "copy", "neg",
							"extub", "extuh", "extuw", "extsb", "extsh", "extsw",
						};
						bool okop = false;
						for (size_t oi = 0; oi < countof(pureops); oi++) {
							size_t pl = strlen(pureops[oi]);
							if (oplen == pl && memcmp(op, pureops[oi], pl) == 0) {
								okop = true;
								break;
							}
						}
						if (!okop)
							goto reject;
						const char *q = oe;
						bool has_local = false, has_const = false;

						while (q < s + rl && (*q == ' ' || *q == '\t'))
							q++;
						while (q < s + rl) {
							const char *te = q;
							while (te < s + rl && *te != ',' && *te != ' ' && *te != '\t')
								te++;
							size_t tl = te - q;
							if (tl == 0)
								goto reject;
							if (*q == '%') {
								/* pure ops on any scalar/parameter value are
								 * side-effect-free; only addresses derived
								 * from allocs stay provably-local */
								if (is_local_slot(q, tl, safe, safelen, nsafe))
									has_local = true;
							} else if (is_const_tok(q, tl)) {
								has_const = true;
							} else if (*q == '$') {
								/* global address constant */
							} else {
								goto reject;
							}
							q = te;
							while (q < s + rl && (*q == ',' || *q == ' ' || *q == '\t'))
								q++;
						}
						if (oplen == 4 && memcmp(op, "copy", 4) == 0)
							addrsafe_dest = has_local;
						else if (oplen == 3 &&
						         (memcmp(op, "add", 3) == 0 ||
						          memcmp(op, "sub", 3) == 0))
							addrsafe_dest = has_local && has_const;
					}
					if (addrsafe_dest) {
						if (nsafe >= countof(safe))
							goto reject;
						safe[nsafe] = s;
						safelen[nsafe] = de - s;
						nsafe++;
					}
				} else {
					goto reject;
				}
			}
			if (!nl)
				break;
			p = nl + 1;
		}
	}
	if (!have_ret)
		goto reject;
	f->decl->u.func.constret_valid = true;
	f->decl->u.func.constret_void = retvoid;
	if (!retvoid)
		f->decl->u.func.constret_val = val;
reject:
	free(blks);
}

/* ------------------------------------------------------------------ */
/* Inline assembler lowering.
 *
 * QBE has no in-function asm construct, so each function-scope asm
 * statement is lowered to a call to a generated local thunk written as
 * top-level rawasm:
 *
 *   - an 8-byte-per-operand scratch block (alloc8) lives in the caller;
 *   - inputs / memory-operand addresses are stored into the block before
 *     the call, and register outputs are loaded from it afterwards;
 *   - the thunk loads inputs into fixed registers, emits the template
 *     with %-operand substitution, stores outputs and saves/restores any
 *     callee-saved register it uses or the template clobbers.
 *
 * Because the asm becomes a real call, QBE's register allocator spills
 * live values across it (all caller-saved registers are clobbered) and
 * treats it as a memory barrier for globals and escaped slots, which
 * gives "memory" clobber semantics.  asm goto labels are rewritten to
 * thunk-local stubs that record a label index in the block; the caller
 * then branches on that index.
 */

enum {
	AR_RAX, AR_RCX, AR_RDX, AR_RBX, AR_RSP, AR_RBP, AR_RSI, AR_RDI,
	AR_R8, AR_R9, AR_R10, AR_R11, AR_R12, AR_R13, AR_R14, AR_R15,
	AR_NREG
};

/* name by width: 0 = 64-bit, 1 = 32-bit, 2 = 16-bit, 3 = 8-bit */
static const char *const asmregname[AR_NREG][4] = {
	[AR_RAX] = {"rax", "eax", "ax", "al"},
	[AR_RCX] = {"rcx", "ecx", "cx", "cl"},
	[AR_RDX] = {"rdx", "edx", "dx", "dl"},
	[AR_RBX] = {"rbx", "ebx", "bx", "bl"},
	[AR_RSP] = {"rsp", "esp", "sp", "spl"},
	[AR_RBP] = {"rbp", "ebp", "bp", "bpl"},
	[AR_RSI] = {"rsi", "esi", "si", "sil"},
	[AR_RDI] = {"rdi", "edi", "di", "dil"},
	[AR_R8]  = {"r8", "r8d", "r8w", "r8b"},
	[AR_R9]  = {"r9", "r9d", "r9w", "r9b"},
	[AR_R10] = {"r10", "r10d", "r10w", "r10b"},
	[AR_R11] = {"r11", "r11d", "r11w", "r11b"},
	[AR_R12] = {"r12", "r12d", "r12w", "r12b"},
	[AR_R13] = {"r13", "r13d", "r13w", "r13b"},
	[AR_R14] = {"r14", "r14d", "r14w", "r14b"},
	[AR_R15] = {"r15", "r15d", "r15w", "r15b"},
};

static const int asmregalloc[] = {
	AR_RAX, AR_RCX, AR_RDX, AR_RSI, AR_RDI,
	AR_R8, AR_R9, AR_R10, AR_R11,
	AR_RBX, AR_R12, AR_R13, AR_R14, AR_R15,
};

#define ASM_CALLEE_SAVED_AMD64 \
	((1u << AR_RBX) | (1u << AR_RBP) | \
	 (1u << AR_R12) | (1u << AR_R13) | (1u << AR_R14) | (1u << AR_R15))
#define ASM_CALLEE_SAVED_I386 \
	((1u << AR_RBX) | (1u << AR_RBP) | \
	 (1u << AR_RSI) | (1u << AR_RDI))

static const char *
asmregfull(int r)
{
	return asmregname[r][cproc_target_ptrsize == 4 ? 1 : 0];
}

static int
asmregfromname(const char *s, size_t len)
{
	int r, w;
	int maxr = cproc_target_ptrsize == 4 ? AR_R8 : AR_NREG;

	for (r = 0; r < maxr; r++)
		for (w = 0; w < 4; w++)
			if (strlen(asmregname[r][w]) == len &&
			    strncmp(asmregname[r][w], s, len) == 0)
				return r;
	if (len == 2 && s[1] == 'h') {
		switch (s[0]) {
		case 'a': return AR_RAX;
		case 'c': return AR_RCX;
		case 'd': return AR_RDX;
		case 'b': return AR_RBX;
		}
	}
	return -1;
}

struct asbuf {
	char *s;
	size_t len, cap;
};

static void
sbputn(struct asbuf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 256;
		while (cap < b->len + n + 1)
			cap *= 2;
		b->s = xreallocarray(b->s, cap, 1);
		b->cap = cap;
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = 0;
}

static void
sbputs(struct asbuf *b, const char *s)
{
	sbputn(b, s, strlen(s));
}

static void
sbprintf(struct asbuf *b, const char *fmt, ...)
{
	char tmp[512];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= sizeof tmp)
		fatal("internal error: asm thunk line too long");
	sbputn(b, tmp, n);
}

/* location of the asm statement currently being lowered (see asmerr) */
static struct location asmloc;

/*
 * cproc-linux: objects whose constant initializer satisfied an asm "i"
 * operand.  The value is only valid if the object is never assigned and its
 * address is never taken anywhere in the function, which is verified at the
 * end of the function body (asmimmcheck) once the whole body has been seen.
 * A violating body gets a deferred assembler .error directive, which is only
 * emitted together with the function (so unused discarded inline bodies stay
 * silent, like an asm error).
 */
struct asmimmuse {
	struct decl *decl;
	struct location loc;
};

static struct asmimmuse *asmimmuses;
static size_t nasmimmuses, casmimmuses;

/* Drop pending asm-immediate uses, e.g. before a body is re-parsed from its
 * recorded tokens; the replay records them again with the declarations that
 * the emitted body actually uses. */
void
asmimmpurge(void)
{
	nasmimmuses = 0;
}

static void
asmimmnote(struct decl *d, struct location loc)
{
	if (nasmimmuses == casmimmuses) {
		casmimmuses = casmimmuses ? casmimmuses * 2 : 16;
		asmimmuses = xreallocarray(asmimmuses, casmimmuses,
		                           sizeof(*asmimmuses));
	}
	asmimmuses[nasmimmuses].decl = d;
	asmimmuses[nasmimmuses].loc = loc;
	nasmimmuses++;
}

/* Attach a raw-as assembler directive to the function, so it is emitted only
 * together with that function's body (and stays silent for an unused inline
 * definition that is never emitted). */
static void
funcdeferasm(struct func *f, const char *text, size_t len)
{
	struct outbuf cap = {0};
	struct outbuf *saved = out;
	struct datatext *dt;
	struct func *root;

	out = &cap;
	emitrawasm(text, len);
	out = saved;
	dt = xmalloc(sizeof *dt);
	dt->text = cap.buf ? cap.buf : xmalloc(1);
	dt->len = cap.len;
	root = f->root ? f->root : f;
	dt->next = root->deferred;
	root->deferred = dt;
}

void
asmimmcheck(struct func *f)
{
	size_t i;

	for (i = 0; i < nasmimmuses; i++) {
		struct decl *d = asmimmuses[i].decl;
		struct asbuf eb = {0};
		char msg[256];
		const char *file = asmimmuses[i].loc.file ? asmimmuses[i].loc.file : "<input>";
		const char *q;

		if (!d->u.obj.modified && !d->u.obj.addrtaken)
			continue;
		if (d->u.obj.inlconst)
			continue;
		snprintf(msg, sizeof msg,
		         "%s:%zu: error: asm immediate operand '%s' is not a "
		         "constant expression (variable is %s)",
		         file, asmimmuses[i].loc.line, d->name,
		         d->u.obj.modified ? "assigned in this function"
		                           : "address taken in this function");
		sbputs(&eb, ".pushsection .text,\"ax\",@progbits\n\t.error \"");
		for (q = msg; *q; q++) {
			if (*q == '"' || *q == '\\')
				sbputn(&eb, "\\", 1);
			sbputn(&eb, q, 1);
		}
		sbputs(&eb, "\"\n\t.popsection\n");
		if (f)
			funcdeferasm(f, eb.s, eb.len);
		else
			emitrawasm(eb.s, eb.len);
	}
	nasmimmuses = 0;
}

enum asmkind {
	ASM_REG,
	ASM_MEM,
	ASM_IMM,
	ASM_SP, /* "+r"(current_stack_pointer) pseudo-operand */
	ASM_FLAG, /* "=@cc<cond>" flag output (GCC flag output constraint) */
};

struct asmop {
	const char *cons;
	const char *name;
	struct expr *expr;
	int out, in, early;
	enum asmkind kind;
	int reg, tied, fixedreg;
	const char *flagcc;
	struct asmimm imm;
};

static char *
asmdeclsym(struct decl *d)
{
	struct value *v = d->value;
	char *s;

	if (!v || (v->kind & 0xf) != VALUE_GLOBAL || !v->u.name)
		return NULL;
	if (v->id) {
		/* Local-id symbols are emitted by emitname() as .L<name>.<id>. */
		s = xmalloc(strlen(v->u.name) + 32);
		sprintf(s, ".L%s.%u", v->u.name, v->id);
		return s;
	}
	return v->u.name;
}

static bool
asmimm_lval1(struct expr *e, struct asmimm *out, bool note)
{
	struct decl *d;

	if (!e || e->kind == EXPRBITFIELD)
		return false;
	if (e->kind == EXPRIDENT) {
		d = e->u.ident.decl;
		if (d->kind != DECLOBJECT && d->kind != DECLFUNC)
			return false;
		out->sym = asmdeclsym(d);
		out->off = 0;
		return out->sym != NULL;
	}
	if (e->kind == EXPRUNARY && e->op == TMUL)
		return asmimm_resolve1(e->base, out, note);
	return false;
}

/* True if e reads an automatic object that is not const-qualified (and could
 * therefore change between executions of an initializer, e.g. in a loop).
 * Such a value must not be folded into another local, whose initializer is
 * only lowered once. */
static bool
asmimm_readsmutableauto(struct expr *e)
{
	struct decl *d;

	for (; e; e = e->next) {
		if (e->kind == EXPRIDENT) {
			d = e->u.ident.decl;
			if (d->kind == DECLOBJECT && d->u.obj.storage == SDAUTO &&
			    !(d->qual & QUALCONST) &&
			    !(d->type->qual & QUALCONST))
				return true;
		}
		if (asmimm_readsmutableauto(e->base) ||
		    asmimm_readsmutableauto(e->toeval))
			return true;
		switch (e->kind) {
		case EXPRCALL:
			if (asmimm_readsmutableauto(e->u.call.args))
				return true;
			break;
		case EXPRBINARY:
			if (asmimm_readsmutableauto(e->u.binary.l) ||
			    asmimm_readsmutableauto(e->u.binary.r))
				return true;
			break;
		case EXPRCOND:
			if (asmimm_readsmutableauto(e->u.cond.t) ||
			    asmimm_readsmutableauto(e->u.cond.f))
				return true;
			break;
		case EXPRASSIGN:
			if (asmimm_readsmutableauto(e->u.assign.l) ||
			    asmimm_readsmutableauto(e->u.assign.r))
				return true;
			break;
		case EXPRBUILTIN:
			for (int i = 0; i < 3; i++)
				if (asmimm_readsmutableauto(e->u.builtin.arg[i]))
					return true;
			break;
		default:
			break;
		}
	}
	return false;
}

static bool
asmimm_resolve1(struct expr *e, struct asmimm *out, bool note)
{
	struct asmimm l, r;
	struct decl *d;

	if (!e)
		return false;
	e = eval(e);
	switch (e->kind) {
	case EXPRCONST:
		if (e->type->kind == TYPEPOINTER ||
		    (e->type->prop & PROPINT)) {
			out->sym = NULL;
			out->off = (long long)e->u.constant.u;
			return true;
		}
		return false;
	case EXPRIDENT:
		d = e->u.ident.decl;
		if (d->kind == DECLOBJECT && d->u.obj.storage != SDAUTO &&
		    d->u.obj.constinit_valid &&
		    !(d->qual & QUALVOLATILE) &&
		    !(d->type->qual & QUALVOLATILE)) {
			/* const object with a constant initializer: the value
			 * can never change, so use it instead of the symbol. */
			if (d->u.obj.constsym && *d->u.obj.constsym) {
				out->sym = d->u.obj.constsym;
				out->off = d->u.obj.constoff;
			} else {
				out->sym = NULL;
				out->off = (long long)d->u.obj.constinit;
			}
			return true;
		}
		if (d->kind == DECLOBJECT && d->u.obj.storage == SDAUTO) {
			/*
			 * A local object whose initializer is a constant and
			 * that is never assigned or address-taken has that
			 * value for its whole lifetime, so it can stand in for
			 * a constant immediate.  An asm output operand writing
			 * the object does not invalidate the value read by an
			 * input immediate of that same asm (asm outputs are
			 * written after all inputs are evaluated).
			 */
			if ((!d->u.obj.constinit_valid &&
			     !(d->u.obj.constsym && *d->u.obj.constsym)) ||
			    d->u.obj.modified ||
			    d->u.obj.asmoutmodified ||
			    d->u.obj.addrtaken ||
			    (d->qual & QUALVOLATILE) ||
			    (d->type->qual & QUALVOLATILE) ||
			    !((d->type->prop & PROPINT) ||
			      d->type->kind == TYPEPOINTER))
				return false;
			if (note)
				asmimmnote(d, asmloc);
			if (d->u.obj.constsym && *d->u.obj.constsym) {
				out->sym = d->u.obj.constsym;
				out->off = d->u.obj.constoff;
			} else {
				out->sym = NULL;
				out->off = (long long)d->u.obj.constinit;
			}
			return true;
		}
		/*
		 * A bare object designator is its value, not its address; only
		 * a function designator (or an array, which decays to its first
		 * element address) is a constant address here.  Address
		 * constants of objects reach here through '&' (asmimm_lval1) or
		 * through a folded const pointer initializer.
		 */
		if (d->kind != DECLFUNC &&
		    !(d->kind == DECLOBJECT && e->type->kind == TYPEARRAY))
			return false;
		out->sym = asmdeclsym(d);
		out->off = 0;
		return out->sym != NULL;
	case EXPRUNARY:
		if (e->op == TBAND)
			return asmimm_lval1(e->base, out, note);
		if (e->op == TSUB) {
			if (!asmimm_resolve1(e->base, &l, note) || l.sym)
				return false;
			out->sym = NULL;
			out->off = -l.off;
			return true;
		}
		return false;
	case EXPRCAST: {
		unsigned long long m;

		if (e->type->kind != TYPEPOINTER &&
		    !(e->type->prop & PROPINT))
			return false;
		if (!asmimm_resolve1(e->base, out, note))
			return false;
		if (out->sym)
			return true;
		if (e->type->kind == TYPEBOOL) {
			out->off = out->off != 0;
		} else if (e->type->kind == TYPEPOINTER) {
			if (cproc_target_ptrsize == 4) {
				out->off &= 0xffffffffull;
				out->off = (long long)(unsigned int)out->off;
			}
		} else if (e->type->size < 8) {
			/* Apply the target type's width and signedness to the
			 * folded value, e.g. (unsigned char)k or (signed char)k
			 * of a const object whose value is only known here. */
			m = 1ull << e->type->u.arith.width - 1;
			out->off &= m | m - 1;
			if (e->type->u.arith.issigned)
				out->off = (long long)((out->off ^ m) - m);
		}
		return true;
	}
	case EXPRBINARY: {
		long long lo, ro;
		if (e->op != TADD && e->op != TSUB)
			return false;
		if (!asmimm_resolve1(e->u.binary.l, &l, note) ||
		    !asmimm_resolve1(e->u.binary.r, &r, note))
			return false;
		if (e->op == TADD) {
			if (l.sym && r.sym)
				return false;
			if (r.sym) {
				struct asmimm t = l;
				l = r;
				r = t;
			}
			out->sym = l.sym;
			out->off = l.off + r.off;
			return true;
		}
		if (!l.sym && r.sym)
			return false;
		if (!l.sym) {
			lo = l.off;
			ro = r.off;
			out->sym = NULL;
			out->off = lo - ro;
			return true;
		}
		out->sym = l.sym;
		out->off = l.off - r.off;
		return true;
	}
	default:
		return false;
	}
	return false;
}

static bool
asmimm_resolve(struct expr *e, struct asmimm *out)
{
	return asmimm_resolve1(e, out, true);
}

/* Mark an inline function as requiring inlined calls, and remember where the
 * first unresolvable constant operand was seen for the deferred diagnostic
 * emitted when the function has to be referenced out of line. */
static void
funcneedinline(struct decl *d, struct location loc)
{
	d->u.func.needsinline = true;
	if (!d->u.func.inldiagset) {
		d->u.func.inldiag = loc;
		d->u.func.inldiagset = true;
	}
}

static bool
inl_stable(struct expr *arg, struct asmimm *imm, struct expr **subst)
{
	struct expr *test, *save;
	bool ok;

	/* arg is a node in the call argument list; its ->next is the next
	 * argument, not part of this expression.  Detach it so the copy is
	 * a copy of this expression only, not of the rest of the list. */
	save = arg->next;
	arg->next = NULL;
	test = copyexpr(arg);
	ok = asmimm_resolve1(test, imm, false);
	if (ok && subst)
		*subst = copyexpr(arg);
	arg->next = save;
	return ok;
}

struct inlparam {
	struct decl *pd;
	struct expr *arg;
	bool subst;
	bool materialize;
	bool haveimm;
	struct asmimm imm;
	struct expr *substexpr;
	struct value *val;
};

/* Expand a call to a frontend-inline function (one whose body has an asm
 * immediate that needs a constant argument, or a wrapper that propagates
 * that requirement).  Returns 1 when the call was handled (including the
 * propagation case, where the enclosing inline function is marked and the
 * call is replaced by a dummy value), 0 when it should be lowered normally. */
static bool
inline_expand_inner(struct func *f, struct expr *e, struct decl *d, struct value **ret)
{
	static unsigned inlid;
	struct type *ft, *rt;
	struct decl *pd, *npd;
	struct expr *arg;
	struct inlparam *pi;
	struct scope *s;
	struct inlctx ctx;
	struct token savedtok;
	size_t mark, npar, i, nbody;
	bool rec;
	struct value *slot = NULL;

	ft = d->type;
	rt = ft->base;
	while (rt->kind == TYPEARRAY || rt->kind == TYPEFUNC)
		rt = rt->base;
	if (ft->u.func.isvararg || ft->u.func.nparam != e->u.call.nargs)
		return 0;
	if (!(rt == &typevoid ||
	      ((rt->prop & PROPINT) && rt->kind != TYPEINT128 && rt->size <= 8) ||
	      rt->kind == TYPEPOINTER))
		return 0;
	npar = ft->u.func.nparam;
	if (npar > 64)
		return 0;
	pi = xmalloc((npar ? npar : 1) * sizeof *pi);
	memset(pi, 0, (npar ? npar : 1) * sizeof *pi);
	arg = e->u.call.args;
	for (i = 0, pd = ft->u.func.params; pd; pd = pd->next, i++, arg = arg->next) {
		pi[i].pd = pd;
		pi[i].arg = arg;
		if (!(d->u.func.needmask & (1ull << i)))
			continue;
		if (!inl_stable(arg, &pi[i].imm, &pi[i].substexpr)) {
			unsigned long long dmask = 0;

			if (!inlcur && curfunc && curfunc->decl != d &&
			    curfunc->decl && curfunc->decl->u.func.inlinefn) {
				dmask = expr_parammask(arg, curfunc);
				if (!dmask) {
					int cnt = 0;
					struct decl *q;

					for (q = curfunc->type->u.func.params; q; q = q->next)
						cnt++;
					if (cnt > 0)
						dmask = cnt >= 64 ? ~0ull
						                  : ((1ull << cnt) - 1);
				}
				if (dmask) {
					funcneedinline(curfunc->decl, tok.loc);
					curfunc->decl->u.func.needmask |= dmask;
					*ret = rt == &typevoid ? NULL : mkintconst(0);
					free(pi);
					return true;
				}
			}
			error(&tok.loc, "asm immediate operand is not a constant expression");
		}
		pi[i].haveimm = true;
		/* Substitute parameters that the body only reads.  Parameters
		 * written by an asm output are materialised so later reads see
		 * the output, but keep their incoming constant for an input
		 * immediate of the same asm. */
		if (!(d->u.func.parammod & (1ull << i)) &&
		    !(d->u.func.paramasmout & (1ull << i)))
			pi[i].subst = true;
		else
			pi[i].materialize = true;
	}
	/* Non-required parameters are always materialised. */
	for (i = 0, pd = ft->u.func.params; pd; pd = pd->next, i++) {
		if (!pi[i].subst)
			pi[i].materialize = true;
	}

	s = mkscope(&filescope);
	for (i = 0, pd = ft->u.func.params; pd; pd = pd->next, i++) {
		if (!pd->name) {
			/* An unnamed parameter is never read, but its argument
			 * still has to be evaluated for its side effects. */
			if (!pi[i].subst)
				funcexpr(f, pi[i].arg);
			continue;
		}
		npd = mkdecl(pd->name, DECLOBJECT, pd->type, pd->qual, LINKNONE);
		npd->u.obj.storage = SDAUTO;
		if (pd->type->align > npd->u.obj.align)
			npd->u.obj.align = pd->type->align;
		if (pi[i].subst) {
			npd->u.obj.inlsubst = pi[i].substexpr;
		} else {
			funcalloc(f, npd);
			/*
			 * Keep the incoming constant even when the parameter is
			 * assigned later in the body: the asm input operand is
			 * evaluated before any such assignment, and each
			 * expansion stores the argument again.  asmimm_resolve
			 * still rejects reads made after an assignment or after
			 * an asm output wrote the parameter.
			 */
			if (pi[i].haveimm) {
				npd->u.obj.constinit_valid = true;
				npd->u.obj.inlconst = true;
				if (pi[i].imm.sym) {
					npd->u.obj.constsym = pi[i].imm.sym;
					npd->u.obj.constoff = pi[i].imm.off;
				} else {
					npd->u.obj.constinit =
						(unsigned long long)pi[i].imm.off;
				}
			}
			pi[i].val = funcexpr(f, pi[i].arg);
			pi[i].val = convert(f, npd->type, pi[i].arg->type,
			                    pi[i].val);
			funcstore(f, npd->type, QUALNONE,
			          (struct lvalue){npd->value}, pi[i].val,
			          QUALNONE);
		}
		scopeputdecl(s, npd);
	}

	if (rt != &typevoid)
		slot = funcallocbytes(f, 8, 8);
	memset(&ctx, 0, sizeof ctx);
	ctx.rettype = rt;
	ctx.cont = mkblock("inl_cont");
	ctx.slot = slot;
	ctx.prev = inlcur;
	ctx.labelid = ++inlid;
	inlcur = &ctx;

	savedtok = tok;
	mark = pp_ctxmark();
	rec = pp_record_pause();
	nbody = d->u.func.nbodytoks;
	pp_pushtokens(d->u.func.bodytoks + 1, nbody - 1);
	tok = d->u.func.bodytoks[0];
	stmt(f, s);
	if (tok.kind != TSTOP)
		error(&savedtok.loc, "inline body of '%s' overran its tokens",
		      d->name);
	pp_ctxrewind(mark);
	tok = savedtok;
	pp_record_resume(rec);
	inlcur = ctx.prev;
	s = delscope(s);

	if (!f->end->jump.kind)
		funcjmp(f, ctx.cont);
	funclabel(f, ctx.cont);
	if (rt != &typevoid) {
		struct value *v;

		v = funcinst(f, ILOADL, 'l', slot, NULL);
		v = convert(f, rt, &typeulong, v);
		*ret = v;
	} else {
		*ret = NULL;
	}
	free(pi);
	return true;
}

/*
 * A function that needs inlining may call itself (directly or through a
 * wrapper) with an argument that is again a constant.  Constant propagation
 * normally terminates, but a call that keeps the same argument recurses
 * forever.  Bound the expansion depth and give a diagnostic instead of
 * overflowing the host stack.
 */
#define INLMAXDEPTH 256
static int inldepth;

static bool
inline_expand(struct func *f, struct expr *e, struct decl *d, struct value **ret)
{
	bool r;

	if (inldepth >= INLMAXDEPTH)
		error(&tok.loc, "inline expansion of '%s' is recursive or too deeply nested",
		      d->name);
	inldepth++;
	r = inline_expand_inner(f, e, d, ret);
	inldepth--;
	return r;
}

static void
sbimm(struct asbuf *b, const struct asmimm *im, const char *prefix,
      const char *suffix)
{
	sbputs(b, prefix);
	if (im->sym) {
		sbputs(b, im->sym);
		if (im->off > 0)
			sbprintf(b, "+%lld", im->off);
		else if (im->off < 0)
			sbprintf(b, "%lld", im->off);
	} else {
		sbprintf(b, "%lld", im->off);
	}
	sbputs(b, suffix);
}

static int
asmtywidth(struct type *t)
{
	if (t->kind == TYPEPOINTER)
		return cproc_target_ptrsize == 4 ? 1 : 0;
	switch (t->size) {
	case 1: return 3;
	case 2: return 2;
	case 4: return 1;
	default: return 0;
	}
}

static int
asmfindop(struct asmop *ops, size_t nops, const char *name, size_t len)
{
	for (size_t i = 0; i < nops; i++)
		if (ops[i].name && strlen(ops[i].name) == len &&
		    strncmp(ops[i].name, name, len) == 0)
			return (int)i;
	return -1;
}

static int
asmfindlabel(struct asmlabel *labels, size_t nlabels, const char *name,
             size_t len)
{
	for (size_t i = 0; i < nlabels; i++)
		if (labels[i].name && strlen(labels[i].name) == len &&
		    strncmp(labels[i].name, name, len) == 0)
			return (int)i;
	return -1;
}

/* Parameter bitmask of identifiers used in an expression, for detecting
 * asm immediates that depend on inline-function parameters. */
static unsigned long long
asm_param_bit(struct func *f, struct decl *d)
{
	struct decl *p;
	int i = 0;

	for (p = f->type->u.func.params; p; p = p->next, i++) {
		if (p == d)
			return i < 64 ? 1ull << i : 0;
	}
	return 0;
}

static unsigned long long
expr_parammask(struct expr *e, struct func *f)
{
	unsigned long long m = 0;
	int i;

	for (; e; e = e->next) {
		switch (e->kind) {
		case EXPRIDENT:
			m |= asm_param_bit(f, e->u.ident.decl);
			break;
		case EXPRCONST:
		case EXPRSTRING:
		case EXPRTEMP:
			break;
		case EXPRCALL:
			m |= expr_parammask(e->base, f);
			m |= expr_parammask(e->u.call.args, f);
			break;
		case EXPRBITFIELD:
		case EXPRINCDEC:
		case EXPRUNARY:
		case EXPRCAST:
		case EXPRCOMPOUND:
		case EXPRSIZEOF:
			m |= expr_parammask(e->base, f);
			break;
		case EXPRBINARY:
			m |= expr_parammask(e->u.binary.l, f);
			m |= expr_parammask(e->u.binary.r, f);
			break;
		case EXPRCOND:
			m |= expr_parammask(e->base, f);
			m |= expr_parammask(e->u.cond.t, f);
			m |= expr_parammask(e->u.cond.f, f);
			break;
		case EXPRASSIGN:
			m |= expr_parammask(e->u.assign.l, f);
			m |= expr_parammask(e->u.assign.r, f);
			break;
		case EXPRCOMMA:
			m |= expr_parammask(e->base, f);
			break;
		case EXPRBUILTIN:
			for (i = 0; i < 3; i++)
				m |= expr_parammask(e->u.builtin.arg[i], f);
			break;
		}
	}
	return m;
}

/* Errors while lowering an asm statement are deferred until we know the
 * containing function survives inline filtering: cproc parses (and lowers)
 * header inline bodies eagerly, including __always_inline helpers whose asm
 * constraints only hold after inlining. */
static jmp_buf asmerrjmp;
static bool asmerractive;
static bool asmskip;
static char asmerrbuf[512];

static void
asmerr(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(asmerrbuf, sizeof asmerrbuf, fmt, ap);
	va_end(ap);
	if (asmerractive)
		longjmp(asmerrjmp, 1);
	error(&asmloc, "%s", asmerrbuf);
}

static void
asmexpand(struct asbuf *b, const char *tmpl, struct asmop *ops, size_t nops,
          struct asmlabel *labels, size_t nlabels, const char *lblpfx,
          unsigned uniq, bool extended)
{
	const char *p = tmpl;

	if (!extended) {
		/* basic asm: '%' is not special */
		sbputs(b, tmpl);
		return;
	}
	while (*p) {
		char mod = 0;
		const char *np;
		size_t nl;
		int idx;

		if (*p != '%') {
			sbputn(b, p++, 1);
			continue;
		}
		p++;
		if (*p == '%') {
			sbputn(b, "%", 1);
			p++;
			continue;
		}
		if (*p == '=') {
			sbprintf(b, "%u", uniq);
			p++;
			continue;
		}
		if (((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) &&
		    (isdigit((unsigned char)p[1]) || p[1] == '['))
			mod = *p++;
		if (isdigit((unsigned char)*p)) {
			idx = *p++ - '0';
			if (isdigit((unsigned char)*p))
				asmerr( "asm operand number >= 10 requires a [name]");
		} else if (*p == '[') {
			p++;
			np = p;
			while (*p && *p != ']')
				p++;
			if (*p != ']')
				asmerr( "unterminated asm operand name");
			nl = p - np;
			p++;
			if (mod == 'l') {
				int li = asmfindlabel(labels, nlabels, np, nl);
				if (li < 0)
					asmerr( "unknown asm goto label '%.*s'",
					      (int)nl, np);
				sbprintf(b, "%s%d", lblpfx, li);
				continue;
			}
			idx = asmfindop(ops, nops, np, nl);
			if (idx < 0)
				asmerr( "unknown asm operand '%.*s'",
				      (int)nl, np);
		} else {
			asmerr( "invalid '%%' in asm template");
			return;
		}
		if (mod == 'l') {
			if (idx < 0 || (size_t)idx < nops ||
			    (size_t)(idx - nops) >= nlabels)
				asmerr( "invalid asm goto label number %d", idx);
			sbprintf(b, "%s%zu", lblpfx, (size_t)idx - nops);
			continue;
		}
		if (idx < 0 || (size_t)idx >= nops)
			asmerr( "asm operand number %d out of range", idx);
		struct asmop *o = &ops[idx];
		if (o->kind == ASM_FLAG) {
			asmerr( "flag output operand cannot be referenced in asm template");
			return;
		}
		if (o->kind == ASM_IMM) {
			if (mod == 'a') {
				if (o->imm.sym)
					sbimm(b, &o->imm, "",
					      cproc_target_ptrsize == 4 ? "" : "(%rip)");
				else
					sbprintf(b, "%lld", o->imm.off);
			} else if (mod == 'c' || mod == 'z' ||
			           mod == 'P' || mod == 'p') {
				sbimm(b, &o->imm, "", "");
			} else if (mod == 0) {
				sbimm(b, &o->imm, "$", "");
			} else {
				asmerr( "unsupported asm modifier '%%%c' on immediate operand", mod);
			}
		} else if (o->kind == ASM_MEM) {
			if (mod && mod != 'a')
				asmerr( "unsupported asm modifier '%%%c' on memory operand", mod);
			sbprintf(b, "(%%%s)", asmregfull(o->reg));
		} else {
			int w;
			if (mod == 0)
				w = asmtywidth(o->expr->type);
			else if (mod == 'q')
				w = 0;
			else if (mod == 'k')
				w = 1;
			else if (mod == 'w')
				w = 2;
			else if (mod == 'b')
				w = 3;
			else if (mod == 'h')
				w = 4;
			else {
				asmerr( "unsupported asm modifier '%%%c' on register operand", mod);
				return;
			}
			if (cproc_target_ptrsize == 4 && w == 0)
				w = 1;
			if (w == 4) {
				if (o->reg > AR_RBX)
					asmerr( "high-byte register modifier on %%%s",
					      asmregfull(o->reg));
				sbprintf(b, "%%%ch", "acdb"[o->reg]);
			} else {
				sbprintf(b, "%%%s", asmregname[o->reg][w]);
			}
		}
	}
}

static struct value *
asmalloc(struct func *f, unsigned long long size)
{
	struct block *end = f->end;
	bool saved = funcinst_startmode;
	struct value *v;

	f->end = f->start;
	funcinst_startmode = true;
	v = funcinst(f, cproc_target_ptrsize == 4 ? IALLOC4 : IALLOC8,
	             ptrclass, mkintconst(size), NULL);
	funcinst_startmode = saved;
	f->end = end;
	return v;
}

static struct value *
asmslot(struct func *f, struct value *blk, unsigned long long off)
{
	if (!off)
		return blk;
	return funcinst(f, IADD, ptrclass, blk, mkintconst(off));
}

static int
asmpickreg(unsigned busy)
{
	static const int asmregalloc32[] = {
		AR_RAX, AR_RCX, AR_RDX, AR_RSI, AR_RDI, AR_RBX,
	};
	const int *alloc = cproc_target_ptrsize == 4 ? asmregalloc32 : asmregalloc;
	size_t n = cproc_target_ptrsize == 4 ? countof(asmregalloc32)
	                                     : countof(asmregalloc);

	for (size_t i = 0; i < n; i++)
		if (!(busy & (1u << alloc[i])))
			return alloc[i];
	return -1;
}

static unsigned asmseq;

/* Thunks are collected and emitted at qbeout_finish only if the final IL
 * still references them, so asm inside dropped inline-only functions does
 * not pull in symbols or bloat the object. */
struct asmthunk {
	char *sym;
	char *text;
	size_t len;
	char *err;
	struct location loc;
	bool used;
	struct asmthunk *next;
	struct asmthunk *hnext;
};
static struct asmthunk *asmthunks, **asmthunktail = &asmthunks;

static void
addasmthunk(const char *sym, struct asbuf *tb, const char *err)
{
	struct asmthunk *t = xmalloc(sizeof *t);

	t->sym = xmalloc(strlen(sym) + 1);
	strcpy(t->sym, sym);
	t->text = tb->s;
	t->len = tb->len;
	t->loc = asmloc;
	t->err = NULL;
	t->used = false;
	if (err) {
		t->err = xmalloc(strlen(err) + 1);
		strcpy(t->err, err);
	}
	t->next = NULL;
	*asmthunktail = t;
	asmthunktail = &t->next;
}

/* Read the caller's stack pointer for C-level uses of
 * current_stack_pointer (GNU global register variable asm("rsp")).
 * The thunk's entry %rsp is 8 below the caller's pre-call %rsp. */
static struct value *
asmreadstack(struct func *f, struct type *t)
{
	unsigned uniq = ++asmseq;
	char sym[64];
	struct asbuf tb = {0};
	struct value *callee, *v;
	int wide = cproc_target_ptrsize != 4;
	int cls = qbetype(t).base;

	if (wide) {
		v = funcinst(f, IGETRSP, 'l', NULL, NULL);
		return convert(f, t, &typeulong, v);
	}
	snprintf(sym, sizeof sym, "__cproc_asm_%u", uniq);
	sbputs(&tb, ".pushsection .text,\"ax\",@progbits\n");
	sbprintf(&tb, "\t.type %s, @function\n%s:\n", sym, sym);
	sbputs(&tb, wide ? "\tmovq %rsp, %rax\n\tret\n"
	                 : "\tmovl %esp, %eax\n\tret\n");
	sbprintf(&tb, "\t.size %s, .-%s\n", sym, sym);
	sbputs(&tb, ".popsection\n");
	addasmthunk(sym, &tb, NULL);

	callee = xmalloc(sizeof *callee);
	memset(callee, 0, sizeof *callee);
	callee->kind = VALUE_GLOBAL;
	callee->u.name = xmalloc(strlen(sym) + 1);
	strcpy(callee->u.name, sym);
	v = funcinst(f, ICALL, cls, callee, NULL);
	v = funcinst(f, IADD, cls, v, mkintconst(wide ? 8 : 4));
	return convert(f, t, &typeulong, v);
}

/* Read the current frame pointer (__builtin_frame_address) or a saved
 * return address (__builtin_return_address).  QBE emits a frame pointer
 * prologue on amd64 (%rbp) and i386 (%ebp), matching GCC's behaviour when
 * these builtins are used even under -fomit-frame-pointer.  The thunk has
 * no prologue of its own, so it sees the caller's frame chain unchanged. */
static struct value *
asmreadframe(struct func *f, struct type *t, unsigned long long depth, bool isret)
{
	unsigned uniq = ++asmseq;
	char sym[64];
	struct asbuf tb = {0};
	struct value *callee, *v;
	int wide = cproc_target_ptrsize != 4;
	int cls = qbetype(t).base;
	char line[96];

	if (wide) {
		/* Walk the %rbp chain directly in QBE IR.  The IFRAMEADDR
		 * op forces QBE to emit a frame pointer in this function,
		 * fixing depth > 0 (which previously called a thunk from a
		 * function that had no %rbp prologue). */
		if (isret && depth == 0) {
			v = funcinst(f, IRETADDR, 'l', NULL, NULL);
			return convert(f, t, &typeulong, v);
		}
		v = funcinst(f, IFRAMEADDR, 'l', NULL, NULL);
		if (isret) {
			for (unsigned long long n = 0; n < depth; n++)
				v = funcinst(f, ILOADL, 'l', v, NULL);
			v = funcinst(f, IADD, 'l', v, mkintconst(8));
			v = funcinst(f, ILOADL, 'l', v, NULL);
		} else {
			for (unsigned long long n = 0; n < depth; n++)
				v = funcinst(f, ILOADL, 'l', v, NULL);
		}
		return convert(f, t, &typeulong, v);
	}
	snprintf(sym, sizeof sym, "__cproc_asm_%u", uniq);
	sbputs(&tb, ".pushsection .text,\"ax\",@progbits\n");
	sbprintf(&tb, "\t.type %s, @function\n%s:\n", sym, sym);
	sbputs(&tb, wide ? "\tmovq %rbp, %rax\n" : "\tmovl %ebp, %eax\n");
	for (unsigned long long n = 0; n < depth && n < 16; n++) {
		if (wide)
			sbputs(&tb, "\tmovq (%rax), %rax\n");
		else
			sbputs(&tb, "\tmovl (%rax), %eax\n");
	}
	if (isret) {
		snprintf(line, sizeof line,
			wide ? "\tmovq 8(%%rax), %%rax\n" : "\tmovl 4(%%eax), %%eax\n");
		sbputs(&tb, line);
	}
	sbputs(&tb, "\tret\n");
	sbprintf(&tb, "\t.size %s, .-%s\n", sym, sym);
	sbputs(&tb, ".popsection\n");
	addasmthunk(sym, &tb, NULL);

	callee = xmalloc(sizeof *callee);
	memset(callee, 0, sizeof *callee);
	callee->kind = VALUE_GLOBAL;
	callee->u.name = xmalloc(strlen(sym) + 1);
	strcpy(callee->u.name, sym);
	v = funcinst(f, ICALL, cls, callee, NULL);
	return convert(f, t, &typeulong, v);
}

static bool
bufhas(const char *hay, size_t len, const char *needle)
{
	size_t nl = strlen(needle);

	if (nl == 0 || nl > len)
		return false;
	for (size_t i = 0; i + nl <= len; i++) {
		const char *p = memchr(hay + i, needle[0], len - i - nl + 1);
		if (!p)
			return false;
		i = (size_t)(p - hay);
		if (memcmp(p, needle, nl) == 0)
			return true;
	}
	return false;
}

/* GNU register variable binding on an asm operand:
 *   >= 0 : fixed register index (local register var / global regvar)
 *   -2   : the stack pointer pseudo-operand (current_stack_pointer)
 *   -1   : not a register variable */
static int
asmregvar(struct expr *e)
{
	struct decl *d;
	const char *rn;
	int r;

	while (e && e->kind == EXPRCAST)
		e = e->base;
	if (!e || e->kind != EXPRIDENT)
		return -1;
	d = e->u.ident.decl;
	if (d->kind != DECLOBJECT)
		return -1;
	rn = d->regname;
	if (!rn && d->u.obj.storage == SDAUTO)
		rn = d->asmname;
	if (!rn)
		return -1;
	if (rn[0] == '%')
		rn++;
	r = asmregfromname(rn, strlen(rn));
	if (r < 0)
		return -1;
	if (r == AR_RSP)
		return -2;
	if (r == AR_RBP)
		return -1; /* not allocatable */
	return r;
}

/* Address of a memory asm operand.  A decayed array (e.g.
 * "m"(*(T (*)[N])p)) arrives as &*... and is already an address value. */
static struct value *
asmmemaddr(struct func *f, struct expr *e, struct bitfield *bits)
{
	struct lvalue lv;

	memset(bits, 0, sizeof *bits);
	if (e->kind == EXPRUNARY && e->op == TBAND)
		return funcexpr(f, e);
	lv = funclval(f, e);
	*bits = lv.bits;
	return lv.addr;
}

/* Native lowering of simple x86 inline-asm templates into QBE IR.
 * Pattern-matches the small set of memory/atomic/bit primitives the kernel
 * uses heavily; anything else falls back to the generic thunk path. */
struct asm_lref {
	int idx;
	int mod;
};

struct asm_lins {
	char mn[16];
	int width; /* bytes: 1, 2, 4, 8; 0 none */
	int nop;
	struct asm_lref op[4];
};

static bool asmsectionsym(const char *, const char *, char *, size_t);
static bool asmblank(const char *);

static bool
asmlookup(struct asmop *o, size_t nops, const char *name, size_t nlen,
          int *idx)
{
	for (size_t k = 0; k < nops; k++) {
		if (o[k].name && strlen(o[k].name) == nlen &&
		    strncmp(o[k].name, name, nlen) == 0) {
			*idx = (int)k;
			return true;
		}
	}
	return false;
}

static bool
asmparse1(const char **pp, struct asm_lins *in, struct asmop *o, size_t nops)
{
	const char *p = *pp;
	char *q;
	int k, n;

	memset(in, 0, sizeof *in);
	for (;;) {
		if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
			p++;
			continue;
		}
		break;
	}
	if (!*p || *p == '#' || *p == '.')
		return false;
	q = in->mn;
	while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
	       (*p >= '0' && *p <= '9') || *p == '_') {
		if ((size_t)(q - in->mn) + 1 >= sizeof in->mn)
			return false;
		*q++ = *p++;
	}
	if (q == in->mn)
		return false;
	*q = 0;
	n = (int)strlen(in->mn);
	if (n > 1) {
		char c = in->mn[n - 1];
		if (c == 'b') in->width = 1;
		else if (c == 'w') in->width = 2;
		else if (c == 'l') in->width = 4;
		else if (c == 'q') in->width = 8;
	}
	n = 0;
	for (;;) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '\n' || *p == '\r' || *p == '\0') {
			if (*p == '\n' || *p == '\r') {
				while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t')
					p++;
			}
			break;
		}
		if (*p != '%')
			return false;
		p++;
		if (!*p)
			return false;
		if (n >= 4)
			return false;
		if (*p >= '0' && *p <= '9') {
			in->op[n].idx = *p++ - '0';
			in->op[n].mod = 0;
		} else if (*p == '[') {
			const char *np = ++p;
			while (*p && *p != ']')
				p++;
			if (*p != ']')
				return false;
			if (!asmlookup(o, nops, np, (size_t)(p - np),
			               &in->op[n].idx))
				return false;
			p++;
			in->op[n].mod = 0;
		} else {
			int mod = (unsigned char)*p++;
			if (mod == 'l')
				return false; /* asm goto label */
			if (*p >= '0' && *p <= '9') {
				in->op[n].idx = *p++ - '0';
			} else if (*p == '[') {
				const char *np = ++p;
				while (*p && *p != ']')
					p++;
				if (*p != ']')
					return false;
				if (!asmlookup(o, nops, np, (size_t)(p - np),
				               &in->op[n].idx))
					return false;
				p++;
			} else
				return false;
			in->op[n].mod = mod;
		}
		if (in->op[n].idx < 0 || (size_t)in->op[n].idx >= nops)
			return false;
		n++;
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == ',') {
			p++;
			continue;
		}
		if (*p == '\n' || *p == '\r' || *p == '\0') {
			if (*p == '\n' || *p == '\r') {
				while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t')
					p++;
			}
			break;
		}
		if (*p == ';') {
			p++;
			break;
		}
		return false;
	}
	in->nop = n;
	*pp = p;
	(void)k;
	return true;
}

static bool
asmtrim_eq(const char *tmpl, const char *lit)
{
	const char *p = tmpl;
	size_t n = strlen(lit);

	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	if (strncmp(p, lit, n) != 0)
		return false;
	p += n;
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	return *p == 0;
}

static struct value *
asmglobalval(const char *sym)
{
	struct value *v = xalloc(sizeof *v);
	memset(v, 0, sizeof *v);
	v->kind = VALUE_GLOBAL;
	v->u.name = xmalloc(strlen(sym) + 1);
	strcpy(v->u.name, sym);
	v->cls = 'l';
	return v;
}

static struct value *
asmaddoff(struct func *f, struct value *base, long long off)
{
	if (!off)
		return base;
	return funcinst(f, IADD, 'l', base, mkintconst((unsigned long long)off));
}

static struct value *
asmloadval(struct func *f, struct value *addr, int width, int vol)
{
	struct value *v;

	if (width == 1) {
		v = funcinstv(f, ILOADUB, 'w', addr, NULL, vol);
		return funcinst(f, IEXTUW, 'l', v, NULL);
	}
	if (width == 2) {
		v = funcinstv(f, ILOADUH, 'w', addr, NULL, vol);
		return funcinst(f, IEXTUW, 'l', v, NULL);
	}
	if (width == 4) {
		v = funcinstv(f, ILOADW, 'w', addr, NULL, vol);
		return funcinst(f, IEXTUW, 'l', v, NULL);
	}
	if (width == 8)
		return funcinstv(f, ILOADL, 'l', addr, NULL, vol);
	return NULL;
}

static void
asmstoreval(struct func *f, struct value *addr, int width, struct value *v)
{
	int op;

	if (width == 1) op = ISTOREB;
	else if (width == 2) op = ISTOREH;
	else if (width == 4) op = ISTOREW;
	else op = ISTOREL;
	funcinstv(f, op, 0, v, addr, 1);
}

static struct value *
asmopvalue(struct func *f, struct asmop *o, struct lvalue *lvout, bool *haslv)
{
	struct type *t = o->expr->type;
	struct value *v;

	if (o->kind == ASM_REG) {
		if (o->out && !o->in)
			return NULL;
		if (o->out && o->in) {
			*lvout = funclval(f, o->expr);
			*haslv = true;
			v = funcload(f, t, o->expr->qual, *lvout);
		} else {
			v = funcexpr(f, o->expr);
		}
		return convert(f, &typeulong, t, v);
	}
	if (o->kind == ASM_IMM) {
		if (o->imm.sym)
			return NULL;
		return mkintconst((unsigned long long)o->imm.off);
	}
	return NULL;
}

static struct value *
asmopaddr(struct func *f, struct asmop *o)
{
	struct bitfield mb;
	struct value *a;

	a = asmmemaddr(f, o->expr, &mb);
	if (mb.before || mb.after)
		asmerr( "asm memory operand is a bit-field");
	return a;
}

static void
asmstoreout(struct func *f, struct asmop *o, struct lvalue lv,
            bool haslv, struct value *v, int width)
{
	struct type *t = o->expr->type;
	unsigned long long mask;

	if (!v)
		return;
	if (v->cls == 'w')
		v = funcinst(f, IEXTUW, 'l', v, NULL);
	if (width > 0 && width < 8 && t->size > width) {
		mask = width == 1 ? 0xffULL : width == 2 ? 0xffffULL
		                                             : 0xffffffffULL;
		v = funcinst(f, IAND, 'l', v, mkintconst(mask));
	}
	v = convert(f, t, &typeulong, v);
	if (!haslv)
		lv = funclval(f, o->expr);
	funcstore(f, t, o->expr->qual, lv, v, QUALNONE);
}

static int
asmgotomovwidth(const char *tmpl)
{
	const char *p;

	if (!strstr(tmpl, "__ex_table"))
		return 0;
	for (p = tmpl; *p; p++) {
		const char *q = p;

		if (q[0] != '1' || q[1] != ':')
			continue;
		q += 2;
		while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')
			q++;
		if (strncmp(q, "mov", 3) != 0)
			continue;
		switch (q[3]) {
		case 'b': return 1;
		case 'w': return 2;
		case 'l': return 4;
		case 'q': return 8;
		}
	}
	return 0;
}

static const char *
asm_skipws(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\f' || *p == '\v')
		p++;
	return p;
}

static bool
asm_restblank(const char *p)
{
	p = asm_skipws(p);
	if (*p == ';') {
		p++;
		p = asm_skipws(p);
	}
	if (*p == '/') {
		/* line comment? not expected in single-instruction templates */
		return false;
	}
	return *p == 0;
}

/* Small recursive-descent evaluator for the integer feature expressions
 * in kernel ALTERNATIVE() metadata (numbers, +, -, *, parentheses). */
struct asm_alteval {
	const char *p;
	bool ok;
};

static long long asm_alt_expr(struct asm_alteval *);

static long long
asm_alt_atom(struct asm_alteval *e)
{
	long long v = 0;

	e->p = asm_skipws(e->p);
	if (*e->p == '(') {
		e->p++;
		v = asm_alt_expr(e);
		while (*e->p == ' ' || *e->p == '\t')
			e->p++;
		if (*e->p != ')') {
			e->ok = false;
			return 0;
		}
		e->p++;
		return v;
	}
	if (!(*e->p >= '0' && *e->p <= '9')) {
		e->ok = false;
		return 0;
	}
	while (*e->p >= '0' && *e->p <= '9') {
		v = v * 10 + (*e->p - '0');
		e->p++;
	}
	return v;
}

static long long
asm_alt_term(struct asm_alteval *e)
{
	long long v = asm_alt_atom(e);

	for (;;) {
		e->p = asm_skipws(e->p);
		if (*e->p != '*')
			break;
		e->p++;
		v *= asm_alt_atom(e);
	}
	return v;
}

static long long
asm_alt_expr(struct asm_alteval *e)
{
	long long v = asm_alt_term(e);

	for (;;) {
		e->p = asm_skipws(e->p);
		if (*e->p == '+') {
			e->p++;
			v += asm_alt_term(e);
		} else if (*e->p == '-') {
			e->p++;
			v -= asm_alt_term(e);
		} else
			break;
	}
	return v;
}

static bool
asm_alt_bytes(const char *s, const char *e, uint64_t *bytes, int *len)
{
	uint64_t b = 0;
	int n = 0;

	while (s < e && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r'))
		s++;
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'))
		e--;
	if (e - s == 6 && strncmp(s, "lfence", 6) == 0) {
		*bytes = 0x0f | (0xaeULL << 8) | (0xe8ULL << 16); *len = 3; return true;
	}
	if (e - s == 6 && strncmp(s, "mfence", 6) == 0) {
		*bytes = 0x0f | (0xaeULL << 8) | (0xf0ULL << 16); *len = 3; return true;
	}
	if (e - s == 6 && strncmp(s, "sfence", 6) == 0) {
		*bytes = 0x0f | (0xaeULL << 8) | (0xf8ULL << 16); *len = 3; return true;
	}
	if (e - s == 5 && strncmp(s, "pause", 5) == 0) {
		*bytes = 0x90; *len = 1; return true;
	}
	if (e - s == 3 && strncmp(s, "nop", 3) == 0) {
		*bytes = 0x90; *len = 1; return true;
	}
	if (e - s >= 5 && strncmp(s, ".byte", 5) == 0) {
		s += 5;
		for (;;) {
			unsigned v = 0;
			while (s < e && (*s == ' ' || *s == '\t'))
				s++;
			if (s >= e)
				return false;
			if (s + 1 < e && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
				s += 2;
				if (s >= e || !((*s >= '0' && *s <= '9') ||
				                (*s >= 'a' && *s <= 'f') ||
				                (*s >= 'A' && *s <= 'F')))
					return false;
				while (s < e) {
					char c = *s;
					unsigned d;
					if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
					else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
					else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
					else break;
					v = (v << 4) | d;
					s++;
				}
			} else {
				while (s < e && *s >= '0' && *s <= '9') {
					v = v * 10 + (unsigned)(*s - '0');
					s++;
				}
			}
			if (n >= 8)
				return false;
			b |= (uint64_t)(v & 0xff) << (8 * n);
			n++;
			while (s < e && (*s == ' ' || *s == '\t'))
				s++;
			if (s >= e)
				break;
			if (*s != ',')
				return false;
			s++;
		}
		if (n == 0)
			return false;
		*bytes = b;
		*len = n;
		return true;
	}
	return false;
}

static bool
asmtry_alt0(struct func *f, const char *tmpl)
{
	const char *p, *q, *fl, *rp, *re;
	struct asm_alteval ev;
	uint64_t bytes = 0;
	int len = 0;
	long long feat;

	if (!strstr(tmpl, ".altinstructions") ||
	    !strstr(tmpl, ".altinstr_replacement"))
		return false;
	p = strstr(tmpl, "# ALT: oldinstr");
	if (!p)
		return false;
	p = strstr(p, "771:");
	if (!p)
		return false;
	p += 4;
	p = asm_skipws(p);
	if (strncmp(p, "772:", 4) != 0)
		return false;
	/* The old instruction is empty: 771:/772: are adjacent. */
	fl = strstr(p, ".4byte");
	if (!fl)
		return false;
	fl += 6;
	ev.p = fl;
	ev.ok = true;
	feat = asm_alt_expr(&ev);
	if (!ev.ok || feat < 0 || feat > 0xffffffffLL)
		return false;
	rp = strstr(fl, "# ALT: replacement");
	if (!rp)
		return false;
	rp = strstr(rp, "774:");
	if (!rp)
		return false;
	rp += 4;
	re = strstr(rp, "775:");
	if (!re)
		return false;
	if (!asm_alt_bytes(rp, re, &bytes, &len))
		return false;
	if (len <= 0 || len > 8)
		return false;
	/* No C operands are referenced by a zero-length oldinstr ALT. */
	q = tmpl;
	(void)q;
	funcinst(f, IALT0, 0,
	         mkintconst((unsigned long long)feat | ((unsigned long long)len << 32)),
	         mkintconst(bytes));
	return true;
}

enum asmspec_kind {
	SPEC_NONE,
	SPEC_CR,
	SPEC_DB,
	SPEC_SEG,
};

static int
asm_spec_name(const char *s, size_t n, int *kind)
{
	static const char *const segs[] = {
		"ds", "es", "fs", "gs", "ss", "cs",
	};
	if (n == 2) {
		for (int i = 0; i < 6; i++)
			if (strncmp(s, segs[i], 2) == 0) {
				*kind = SPEC_SEG;
				return i;
			}
		return -1;
	}
	if (n == 4 && (s[0] == 'c' || s[0] == 'd') && s[1] == 'r' &&
	    s[2] >= '0' && s[2] <= '9' && s[3] >= '0' && s[3] <= '9')
		return -1; /* not standard */
	if (n == 3 && s[0] == 'c' && s[1] == 'r' && s[2] >= '0' && s[2] <= '9') {
		*kind = SPEC_CR;
		return s[2] - '0';
	}
	if (n == 3 && s[0] == 'd' && s[1] == 'b' && s[2] >= '0' && s[2] <= '9') {
		*kind = SPEC_DB;
		return s[2] - '0';
	}
	return -1;
}

struct asm_movtoken {
	bool spec;
	int skind, snum;
	int idx;
};

static const char *
asm_movtoken(const char *p, struct asm_movtoken *t)
{
	p = asm_skipws(p);
	memset(t, 0, sizeof *t);
	t->idx = -1;
	if (*p != '%')
		return NULL;
	p++;
	if (*p == '%') {
		const char *s = ++p;
		while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		       (*p >= '0' && *p <= '9'))
			p++;
		t->spec = true;
		t->snum = asm_spec_name(s, (size_t)(p - s), &t->skind);
		if (t->snum < 0)
			return NULL;
		return p;
	}
	if (*p >= 'a' && *p <= 'z' && p[1] >= '0' && p[1] <= '9')
		p++; /* modifier */
	if (*p < '0' || *p > '9')
		return NULL;
	t->idx = *p++ - '0';
	return p;
}

static bool
asmtry_special_mov(struct func *f, const char *tmpl, struct asmop *o,
                   size_t nops)
{
	const char *p = asm_skipws(tmpl);
	struct asm_movtoken a, b;
	uint64_t sel;
	struct lvalue olv;
	struct value *v;

	if (strncmp(p, "mov", 3) != 0)
		return false;
	p += 3;
	if (*p == 'b' || *p == 'w' || *p == 'l' || *p == 'q')
		p++;
	if (!(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
		return false;
	p = asm_movtoken(p, &a);
	if (!p)
		return false;
	p = asm_skipws(p);
	if (*p != ',')
		return false;
	p = asm_movtoken(p + 1, &b);
	if (!p || !asm_restblank(p))
		return false;
	if (a.spec == b.spec)
		return false;
	if (a.spec) {
		/* special reg -> C register output */
		if (b.idx < 0 || (size_t)b.idx >= nops)
			return false;
		struct asmop *dst = &o[b.idx];
		if (dst->kind != ASM_REG || !dst->out || dst->in)
			return false;
		/* output-only (not inout) */
		if (a.skind == SPEC_CR) {
			if (!(a.snum == 0 || a.snum == 2 || a.snum == 3 ||
			      a.snum == 4 || a.snum == 8))
				return false;
			sel = XU_READCR_BASE + (unsigned)a.snum;
		} else if (a.skind == SPEC_DB) {
			if (a.snum < 0 || a.snum > 7)
				return false;
			sel = XU_READDB_BASE + (unsigned)a.snum;
		} else {
			sel = XU_READSEG_BASE + (unsigned)a.snum;
		}
		v = funcinst(f, IUNOP, 'l', mkintconst(sel), mkintconst(0));
		olv = funclval(f, dst->expr);
		asmstoreout(f, dst, olv, false, v, 8);
		return true;
	} else {
		/* C register input -> special reg */
		if (a.idx < 0 || (size_t)a.idx >= nops)
			return false;
		struct asmop *src = &o[a.idx];
		if (src->kind != ASM_REG || !src->in)
			return false;
		v = asmopvalue(f, src, &olv, &(bool){false});
		if (!v)
			return false;
		if (b.skind == SPEC_CR) {
			if (!(b.snum == 0 || b.snum == 2 || b.snum == 3 ||
			      b.snum == 4 || b.snum == 8))
				return false;
			sel = XV_WRITECR_BASE + (unsigned)b.snum;
		} else if (b.skind == SPEC_DB) {
			if (b.snum < 0 || b.snum > 7)
				return false;
			sel = XV_WRITEDB_BASE + (unsigned)b.snum;
		} else {
			sel = XV_WRITESEG_BASE + (unsigned)b.snum;
		}
		funcinst(f, IVOP1, 0, mkintconst(sel), v);
		return true;
	}
}

static const char *
asm_hardreg_parse(const char *p, char *name, size_t namesz,
                  int *segnum, int *regn)
{
	static const char *const segs[] = {
		"ds", "es", "fs", "gs", "ss", "cs",
	};
	const char *s;
	size_t n, i;
	int r;

	*segnum = -1;
	*regn = -1;
	if (p[0] != '%' || p[1] != '%')
		return NULL;
	p += 2;
	s = p;
	while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
	       (*p >= '0' && *p <= '9') || *p == '_')
		p++;
	n = (size_t)(p - s);
	if (n == 0 || n >= namesz)
		return NULL;
	for (i = 0; i < n; i++) {
		char c = s[i];

		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		name[i] = c;
	}
	name[n] = 0;
	if (n == 2) {
		for (i = 0; i < countof(segs); i++) {
			if (memcmp(name, segs[i], 2) == 0) {
				*segnum = (int)i;
				return p;
			}
		}
	}
	r = asmregfromname(name, n);
	if (r < 0)
		return NULL;
	*regn = r;
	return p;
}

static const char *
asm_operand_ref_parse(const char *p, struct asmop *o, size_t nops, size_t *idx)
{
	if (*p != '%' || p[1] == '%')
		return NULL;
	p++;
	if (*p == '[') {
		const char *s = ++p;
		int i;

		while (*p && *p != ']')
			p++;
		if (*p != ']')
			return NULL;
		i = asmfindop(o, nops, s, (size_t)(p - s));
		if (i < 0)
			return NULL;
		*idx = (size_t)i;
		return p + 1;
	}
	if (*p >= '0' && *p <= '9') {
		unsigned n = (unsigned)(*p - '0');

		p++;
		if (*p >= '0' && *p <= '9')
			return NULL;
		if (n >= nops)
			return NULL;
		*idx = n;
		return p;
	}
	return NULL;
}

static struct value *
asm_capture_call(struct func *f, int width, int reg, int seg, int isflags)
{
	static const char *const segs[] = {
		"ds", "es", "fs", "gs", "ss", "cs",
	};
	unsigned uniq = ++asmseq;
	char sym[64];
	struct asbuf tb = {0};
	struct value *callee, *v;
	int wide = cproc_target_ptrsize != 4;
	int cls = width == 8 ? 'l' : 'w';

	snprintf(sym, sizeof sym, "__cproc_asm_%u", uniq);
	sbputs(&tb, ".pushsection .text,\"ax\",@progbits\n");
	sbprintf(&tb, "\t.type %s, @function\n%s:\n", sym, sym);
	if (isflags) {
		if (width == 8)
			sbputs(&tb, "\tpushfq\n\tpopq %rax\n");
		else
			sbputs(&tb, "\tpushfl\n\tpopl %eax\n");
	} else if (seg >= 0) {
		sbprintf(&tb, "\tmovl %%%s, %%eax\n", segs[seg]);
	} else {
		int wi = width == 8 ? 0 : 1;
		int dst = width == 8 ? AR_RAX : AR_RAX;

		if (reg == AR_RSP) {
			if (width == 8) {
				if (wide)
					sbputs(&tb, "\tleaq 8(%rsp), %rax\n");
				else
					return NULL;
			} else {
				if (wide)
					sbputs(&tb, "\tmovl %esp, %eax\n\taddl $4, %eax\n");
				else
					sbputs(&tb, "\tleal 4(%esp), %eax\n");
			}
		} else {
			sbprintf(&tb, "\tmov%c %%%s, %%%s\n",
			         width == 8 ? 'q' : 'l',
			         asmregname[reg][wi], asmregname[dst][wi]);
		}
	}
	sbputs(&tb, "\tret\n");
	sbprintf(&tb, "\t.size %s, .-%s\n", sym, sym);
	sbputs(&tb, ".popsection\n");
	addasmthunk(sym, &tb, NULL);

	callee = xmalloc(sizeof *callee);
	memset(callee, 0, sizeof *callee);
	callee->kind = VALUE_GLOBAL;
	callee->u.name = xmalloc(strlen(sym) + 1);
	strcpy(callee->u.name, sym);
	v = funcinst(f, ICALL, cls, callee, NULL);
	return v;
}

static void
asm_store_capture(struct func *f, struct asmop *op, int width, struct value *v)
{
	if (op->kind == ASM_MEM) {
		struct value *addr = asmopaddr(f, op);

		asmstoreval(f, addr, width, v);
	} else if (op->kind == ASM_REG) {
		struct lvalue olv = funclval(f, op->expr);

		asmstoreout(f, op, olv, true, v, width);
	} else {
		asmerr( "unexpected operand kind for hardcoded register read");
	}
}

/* Lower safe templates that read a hardcoded GPR/segment/flags into a
 * zero-argument helper returning the captured value.  The helper has no
 * prologue and only touches %rax, so the source register is read before
 * any clobber; stack pointer reads compensate for the call return address. */
static bool
asmlower_hardreg(struct func *f, const char *tmpl, struct asmop *o, size_t nops,
                 size_t nout, size_t nlabels, unsigned clobmask,
                 bool extended, bool isvolatile)
{
	const char *p, *q;
	char rname[16];
	int seg, reg, width;
	size_t idx;
	struct value *v;
	int wide = cproc_target_ptrsize != 4;

	if (!extended || nlabels || clobmask || nops != 1 || nout != 1)
		return false;
	if (!o[0].out)
		return false;
	p = asm_skipws(tmpl);
	/* pushfq/l; popq/l %0 */
	if (strncmp(p, "pushf", 5) == 0) {
		const char *q = p + 5;
		int w;

		if (*q == 'q') {
			if (!wide)
				return false;
			w = 8;
			q++;
		} else if (*q == 'l') {
			w = 4;
			q++;
		} else if (*q == 0 || *q == ';' || *q == ' ' || *q == '\t' ||
		           *q == '\n' || *q == '\r') {
			w = wide ? 8 : 4;
		} else {
			return false;
		}
		q = asm_skipws(q);
		if (*q == ';')
			q = asm_skipws(q + 1);
		if (w == 8) {
			if (strncmp(q, "popq", 4) != 0)
				return false;
			q += 4;
		} else {
			if (strncmp(q, "popl", 4) == 0)
				q += 4;
			else if (strncmp(q, "pop", 3) == 0)
				q += 3;
			else
				return false;
		}
		q = asm_skipws(q);
		q = asm_operand_ref_parse(q, o, nops, &idx);
		if (!q || idx != 0 || !asm_restblank(q))
			return false;
		v = asm_capture_call(f, w, -1, -1, 1);
		if (!v)
			return false;
		asm_store_capture(f, &o[0], w, v);
		(void)isvolatile;
		return true;
	}
	if (strncmp(p, "mov", 3) != 0)
		return false;
	p += 3;
	switch (*p) {
	case 'b': width = 1; break;
	case 'w': width = 2; break;
	case 'l': width = 4; break;
	case 'q': width = 8; break;
	default: return false;
	}
	p++;
	if (!(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
		return false;
	p = asm_skipws(p);
	p = asm_hardreg_parse(p, rname, sizeof rname, &seg, &reg);
	if (!p)
		return false;
	p = asm_skipws(p);
	if (*p != ',')
		return false;
	p = asm_skipws(p + 1);
	if (width != 4 && width != 8)
		return false;
	if (width == 8 && !wide)
		return false;
	if (seg >= 0 && width != 4)
		return false;
	if (reg == AR_RSP || reg == AR_RBP) {
		/* only simple reads of the caller's own value are safe */
	}
	if (p[0] == '%' && p[1] != '%') {
		q = asm_operand_ref_parse(p, o, nops, &idx);
		if (!q || idx != 0 || !asm_restblank(q))
			return false;
		if (wide && seg < 0 && reg == AR_RBP) {
			/* Force a real %rbp frame and read it via QBE. */
			v = funcinst(f, IFRAMEADDR, 'l', NULL, NULL);
		} else {
			v = asm_capture_call(f, width, reg, seg, 0);
		}
		if (!v)
			return false;
		asm_store_capture(f, &o[0], width, v);
		return true;
	} else if (p[0] == '%' && p[1] == '%') {
		char dname[16];
		int dseg, dreg;

		q = asm_hardreg_parse(p, dname, sizeof dname, &dseg, &dreg);
		if (!q || dseg >= 0 || dreg < 0 || !asm_restblank(q))
			return false;
		if (o[0].kind != ASM_REG || o[0].fixedreg != dreg)
			return false;
		if (dreg == AR_RSP || dreg == AR_RBP)
			return false;
		if (wide && seg < 0 && reg == AR_RBP)
			v = funcinst(f, IFRAMEADDR, 'l', NULL, NULL);
		else
			v = asm_capture_call(f, width, reg, seg, 0);
		if (!v)
			return false;
		asm_store_capture(f, &o[0], width, v);
		return true;
	}
	return false;
}

static const char *
asm_skip_quoted(const char *p)
{
	char q = *p++;

	while (*p && *p != q) {
		if (*p == '\\' && p[1])
			p++;
		p++;
	}
	return *p ? p + 1 : p;
}

/* Reject templates handed to the generic out-of-line thunk that would
 * observe the thunk's registers/stack or escape from it. */
static bool
asmthunk_safe(const char *tmpl, bool extended, unsigned clobmask,
              struct asmop *o, size_t nops)
{
	const char *p = tmpl;
	bool at_start = true;
	int npush = 0, npop = 0;

	/* Unreferenced stack-pointer constraint operands (e.g. the dummy
	 * current_stack_pointer operand in kernel alternatives) need not
	 * be marshalled; referenced SP operands are rejected below. */
	while (*p) {
		const char *word;
		size_t wl;
		char wb[24], rn[16];
		int seg, reg;

		if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f' || *p == '\v') {
			p++;
			continue;
		}
		if (*p == '\n' || *p == ';') {
			at_start = true;
			p++;
			continue;
		}
		if (*p == '#') {
			while (*p && *p != '\n')
				p++;
			continue;
		}
		if (p[0] == '/' && p[1] == '/') {
			while (*p && *p != '\n')
				p++;
			continue;
		}
		if (*p == '"' || *p == '\'') {
			p = asm_skip_quoted(p);
			continue;
		}
		if (*p == '%') {
			if (p[1] == '%') {
				const char *q = asm_hardreg_parse(p, rn, sizeof rn,
				                                  &seg, &reg);
				if (q) {
					int i;
					bool ok = false;

					if (seg >= 0) {
						/* Segment registers are not thunk
						 * state; allow explicit segment
						 * overrides/loads/stores. */
						p = q;
						at_start = false;
						continue;
					}
					if (reg == AR_RBP)
						return false;
					if (reg == AR_RSP)
						ok = true;
					if (reg >= 0 && (clobmask & (1u << reg)))
						ok = true;
					for (i = 0; !ok && i < (int)nops; i++)
						if (o[i].fixedreg == reg)
							ok = true;
					if (!ok)
						return false;
					p = q;
					at_start = false;
					continue;
				}
			}
			/* Operand reference, modifier, or basic-asm register. */
			{
				const char *s = p + 1;

				if (*s == '[') {
					const char *n = s + 1;
					size_t nl;
					int oi;

					while (*s && *s != ']')
						s++;
					nl = (size_t)(s - n);
					if (*s == ']')
						s++;
					oi = asmfindop(o, nops, n, nl);
					if (oi >= 0 && o[oi].kind == ASM_SP)
						return false;
					p = s;
					at_start = false;
					continue;
				}
				if (*s == '=' || *s == '%' || *s == '+' || *s == '-' ||
				    (*s >= '0' && *s <= '9')) {
					p = s + 1;
					/* skip operand digits */
					if (*s >= '0' && *s <= '9')
						while (*p >= '0' && *p <= '9')
							p++;
					at_start = false;
					continue;
				}
				if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) {
					const char *q = s;

					while ((*q >= 'a' && *q <= 'z') ||
					       (*q >= 'A' && *q <= 'Z') ||
					       (*q >= '0' && *q <= '9') || *q == '_')
						q++;
					if ((size_t)(q - s) < sizeof rn) {
						size_t k;
						for (k = 0; k < (size_t)(q - s); k++) {
							char c = s[k];
							if (c >= 'A' && c <= 'Z')
								c = (char)(c - 'A' + 'a');
							rn[k] = c;
						}
						rn[q - s] = 0;
						if (asmregfromname(rn, (size_t)(q - s)) >= 0) {
							if (!extended ||
							    rn[0] != 'l' /* %l[label] allowed */)
								return false;
						}
					}
					p = q;
					at_start = false;
					continue;
				}
				p++;
				at_start = false;
				continue;
			}
		}
		if ((*p >= '0' && *p <= '9')) {
			const char *q = p;

			while (*q >= '0' && *q <= '9')
				q++;
			if (*q == ':') {
				p = q + 1;
				at_start = true;
				continue;
			}
			p = q;
			at_start = false;
			continue;
		}
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		      *p == '_' || *p == '.')) {
			if (*p == ':') {
				at_start = true;
				p++;
				continue;
			}
			p++;
			continue;
		}
		word = p;
		while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		       (*p >= '0' && *p <= '9') || *p == '_' || *p == '.' ||
		       *p == '$')
			p++;
		wl = (size_t)(p - word);
		if (*p == ':') {
			p++;
			at_start = true;
			continue;
		}
		if (!at_start) {
			continue;
		}
		if (wl >= sizeof wb)
			wl = sizeof wb - 1;
		for (size_t k = 0; k < wl; k++) {
			char c = word[k];
			if (c >= 'A' && c <= 'Z')
				c = (char)(c - 'A' + 'a');
			wb[k] = c;
		}
		wb[wl] = 0;
		at_start = false;
		if (strncmp(wb, "ret", 3) == 0 &&
		    (wl == 3 || wb[3] == 'q' || wb[3] == 'l' ||
		     wb[3] == 'w' || wb[3] == 'b'))
			return false;
		if (strncmp(wb, "push", 4) == 0)
			npush++;
		if (strncmp(wb, "pop", 3) == 0 && strncmp(wb, "popcnt", 6) != 0) {
			const char *q = p;
			while (*q == ' ' || *q == '\t')
				q++;
			/* popq %rsp restores a saved/stack-switched rsp, not
			 * an ordinary stack pop. */
			if (!(q[0] == '%' && q[1] == '%' &&
			      (q[2] == 'r' || q[2] == 'R') &&
			      (q[3] == 's' || q[3] == 'S') &&
			      (q[4] == 'p' || q[4] == 'P')))
				npop++;
		}
		if (strcmp(wb, "iretq") == 0)
			npop += 5;
		else if (strcmp(wb, "iret") == 0 || strcmp(wb, "iretl") == 0)
			npop += 3;
		if (strcmp(wb, "leave") == 0 || strcmp(wb, "enter") == 0)
			return false;
		if ((wb[0] == 'j' || wb[0] == 'J') &&
		    (strcmp(wb, "jmp") == 0 || wb[1] == 'c' || wb[1] == 'e' ||
		     wb[1] == 'g' || wb[1] == 'l' || wb[1] == 'n' ||
		     wb[1] == 'o' || wb[1] == 'p' || wb[1] == 's' ||
		     wb[1] == 'z' || wb[1] == 'a' || wb[1] == 'b')) {
			const char *q = asm_skipws(p);
			bool local = false;

			if (*q == '%' || *q == '.' || (*q >= '0' && *q <= '9'))
				local = true;
			else {
				const char *r = q;
				while ((*r >= 'a' && *r <= 'z') ||
				       (*r >= 'A' && *r <= 'Z') ||
				       (*r >= '0' && *r <= '9') || *r == '_')
					r++;
				/* allow labels defined inside the template later:
				 * numeric/percent forms handled above; a bare
				 * external target is rejected */
				if (r != q && (r - q) >= 2 &&
				    (q[0] == 'j' || q[0] == 'x'))
					local = false;
			}
			if (!local)
				return false;
		}
	}
	return npush == npop;
}

/* Lower one asm statement to QBE ops; return false to use the thunk path. */
static bool
asmlower(struct func *f, const char *tmpl, struct asmop *o, size_t nops,
         size_t nout, struct asmlabel *labels, size_t nlabels, unsigned clobmask,
         bool extended, bool isvolatile, bool clobmem)
{
	struct asm_lins in1;
	struct lvalue lv;
	struct value *v, *av, *res;
	const char *p;
	int vload = (isvolatile || clobmem) != 0;

	for (size_t i = 0; i < nops; i++)
		if (o[i].kind == ASM_FLAG)
			return false; /* generic thunk handles flag outputs */
	if (asmlower_hardreg(f, tmpl, o, nops, nout, nlabels, clobmask,
	                     extended, isvolatile))
		return true;
	if (cproc_target_ptrsize == 4)
		return false;
	if (!extended) {
		/* Basic asm (no ':' operands): only lower code-free align/nop
		 * and fixed-port outb templates; anything else keeps the
		 * generic thunk path. */
		if (nops == 0 && nout == 0 && nlabels == 0 && clobmask == 0) {
			const char *q = asm_skipws(tmpl);
			if (asmtrim_eq(tmpl, "nop")) {
				funcinst(f, IVOP1, 0, mkintconst(XV_NOP), mkintconst(0));
				return true;
			}
			if (asmtrim_eq(tmpl, "fninit")) {
				funcinst(f, IVOP1, 0, mkintconst(XV_FNINIT), mkintconst(0));
				return true;
			}
			if (strncmp(q, ".p2align", 8) == 0) {
				int n = 0;
				q = asm_skipws(q + 8);
				if (*q >= '0' && *q <= '9') {
					while (*q >= '0' && *q <= '9') {
						n = n * 10 + (*q - '0');
						q++;
					}
					if (n >= 0 && n <= 31 && asm_restblank(q)) {
						funcinst(f, IREALIGN, 0, mkintconst((unsigned)n), NULL);
						return true;
					}
				}
			}
			if (strncmp(q, "outb %al, $", 11) == 0) {
				unsigned long port = 0;
				bool ok = false;
				q += 11;
				if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
					q += 2;
					while ((*q >= '0' && *q <= '9') ||
					       (*q >= 'a' && *q <= 'f') ||
					       (*q >= 'A' && *q <= 'F')) {
						int d = *q >= 'a' ? *q - 'a' + 10 :
						        *q >= 'A' ? *q - 'A' + 10 : *q - '0';
						port = port * 16 + (unsigned)d;
						q++;
						ok = true;
					}
				} else {
					while (*q >= '0' && *q <= '9') {
						port = port * 10 + (unsigned)(*q - '0');
						q++;
						ok = true;
					}
				}
				if (ok && port <= 255 && asm_restblank(q)) {
					funcinst(f, IVOP1, 0,
					         mkintconst(XV_OUTB_IMM_BASE + port),
					         mkintconst(0));
					return true;
				}
			}
		}
		return false;
	}
	if (nops == 0 && nout == 0 && nlabels == 0 && clobmask == 0) {
		if (asmtry_alt0(f, tmpl))
			return true;
		if (asmtrim_eq(tmpl, "rep; nop") || asmtrim_eq(tmpl, "pause")) {
			funcinst(f, IVOP1, 0, mkintconst(XV_PAUSE), mkintconst(0));
			return true;
		}
		if (asmtrim_eq(tmpl, "mfence")) {
			funcinst(f, IVOP1, 0, mkintconst(XV_MFENCE), mkintconst(0));
			return true;
		}
		if (asmtrim_eq(tmpl, "lfence")) {
			funcinst(f, IVOP1, 0, mkintconst(XV_LFENCE), mkintconst(0));
			return true;
		}
		if (asmtrim_eq(tmpl, "sfence")) {
			funcinst(f, IVOP1, 0, mkintconst(XV_SFENCE), mkintconst(0));
			return true;
		}
		if (asmtrim_eq(tmpl, "swapgs")) {
			funcinst(f, IVOP1, 0, mkintconst(XV_SWAPGS), mkintconst(0));
			return true;
		}
		if (asmtrim_eq(tmpl, "wbinvd")) {
			funcinst(f, IVOP1, 0, mkintconst(XV_WBINVD), mkintconst(0));
			return true;
		}
		if (asmtrim_eq(tmpl, "nop")) {
			funcinst(f, IVOP1, 0, mkintconst(XV_NOP), mkintconst(0));
			return true;
		}
	}
	/* rdtsc_ordered(): ALTERNATIVE_2("rdtsc", "lfence; rdtsc", ...,
	 * "rdtscp", ...) with EAX/EDX outputs and ECX clobber. */
	if (nlabels == 0 && clobmask == (1u << AR_RCX) &&
	    nops == 2 && nout == 2 &&
	    strstr(tmpl, "lfence; rdtsc") != NULL &&
	    strstr(tmpl, "rdtscp") != NULL &&
	    strstr(tmpl, ".altinstructions") != NULL &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].out && !o[1].in &&
	    o[1].fixedreg == AR_RDX) {
		struct value *lo = funcinst(f, IRDTSCO, 'l', NULL, NULL);
		struct value *hi = funcinst(f, IRDMSRHI, 'l', lo, NULL);
		struct lvalue olv;
		olv = funclval(f, o[0].expr);
		asmstoreout(f, &o[0], olv, false, lo, 8);
		olv = funclval(f, o[1].expr);
		asmstoreout(f, &o[1], olv, false, hi, 8);
		return true;
	}
	/* Fallback __get_user_asm pattern (used when asm-goto-output is
	 * unavailable): 1: mov %[umem],%[output] plus EFAULT_REG exception
	 * fixup, with outputs err and value and tied err input.  Lower to
	 * the native nocheck user-access ops like the asm-goto form. */
	if (nlabels == 0 && clobmask == 0 && nops == 4 && nout == 2 &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg < 0 &&
	    o[1].kind == ASM_REG && o[1].out && !o[1].in &&
	    o[1].fixedreg == AR_RAX &&
	    o[2].kind == ASM_MEM && o[2].in &&
	    o[3].kind == ASM_REG && o[3].in && !o[3].out &&
	    o[3].tied == 0 &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "1:") != NULL) {
		int w = asmgotomovwidth(tmpl);
		if (w > 0) {
			struct value *addr = asmopaddr(f, &o[2]);
			if (addr) {
				int op = w == 1 ? IGETUSERN1 : w == 2 ? IGETUSERN2 :
				         w == 4 ? IGETUSERN4 : IGETUSERN8;
				struct value *err = funcinst(f, op, 'l', addr, NULL);
				struct value *val = funcinst(f, IGETUSERVAL, 'l', err, NULL);
				struct lvalue olv;
				olv = funclval(f, o[0].expr);
				asmstoreout(f, &o[0], olv, false, err, 8);
				olv = funclval(f, o[1].expr);
				asmstoreout(f, &o[1], olv, false, val, 8);
				return true;
			}
		}
	}
	/* unsafe_put_user / unsafe_get_user asm goto: lower to the native
	 * user-access ops (the checked/no-check __put_user_N/__get_user_N
	 * helpers with the fixed-register ABI), then branch on the error to
	 * the asm goto label.  The generic path otherwise creates one
	 * out-of-line stack-marshalling thunk per site. */
	if (nlabels == 1 && clobmask == 0 && labels[0].go) {
		int w = asmgotomovwidth(tmpl);

		if (w > 0 && nout == 0 && nops == 2
		&& o[0].kind == ASM_REG && o[0].in
		&& o[1].kind == ASM_MEM && o[1].in) {
			bool haslv = false;
			struct lvalue lvv = {0};
			struct value *val = asmopvalue(f, &o[0], &lvv, &haslv);
			struct value *ptr = asmopaddr(f, &o[1]);
			if (val && ptr) {
				int op = w == 1 ? IPUTUSERN1 : w == 2 ? IPUTUSERN2 :
				         w == 4 ? IPUTUSERN4 : IPUTUSERN8;
				struct value *err = funcinst(f, op, 'l', ptr, val);
				struct value *ne = funcinst(f, ICNEL, 'w', err, mkintconst(0));
				struct block *next = mkblock("asm_goto_next");
				funcjnz(f, ne, NULL, labels[0].go->label, next);
				funclabel(f, next);
				return true;
			}
		}
		if (w > 0 && nout == 1 && nops == 2
		&& o[0].kind == ASM_REG && o[0].out
		&& o[1].kind == ASM_MEM && o[1].in) {
			struct value *ptr = asmopaddr(f, &o[1]);
			if (ptr) {
				int op = w == 1 ? IGETUSERN1 : w == 2 ? IGETUSERN2 :
				         w == 4 ? IGETUSERN4 : IGETUSERN8;
				struct value *err = funcinst(f, op, 'l', ptr, NULL);
				struct value *val = funcinst(f, IGETUSERVAL, 'l', err, NULL);
				struct value *ne = funcinst(f, ICNEL, 'w', err, mkintconst(0));
				struct lvalue olv = funclval(f, o[0].expr);
				struct block *next;
				asmstoreout(f, &o[0], olv, true, val,
				            o[0].expr->type->size);
				next = mkblock("asm_goto_next");
				funcjnz(f, ne, NULL, labels[0].go->label, next);
				funclabel(f, next);
				return true;
			}
		}
	}
	/* put_user/__put_user special-ABI call: value in %rax, ptr in %rcx,
	 * error returned in %ecx, %rbx clobbered.  Lower to a native op
	 * instead of a thunk that marshals an operand block. */
	if (nlabels == 0 && clobmask == (1u << AR_RBX) &&
	    nout >= 1 && nout + 2 <= nops) {
		const char *p = tmpl;
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (strncmp(p, "call __put_user_", 16) == 0) {
			p += 16;
			bool nocheck = false;
			if (strncmp(p, "nocheck_", 8) == 0) {
				nocheck = true;
				p += 8;
			}
			if (strncmp(p, "%c[size]", 8) == 0) {
				p += 8;
				while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
					p++;
				if (*p == 0) {
					long sz = -1;
					for (size_t j = 0; j < nops; j++)
						if (o[j].kind == ASM_IMM && o[j].name &&
						    strcmp(o[j].name, "size") == 0)
							sz = o[j].imm.off;
					int pop = -1;
					if (sz == 1) pop = nocheck ? IPUTUSERN1 : IPUTUSER1;
					else if (sz == 2) pop = nocheck ? IPUTUSERN2 : IPUTUSER2;
					else if (sz == 4) pop = nocheck ? IPUTUSERN4 : IPUTUSER4;
					else if (sz == 8) pop = nocheck ? IPUTUSERN8 : IPUTUSER8;
					if (pop >= 0 && o[0].kind == ASM_REG && o[0].out) {
						int pti = -1, vali = -1;
						for (size_t j = nout; j < nops; j++) {
							if (o[j].kind != ASM_REG || !o[j].in)
								continue;
							if (o[j].tied == 0)
								pti = (int)j;
							else if (o[j].fixedreg == AR_RAX)
								vali = (int)j;
						}
						if (pti >= 0 && vali >= 0) {
							bool haslv = false;
							struct lvalue lvp = {0}, lvv = {0};
							struct value *pv = asmopvalue(f, &o[pti], &lvp, &haslv);
							struct value *vv = asmopvalue(f, &o[vali], &lvv, &haslv);
							if (pv && vv) {
								struct value *err = funcinst(f, pop, 'l', pv, vv);
								struct lvalue olv = funclval(f, o[0].expr);
								asmstoreout(f, &o[0], olv, true, err,
								            o[0].expr->type->size);
								return true;
							}
						}
					}
				}
			}
		}
	}
	/* get_user/__get_user special-ABI call: ptr in %rax; returns error
	 * in %eax and value in %rdx. */
	if (nlabels == 0 && clobmask == 0 && nout >= 2 && nout + 2 <= nops) {
		const char *p = tmpl;
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (strncmp(p, "call __get_user_", 16) == 0) {
			p += 16;
			bool nocheck = false;
			if (strncmp(p, "nocheck_", 8) == 0) {
				nocheck = true;
				p += 8;
			}
			if (strncmp(p, "%c[size]", 8) == 0) {
				p += 8;
				while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
					p++;
				if (*p == 0) {
					long sz = -1;
					for (size_t j = 0; j < nops; j++)
						if (o[j].kind == ASM_IMM && o[j].name &&
						    strcmp(o[j].name, "size") == 0)
							sz = o[j].imm.off;
					int gop = -1;
					if (sz == 1) gop = nocheck ? IGETUSERN1 : IGETUSER1;
					else if (sz == 2) gop = nocheck ? IGETUSERN2 : IGETUSER2;
					else if (sz == 4) gop = nocheck ? IGETUSERN4 : IGETUSER4;
					else if (sz == 8) gop = nocheck ? IGETUSERN8 : IGETUSER8;
					int pti = -1;
					for (size_t j = nout; j < nops; j++)
						if (o[j].kind == ASM_REG && o[j].in && o[j].tied == 0)
							pti = (int)j;
					if (gop >= 0 && pti >= 0 &&
					    o[0].kind == ASM_REG && o[0].out &&
					    o[1].kind == ASM_REG && o[1].out) {
						bool haslv = false;
						struct lvalue lvp = {0};
						struct value *pv = asmopvalue(f, &o[pti], &lvp, &haslv);
						if (pv) {
							struct value *err = funcinst(f, gop, 'l', pv, NULL);
							struct value *val = funcinst(f, IGETUSERVAL, 'l', err, NULL);
							struct lvalue lv0 = funclval(f, o[0].expr);
							struct lvalue lv1 = funclval(f, o[1].expr);
							asmstoreout(f, &o[0], lv0, true, err,
							            o[0].expr->type->size);
							asmstoreout(f, &o[1], lv1, true, val,
							            o[1].expr->type->size);
							return true;
						}
					}
				}
			}
		}
	}
	/* x86 BUG/WARN: ud2 plus a __bug_table metadata entry.  Emit a
	 * native IR op so the ud2 and metadata live at the call site
	 * instead of an out-of-line thunk call (and its ABI overhead). */
	if (nlabels == 0 && nout == 0 && nops == 4 && clobmask == 0 &&
	    strstr(tmpl, "__bug_table") != NULL &&
	    strstr(tmpl, "0x0f, 0x0b") != NULL &&
	    strstr(tmpl, "%c3") != NULL &&
	    o[0].kind == ASM_IMM && o[0].imm.sym != NULL &&
	    o[0].imm.off == 0 &&
	    o[1].kind == ASM_IMM && !o[1].imm.sym &&
	    o[2].kind == ASM_IMM && !o[2].imm.sym &&
	    o[3].kind == ASM_IMM && !o[3].imm.sym &&
	    o[1].imm.off >= 0 && o[1].imm.off <= 0xffff &&
	    o[2].imm.off >= 0 && o[2].imm.off <= 0xffff &&
	    o[3].imm.off > 0 && o[3].imm.off <= 0xff) {
		unsigned long long pk;
		pk = (unsigned long long)(o[1].imm.off & 0xffff);
		pk |= (unsigned long long)(o[2].imm.off & 0xffff) << 16;
		pk |= (unsigned long long)(o[3].imm.off & 0xff) << 32;
		if (strstr(tmpl, ".discard.reachable") != NULL)
			pk |= 1ULL << 40;
		funcinst(f, IBUG, 0, asmglobalval(o[0].imm.sym), mkintconst(pk));
		return true;
	}
	/* copy_user_generic: rep movsb / call rep_movs_alternative with uaccess
	 * extable; fixed RCX/RDI/RSI inout operands and stack-pointer constraint. */
	if (nlabels == 0 && clobmask == (1u << AR_RAX) && nops == 4 && nout == 4 &&
	    strstr(tmpl, "rep movsb") != NULL &&
	    strstr(tmpl, "rep_movs_alternative") != NULL &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    o[0].kind == ASM_REG && o[0].out && o[0].in &&
	    o[0].fixedreg == AR_RCX &&
	    o[1].kind == ASM_REG && o[1].out && o[1].in &&
	    o[1].fixedreg == AR_RDI &&
	    o[2].kind == ASM_REG && o[2].out && o[2].in &&
	    o[2].fixedreg == AR_RSI &&
	    o[3].kind == ASM_SP) {
		bool haslv = true;
		struct lvalue lv0 = {0}, lv1 = {0}, lv2 = {0};
		struct value *len, *to, *from;
		len = asmopvalue(f, &o[0], &lv0, &haslv);
		to = asmopvalue(f, &o[1], &lv1, &haslv);
		from = asmopvalue(f, &o[2], &lv2, &haslv);
		if (len && to && from) {
			struct value *len2, *to2, *from2;
			funcinst(f, IREPSTOS0, 0, to, len);
			funcinst(f, IUSERMOVS1, 0, from, NULL);
			len2 = funcinst(f, IUSERMOVS, 'l', NULL, NULL);
			to2 = funcinst(f, IGETRDI, 'l', len2, NULL);
			from2 = funcinst(f, IGETRSI, 'l', to2, NULL);
			asmstoreout(f, &o[0], funclval(f, o[0].expr), false, len2, 8);
			asmstoreout(f, &o[1], funclval(f, o[1].expr), false, to2, 8);
			asmstoreout(f, &o[2], funclval(f, o[2].expr), false, from2, 8);
			return true;
		}
	}
	if (nlabels || clobmask) {
		/* asm goto RMWcc bitops: handled below */
		if (nlabels == 1 && clobmask == 0 && nout == 0) {
			const char *q = tmpl;
			struct asm_lins gt;
			bool locked = false;

			while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')
				q++;
			if (strncmp(q, "lock ", 5) == 0) {
				locked = true;
				q += 5;
				while (*q == ' ' || *q == '\t')
					q++;
			}
			/* QBE's native xadd/bitop lowering is unlocked; keep
			 * the lock prefix by falling back to the raw thunk. */
			if (locked)
				return false;
			if (asmparse1(&q, &gt, o, nops) && gt.nop >= 1 &&
			    gt.nop <= 2) {
				bool isbit = gt.nop == 2 &&
				    (strcmp(gt.mn, "btsq") == 0 ||
				     strcmp(gt.mn, "btrq") == 0 ||
				     strcmp(gt.mn, "btcq") == 0);
				bool isdec = gt.nop == 1 &&
				    (strcmp(gt.mn, "decl") == 0 ||
				     strcmp(gt.mn, "incl") == 0 ||
				     strcmp(gt.mn, "decq") == 0 ||
				     strcmp(gt.mn, "incq") == 0);
				bool isbin = gt.nop == 2 &&
				    (strcmp(gt.mn, "subl") == 0 ||
				     strcmp(gt.mn, "addl") == 0 ||
				     strcmp(gt.mn, "subq") == 0 ||
				     strcmp(gt.mn, "addq") == 0);
				while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')
					q++;
				if ((isbit && q[0] == 'j' && q[1] == 'c') ||
				    (isdec && q[0] == 'j' && q[1] == 'e') ||
				    (isbin && q[0] == 'j' && (q[1] == 'e' || q[1] == 's'))) {
					int jcc = q[1];
					q += 2;
					while (*q == ' ' || *q == '\t')
						q++;
					if (strncmp(q, "%l[", 3) == 0) {
						const char *np = q + 3, *ne = np;
						while (*ne && *ne != ']')
							ne++;
						if (*ne == ']' &&
						    labels[0].name &&
						    strlen(labels[0].name) == (size_t)(ne - np) &&
						    memcmp(np, labels[0].name, ne - np) == 0) {
							q = ne + 1;
							while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')
								q++;
							if (*q == 0) {
								if (isbit) {
									struct asmop *bit = &o[gt.op[0].idx];
									struct asmop *mem = &o[gt.op[1].idx];
									if (mem->kind == ASM_MEM) {
										bool haslv = false;
										struct lvalue lv = {0};
										struct value *v = asmopvalue(f, bit, &lv, &haslv);
										if (v) {
											struct value *av = asmopaddr(f, mem);
											int op = strcmp(gt.mn, "btsq") == 0 ? IBTSQ :
											         strcmp(gt.mn, "btrq") == 0 ? IBTRQ : IBTCQ;
											struct value *old = funcinst(f, op, 'l', v, av);
											struct block *next;
											funcjnz(f, old, NULL, labels[0].go->label, next = mkblock("asm_goto_next"));
											funclabel(f, next);
											return true;
										}
									}
								} else if (isdec) {
									struct asmop *mem = &o[gt.op[0].idx];
									if (mem->kind == ASM_MEM) {
										struct value *av = asmopaddr(f, mem);
										int isq = strcmp(gt.mn, "decq") == 0 ||
										          strcmp(gt.mn, "incq") == 0;
										int isinc = gt.mn[0] == 'i';
										struct value *delta = mkintconst(isinc ? 1 : (unsigned long long)-1);
										struct value *old = funcinst(f, isq ? IXADDQ : IXADDL,
										                             'l', delta, av);
										unsigned long long want = isinc ? (isq ? ~0ULL : 0xffffffffULL) : 1;
										struct value *cmp = funcinst(f, isq ? ICEQL : ICEQW, 'w',
										                             old, mkintconst(want));
										struct block *next;
										funcjnz(f, cmp, NULL, labels[0].go->label, next = mkblock("asm_goto_next"));
										funclabel(f, next);
										return true;
									}
								} else if (isbin) {
									struct asmop *valop = &o[gt.op[0].idx];
									struct asmop *mem = &o[gt.op[1].idx];
									if (mem->kind == ASM_MEM) {
										bool haslv = false;
										struct lvalue lv = {0};
										struct value *val = asmopvalue(f, valop, &lv, &haslv);
										if (val) {
											struct value *av = asmopaddr(f, mem);
											int isq = gt.mn[3] == 'q';
											int isadd = gt.mn[0] == 'a';
											int ccls = isq ? 'l' : 'w';
											struct value *delta = isadd ? val :
												funcinst(f, ISUB, 'l', mkintconst(0), val);
											struct value *old = funcinst(f, isq ? IXADDQ : IXADDL,
											                             'l', delta, av);
											struct value *nw = funcinst(f, isadd ? IADD : ISUB,
											                             ccls, old, val);
											struct value *cmp;
											if (jcc == 'e')
												cmp = funcinst(f, isq ? ICEQL : ICEQW, 'w', nw, mkintconst(0));
											else
												cmp = funcinst(f, isq ? ICSLTL : ICSLTW, 'w', nw, mkintconst(0));
											struct block *next;
											funcjnz(f, cmp, NULL, labels[0].go->label, next = mkblock("asm_goto_next"));
											funclabel(f, next);
											return true;
										}
									}
								}
							}
						}
					}
				}
			}
		}
		return false;
	}

	/* Empty asm template: an input-only asm has no instructions and no
	 * outputs, so evaluating its operands then emitting a barrier is
	 * equivalent (and avoids a thunk call). */
	if (nlabels == 0 && clobmask == 0 && asmblank(tmpl) && nout == 0) {
		bool ok = true;
		for (size_t i = 0; i < nops && ok; i++) {
			if (!o[i].in)
				continue;
			if (o[i].kind == ASM_REG) {
				bool haslv = false;
				struct lvalue ilv = {0};
				if (!asmopvalue(f, &o[i], &ilv, &haslv))
					ok = false;
			} else if (o[i].kind == ASM_MEM) {
				if (!asmopaddr(f, &o[i]))
					ok = false;
			}
		}
		if (ok) {
			funcinst(f, IBARRIER, 0, NULL, NULL);
			return true;
		}
	}
	/* Empty template with "+r" inout operands: load and store the same
	 * value back (preserves volatile lvalue accesses without a thunk). */
	if (nlabels == 0 && clobmask == 0 && asmblank(tmpl) &&
	    nout > 0 && nout == nops) {
		bool ok = true;
		for (size_t i = 0; i < nout && ok; i++)
			if (o[i].kind != ASM_REG || !o[i].out || !o[i].in)
				ok = false;
		if (ok) {
			for (size_t i = 0; i < nout; i++) {
				bool haslv = true;
				struct lvalue ilv = funclval(f, o[i].expr);
				struct value *v = asmopvalue(f, &o[i], &ilv, &haslv);
				if (!v) {
					ok = false;
					break;
				}
				asmstoreout(f, &o[i], ilv, true, v,
				            o[i].expr->type->size);
			}
			if (ok)
				return true;
		}
	}

	/* Empty asm template with tied register operands, e.g.
	 * OPTIMIZER_HIDE_VAR / RELOC_HIDE: lower to a plain value copy
	 * instead of an out-of-line thunk. */
	if (nlabels == 0 && clobmask == 0 && asmblank(tmpl) &&
	    nout > 0 && nout <= nops) {
		struct value **vals = xmalloc(nout * sizeof vals[0]);
		bool ok = true;
		for (size_t i = 0; i < nout && ok; i++) {
			int ti = -1;
			for (size_t j = nout; j < nops; j++)
				if (o[j].in && o[j].tied == (int)i) {
					ti = (int)j;
					break;
				}
			if (ti < 0 || o[i].kind != ASM_REG || !o[i].out) {
				ok = false;
				break;
			}
			lv = (struct lvalue){0};
			bool haslv = false;
			vals[i] = asmopvalue(f, &o[ti], &lv, &haslv);
			if (!vals[i])
				ok = false;
		}
		if (ok) {
			for (size_t i = 0; i < nout; i++) {
				struct lvalue olv = funclval(f, o[i].expr);
				asmstoreout(f, &o[i], olv, true, vals[i],
				            o[i].expr->type->size);
			}
			free(vals);
			return true;
		}
		free(vals);
	}

	/* zero-operand single-instruction barriers/port ops */
	if (asmtrim_eq(tmpl, "cli")) {
		funcinst(f, ICLI, 0, NULL, NULL);
		return true;
	}
	if (asmtrim_eq(tmpl, "sti")) {
		funcinst(f, ISTI, 0, NULL, NULL);
		return true;
	}
	if (asmtrim_eq(tmpl, "hlt")) {
		funcinst(f, IHALT, 0, NULL, NULL);
		return true;
	}
	if (asmtrim_eq(tmpl, "sti; hlt")) {
		funcinst(f, ISTI, 0, NULL, NULL);
		funcinst(f, IHALT, 0, NULL, NULL);
		return true;
	}
	if (nops == 0)
		return false;

	/* __arch_hweight32/64 ALTERNATIVE call/popcnt sites. */
	if (nlabels == 0 && clobmask == 0 && nops == 2 && nout == 1 &&
	    strstr(tmpl, ".altinstructions") != NULL &&
	    strstr(tmpl, "call __sw_hweight") != NULL &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].in && !o[1].out &&
	    o[1].fixedreg == AR_RDI) {
		int op;
		if (strstr(tmpl, "call __sw_hweight64") != NULL &&
		    strstr(tmpl, "popcntq") != NULL)
			op = IHWEIGHT64;
		else if (strstr(tmpl, "call __sw_hweight32") != NULL &&
		         strstr(tmpl, "popcntl") != NULL)
			op = IHWEIGHT32;
		else
			op = 0;
		if (op) {
			bool haslv = false;
			struct lvalue ilv = {0}, olv;
			struct value *v = asmopvalue(f, &o[1], &ilv, &haslv);
			if (v) {
				struct value *r = funcinst(f, op, 'l', v, NULL);
				olv = funclval(f, o[0].expr);
				asmstoreout(f, &o[0], olv, false, r, 8);
				return true;
			}
		}
	}
	/* memset16/32/64: rep stosw/l/q with inout RDI/RCX and fixed RAX. */
	if (nlabels == 0 && clobmask == 0 && nops == 3 && nout == 2 &&
	    (asmtrim_eq(tmpl, "rep stosw") ||
	     asmtrim_eq(tmpl, "rep stosl") ||
	     asmtrim_eq(tmpl, "rep stosq")) &&
	    o[0].kind == ASM_REG && o[0].out && o[0].in &&
	    o[0].fixedreg == AR_RDI &&
	    o[1].kind == ASM_REG && o[1].out && o[1].in &&
	    o[1].fixedreg == AR_RCX &&
	    o[2].kind == ASM_REG && o[2].in && !o[2].out &&
	    o[2].fixedreg == AR_RAX) {
		bool haslv = true;
		struct lvalue lv0 = {0}, lv1 = {0}, lv2 = {0};
		struct value *sv, *nv, *vv;
		int op = asmtrim_eq(tmpl, "rep stosw") ? IREPSTOSW :
		         asmtrim_eq(tmpl, "rep stosl") ? IREPSTOSL : IREPSTOSQ;
		sv = asmopvalue(f, &o[0], &lv0, &haslv);
		nv = asmopvalue(f, &o[1], &lv1, &haslv);
		haslv = false;
		vv = asmopvalue(f, &o[2], &lv2, &haslv);
		if (sv && nv && vv) {
			struct value *snew, *nnew;
			funcinst(f, IREPSTOS0, 0, sv, nv);
			snew = funcinst(f, op, 'l', vv, NULL);
			nnew = funcinst(f, IGETRCX, 'l', snew, NULL);
			asmstoreout(f, &o[0], funclval(f, o[0].expr), false, snew, 8);
			asmstoreout(f, &o[1], funclval(f, o[1].expr), false, nnew, 8);
			return true;
		}
	}
	/* __clear_user: rep stosb / call rep_stos_alternative with uaccess
	 * extable; RCX/RDI inout operands and fixed RAX value input. */
	if (nlabels == 0 && clobmask == 0 && nops == 4 && nout == 3 &&
	    strstr(tmpl, "rep stosb") != NULL &&
	    strstr(tmpl, "rep_stos_alternative") != NULL &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    o[0].kind == ASM_REG && o[0].out && o[0].in &&
	    o[0].fixedreg == AR_RCX &&
	    o[1].kind == ASM_REG && o[1].out && o[1].in &&
	    o[1].fixedreg == AR_RDI &&
	    o[2].kind == ASM_SP &&
	    o[3].kind == ASM_REG && o[3].in && !o[3].out &&
	    o[3].fixedreg == AR_RAX) {
		bool haslv = true;
		struct lvalue lv0 = {0}, lv1 = {0}, lv3 = {0};
		struct value *len, *addr, *val;
		len = asmopvalue(f, &o[0], &lv0, &haslv);
		addr = asmopvalue(f, &o[1], &lv1, &haslv);
		haslv = false;
		val = asmopvalue(f, &o[3], &lv3, &haslv);
		if (len && addr && val) {
			struct value *len2, *addr2;
			funcinst(f, IREPSTOS0, 0, addr, len);
			len2 = funcinst(f, IUSERSTOS, 'l', val, NULL);
			addr2 = funcinst(f, IGETRDI, 'l', len2, NULL);
			asmstoreout(f, &o[0], funclval(f, o[0].expr), false, len2, 8);
			asmstoreout(f, &o[1], funclval(f, o[1].expr), false, addr2, 8);
			return true;
		}
	}
	/* Kernel exception-table segment loads:
	 *   1: movl %k0,%%ss  with EX_TYPE_ZERO_REG retrying the load. */
	if (nlabels == 0 && clobmask == 0 && nops == 1 && nout == 1 &&
	    o[0].kind == ASM_REG && o[0].out && o[0].in &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "movl %k0,%%") != NULL) {
		int seg = -1;
		if (strstr(tmpl, "%%ss")) seg = XSEG_SS;
		else if (strstr(tmpl, "%%ds")) seg = XSEG_DS;
		else if (strstr(tmpl, "%%es")) seg = XSEG_ES;
		else if (strstr(tmpl, "%%fs")) seg = XSEG_FS;
		else if (strstr(tmpl, "%%gs")) seg = XSEG_GS;
		if (seg >= 0) {
			bool haslv = true;
			struct lvalue ilv = funclval(f, o[0].expr);
			struct value *v = asmopvalue(f, &o[0], &ilv, &haslv);
			if (v) {
				struct value *r = funcinst(f, ILOADSEG, 'l', v,
				                           mkintconst((unsigned)seg));
				asmstoreout(f, &o[0], ilv, true, r, 8);
				return true;
			}
		}
	}
	/* 1: movw %0, %%fs with EX_TYPE_CLEAR_FS fixup. */
	if (nlabels == 0 && clobmask == 0 && nops == 1 && nout == 0 &&
	    o[0].kind == ASM_REG && o[0].in && !o[0].out &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "%%fs") != NULL &&
	    strstr(tmpl, "movw") != NULL) {
		bool haslv = false;
		struct lvalue ilv = {0};
		struct value *v = asmopvalue(f, &o[0], &ilv, &haslv);
		if (v) {
			funcinst(f, IVOP1, 0, mkintconst(XV_LOADSEGFS), v);
			return true;
		}
	}
	/* native_lkgs: LKGS %edi with EX_TYPE_ZERO_REG on %edi. */
	if (nlabels == 0 && clobmask == 0 && nops == 1 && nout == 1 &&
	    o[0].kind == ASM_REG && o[0].out && o[0].in &&
	    o[0].fixedreg == AR_RDI &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "0xf2,0x0f,0x00,0xf7") != NULL) {
		bool haslv = true;
		struct lvalue ilv = funclval(f, o[0].expr);
		struct value *v = asmopvalue(f, &o[0], &ilv, &haslv);
		if (v) {
			struct value *r = funcinst(f, ILKGS, 'l', v, NULL);
			asmstoreout(f, &o[0], ilv, true, r, 8);
			return true;
		}
	}
	/* simple single-instruction memory ops: sgdt/sidt/lgdt/lidt/clflush */
	if (nlabels == 0 && clobmask == 0 && nops == 1 && nout <= 1) {
		const char *p = tmpl;
		struct asm_lins in1;
		if (asmparse1(&p, &in1, o, nops) && asm_restblank(p) &&
		    in1.nop == 1) {
			struct asmop *op = &o[in1.op[0].idx];
			uint64_t sel = 0;
			if (strcmp(in1.mn, "sgdt") == 0) sel = XV_SGDT;
			else if (strcmp(in1.mn, "sidt") == 0) sel = XV_SIDT;
			else if (strcmp(in1.mn, "lgdt") == 0) sel = XV_LGDT;
			else if (strcmp(in1.mn, "lidt") == 0) sel = XV_LIDT;
			else if (strcmp(in1.mn, "clflush") == 0) sel = XV_CLFLUSH;
			else if (strcmp(in1.mn, "fxsaveq") == 0) sel = XV_FXSAVEQ;
			else if (strcmp(in1.mn, "fxsave") == 0) sel = XV_FXSAVEQ;
			else if (strcmp(in1.mn, "ldmxcsr") == 0) sel = XV_LDMXCSR;
			if (sel) {
				if (op->kind == ASM_MEM) {
					struct value *a = asmopaddr(f, op);
					if (!a)
						return false;
					if ((int)nout != (int)op->out)
						return false;
					funcinst(f, IVOP1, 0, mkintconst(sel), a);
					return true;
				}
				if (op->kind == ASM_REG && !op->out && op->in &&
				    nout == 0) {
					bool haslv = false;
					struct lvalue slv = {0};
					v = asmopvalue(f, op, &slv, &haslv);
					if (!v)
						return false;
					funcinst(f, IVOP1, 0, mkintconst(sel), v);
					return true;
				}
			}
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 1 && nout == 0 &&
	    asmtrim_eq(tmpl, "invlpg (%0)") &&
	    o[0].kind == ASM_REG && o[0].in && !o[0].out) {
		bool haslv = false;
		struct lvalue ilv = {0};
		struct value *v = asmopvalue(f, &o[0], &ilv, &haslv);
		if (v) {
			funcinst(f, IVOP1, 0, mkintconst(XV_INVLPG), v);
			return true;
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 4 && nout == 3 &&
	    strstr(tmpl, "rdmsr") != NULL &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "xor") != NULL &&
	    strstr(tmpl, "# ALT: oldinstr") == NULL &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg < 0 &&
	    o[1].kind == ASM_REG && o[1].out && !o[1].in &&
	    o[1].fixedreg == AR_RAX &&
	    o[2].kind == ASM_REG && o[2].out && !o[2].in &&
	    o[2].fixedreg == AR_RDX &&
	    o[3].kind == ASM_REG && o[3].in && !o[3].out &&
	    o[3].fixedreg == AR_RCX) {
		bool haslv = false;
		struct lvalue mlv = {0}, olv;
		struct value *msr = asmopvalue(f, &o[3], &mlv, &haslv);
		if (msr) {
			struct value *err = funcinst(f, IRDMSRSAFE, 'l', msr, NULL);
			struct value *lo = funcinst(f, IRDMSRSAFELO, 'l', err, NULL);
			struct value *hi = funcinst(f, IRDMSRSAFEHI, 'l', lo, NULL);
			olv = funclval(f, o[0].expr); asmstoreout(f, &o[0], olv, false, err, 8);
			olv = funclval(f, o[1].expr); asmstoreout(f, &o[1], olv, false, lo, 8);
			olv = funclval(f, o[2].expr); asmstoreout(f, &o[2], olv, false, hi, 8);
			return true;
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 4 && nout == 1 &&
	    strstr(tmpl, "wrmsr") != NULL &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "xor") != NULL &&
	    strstr(tmpl, "# ALT: oldinstr") == NULL &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].in && !o[1].out &&
	    o[1].fixedreg == AR_RCX &&
	    o[2].kind == ASM_REG && o[2].in && !o[2].out &&
	    o[2].tied == 0 &&
	    o[3].kind == ASM_REG && o[3].in && !o[3].out &&
	    o[3].fixedreg == AR_RDX) {
		bool haslv = false;
		struct lvalue mlv = {0}, llv = {0}, hlv = {0}, olv;
		struct value *msr = asmopvalue(f, &o[1], &mlv, &haslv);
		struct value *lo = asmopvalue(f, &o[2], &llv, &haslv);
		struct value *hi = asmopvalue(f, &o[3], &hlv, &haslv);
		if (msr && lo && hi) {
			struct value *err;
			funcinst(f, IWRMSRLO, 0, msr, lo);
			err = funcinst(f, IWRMSRSAFE, 'l', hi, NULL);
			olv = funclval(f, o[0].expr);
			asmstoreout(f, &o[0], olv, false, err, 8);
			return true;
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 3 && nout == 0 &&
	    asmtrim_eq(tmpl, "wrmsr") &&
	    o[0].kind == ASM_REG && o[0].in && !o[0].out &&
	    o[0].fixedreg == AR_RCX &&
	    o[1].kind == ASM_REG && o[1].in && !o[1].out &&
	    o[1].fixedreg == AR_RAX &&
	    o[2].kind == ASM_REG && o[2].in && !o[2].out &&
	    o[2].fixedreg == AR_RDX) {
		bool haslv = false;
		struct lvalue mlv = {0}, llv = {0}, hlv = {0};
		struct value *msr = asmopvalue(f, &o[0], &mlv, &haslv);
		struct value *lo = asmopvalue(f, &o[1], &llv, &haslv);
		struct value *hi = asmopvalue(f, &o[2], &hlv, &haslv);
		if (msr && lo && hi) {
			funcinst(f, IWRMSRLO, 0, msr, lo);
			funcinst(f, IWRMSRPLAIN, 0, hi, NULL);
			return true;
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 3 && nout == 2 &&
	    asmtrim_eq(tmpl, "rdpmc") &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].out && !o[1].in &&
	    o[1].fixedreg == AR_RDX &&
	    o[2].kind == ASM_REG && o[2].in && !o[2].out &&
	    o[2].fixedreg == AR_RCX) {
		bool haslv = false;
		struct lvalue clv = {0}, olv;
		struct value *cnt = asmopvalue(f, &o[2], &clv, &haslv);
		if (cnt) {
			struct value *lo = funcinst(f, IRDPMC, 'l', cnt, NULL);
			struct value *hi = funcinst(f, IRDMSRHI, 'l', lo, NULL);
			olv = funclval(f, o[0].expr); asmstoreout(f, &o[0], olv, false, lo, 8);
			olv = funclval(f, o[1].expr); asmstoreout(f, &o[1], olv, false, hi, 8);
			return true;
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 3 && nout == 2 &&
	    strstr(tmpl, "rdmsr") != NULL &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "# ALT: oldinstr") == NULL &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].out && !o[1].in &&
	    o[1].fixedreg == AR_RDX &&
	    o[2].kind == ASM_REG && o[2].in && !o[2].out &&
	    o[2].fixedreg == AR_RCX) {
		bool haslv = false;
		struct lvalue mlv = {0}, olv;
		struct value *msr = asmopvalue(f, &o[2], &mlv, &haslv);
		if (msr) {
			struct value *lo = funcinst(f, IRDMSR, 'l', msr, NULL);
			struct value *hi = funcinst(f, IRDMSRHI, 'l', lo, NULL);
			olv = funclval(f, o[0].expr);
			asmstoreout(f, &o[0], olv, false, lo, 8);
			olv = funclval(f, o[1].expr);
			asmstoreout(f, &o[1], olv, false, hi, 8);
			return true;
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 3 && nout == 0 &&
	    strstr(tmpl, "wrmsr") != NULL &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, "# ALT: oldinstr") == NULL &&
	    o[0].kind == ASM_REG && o[0].in && !o[0].out &&
	    o[0].fixedreg == AR_RCX &&
	    o[1].kind == ASM_REG && o[1].in && !o[1].out &&
	    o[1].fixedreg == AR_RAX &&
	    o[2].kind == ASM_REG && o[2].in && !o[2].out &&
	    o[2].fixedreg == AR_RDX) {
		bool haslv = false;
		struct lvalue mlv = {0}, llv = {0}, hlv = {0};
		struct value *msr = asmopvalue(f, &o[0], &mlv, &haslv);
		struct value *lo = asmopvalue(f, &o[1], &llv, &haslv);
		struct value *hi = asmopvalue(f, &o[2], &hlv, &haslv);
		if (msr && lo && hi) {
			funcinst(f, IWRMSRLO, 0, msr, lo);
			funcinst(f, IWRMSRHI, 0, hi, NULL);
			return true;
		}
	}

	if (nlabels == 0 && clobmask == 0 && nops == 6 && nout == 4 &&
	    asmtrim_eq(tmpl, "cpuid") &&
	    o[0].kind == ASM_REG && o[0].out && o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].out && o[1].fixedreg == AR_RBX &&
	    o[2].kind == ASM_REG && o[2].out && o[2].fixedreg == AR_RCX &&
	    o[3].kind == ASM_REG && o[3].out && o[3].fixedreg == AR_RDX &&
	    o[4].kind == ASM_REG && o[4].in && !o[4].out && o[4].tied == 0 &&
	    o[5].kind == ASM_REG && o[5].in && !o[5].out && o[5].tied == 2) {
		bool haslv = false;
		struct lvalue l0 = {0}, l1 = {0};
		struct value *ia = asmopvalue(f, &o[4], &l0, &haslv);
		struct value *ic = asmopvalue(f, &o[5], &l1, &haslv);
		if (ia && ic) {
			struct value *a = funcinst(f, ICPUID, 'l', ia, ic);
			struct value *b = funcinst(f, ICPUIDB, 'l', a, NULL);
			struct value *c = funcinst(f, ICPUIDC, 'l', b, NULL);
			struct value *d = funcinst(f, ICPUIDD, 'l', c, NULL);
			struct lvalue olv;
			olv = funclval(f, o[0].expr); asmstoreout(f, &o[0], olv, false, a, 8);
			olv = funclval(f, o[1].expr); asmstoreout(f, &o[1], olv, false, b, 8);
			olv = funclval(f, o[2].expr); asmstoreout(f, &o[2], olv, false, c, 8);
			olv = funclval(f, o[3].expr); asmstoreout(f, &o[3], olv, false, d, 8);
			return true;
		}
	}
	if (nlabels == 0 && clobmask == 0 && nops == 2 && nout == 2 &&
	    asmtrim_eq(tmpl, "rdtsc") &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].out && !o[1].in &&
	    o[1].fixedreg == AR_RDX) {
		struct value *lo = funcinst(f, IRDTSC, 'l', NULL, NULL);
		struct value *hi = funcinst(f, IRDMSRHI, 'l', lo, NULL);
		struct lvalue olv;
		olv = funclval(f, o[0].expr); asmstoreout(f, &o[0], olv, false, lo, 8);
		olv = funclval(f, o[1].expr); asmstoreout(f, &o[1], olv, false, hi, 8);
		return true;
	}
	if (nlabels == 0 && clobmask == 0 && nops == 3 && nout == 2 &&
	    asmtrim_eq(tmpl, "xgetbv") &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].fixedreg == AR_RAX &&
	    o[1].kind == ASM_REG && o[1].out && !o[1].in &&
	    o[1].fixedreg == AR_RDX &&
	    o[2].kind == ASM_REG && o[2].in && !o[2].out &&
	    o[2].fixedreg == AR_RCX) {
		bool haslv = false;
		struct lvalue ilv = {0};
		struct value *ix = asmopvalue(f, &o[2], &ilv, &haslv);
		if (ix) {
			struct value *lo = funcinst(f, IXGETBV, 'l', ix, NULL);
			struct value *hi = funcinst(f, IRDMSRHI, 'l', lo, NULL);
			struct lvalue olv;
			olv = funclval(f, o[0].expr); asmstoreout(f, &o[0], olv, false, lo, 8);
			olv = funclval(f, o[1].expr); asmstoreout(f, &o[1], olv, false, hi, 8);
			return true;
		}
	}

	if (nlabels == 0 && clobmask == 0) {
		const char *pt;
		bool rep;

		if (asmtry_special_mov(f, tmpl, o, nops))
			return true;
		pt = asm_skipws(tmpl);
		rep = false;
		if (strncmp(pt, "rep;", 4) == 0) {
			rep = true;
			pt += 4;
		}
		if (asmparse1(&pt, &in1, o, nops) && asm_restblank(pt)) {
			if (in1.nop == 1 && nops == 1 && nout == 1 &&
			    (strcmp(in1.mn, "rdfsbase") == 0 ||
			     strcmp(in1.mn, "rdgsbase") == 0) && !rep) {
				struct asmop *dst = &o[in1.op[0].idx];
				if (dst->kind == ASM_REG && dst->out && !dst->in) {
					uint64_t sel = strcmp(in1.mn, "rdfsbase") == 0
						? XU_RDFSBASE : XU_RDGSBASE;
					v = funcinst(f, IUNOP, 'l', mkintconst(sel),
					             mkintconst(0));
					lv = funclval(f, dst->expr);
					asmstoreout(f, dst, lv, false, v, 8);
					return true;
				}
			}
			if (in1.nop == 1 && nops == 1 && nout == 0 &&
			    (strcmp(in1.mn, "wrfsbase") == 0 ||
			     strcmp(in1.mn, "wrgsbase") == 0) && !rep) {
				struct asmop *src = &o[in1.op[0].idx];
				if (src->kind == ASM_REG && src->in && !src->out) {
					bool haslv = false;
					struct lvalue slv = {0};
					uint64_t sel = strcmp(in1.mn, "wrfsbase") == 0
						? XV_WRFSBASE : XV_WRGSBASE;
					v = asmopvalue(f, src, &slv, &haslv);
					if (!v)
						return false;
					funcinst(f, IVOP1, 0, mkintconst(sel), v);
					return true;
				}
			}
			if (!rep && in1.nop == 2 &&
			    (strcmp(in1.mn, "inb") == 0 ||
			     strcmp(in1.mn, "inw") == 0 ||
			     strcmp(in1.mn, "inl") == 0) &&
			    nout == 1 && nops >= 2) {
				struct asmop *port = &o[in1.op[0].idx];
				struct asmop *dst = &o[in1.op[1].idx];
				if (port->kind == ASM_REG && port->in && !port->out &&
				    dst->kind == ASM_REG && dst->out && !dst->in) {
					bool haslv = false;
					struct lvalue plv = {0};
					int op = in1.width == 1 ? IPORTINB :
					         in1.width == 2 ? IPORTINW :
					         in1.width == 4 ? IPORTINL : 0;
					if (!op)
						goto not_unop;
					v = asmopvalue(f, port, &plv, &haslv);
					if (!v)
						return false;
					v = funcinst(f, op, 'l', v, NULL);
					lv = funclval(f, dst->expr);
					asmstoreout(f, dst, lv, false, v, 8);
					return true;
				}
			}
			if (!rep && in1.nop == 2 && nout == 0 && nops == 2 &&
			    (strcmp(in1.mn, "outb") == 0 ||
			     strcmp(in1.mn, "outw") == 0 ||
			     strcmp(in1.mn, "outl") == 0)) {
				struct asmop *valop = &o[in1.op[0].idx];
				struct asmop *portop = &o[in1.op[1].idx];
				if (valop->kind == ASM_REG && valop->in && !valop->out &&
				    portop->kind == ASM_REG && portop->in && !portop->out) {
					bool haslv = false;
					struct lvalue vlv = {0}, plv = {0};
					struct value *vv, *pv;
					int op = in1.width == 1 ? IPORTOUTB :
					         in1.width == 2 ? IPORTOUTW :
					         in1.width == 4 ? IPORTOUTL : 0;
					if (!op)
						goto not_unop;
					vv = asmopvalue(f, valop, &vlv, &haslv);
					pv = asmopvalue(f, portop, &plv, &haslv);
					if (!vv || !pv)
						return false;
					funcinst(f, op, 0, vv, pv);
					return true;
				}
			}
			if (in1.nop == 2 && nops == 3 && nout == 1 &&
			    (strncmp(in1.mn, "bsr", 3) == 0 ||
			     strncmp(in1.mn, "bsf", 3) == 0)) {
				struct asmop *src = &o[in1.op[0].idx];
				struct asmop *dst = &o[in1.op[1].idx];
				int initi = -1;
				for (size_t k = 0; k < nops; k++)
					if ((int)k != in1.op[0].idx &&
					    (int)k != in1.op[1].idx)
						initi = (int)k;
				if (initi >= 0 && src->kind == ASM_REG && src->in &&
				    !src->out && dst->kind == ASM_REG && dst->out &&
				    o[initi].kind == ASM_REG && o[initi].in &&
				    !o[initi].out && o[initi].tied == in1.op[1].idx) {
					int is64;
					int op;
					bool haslv = false;
					struct lvalue slv = {0}, ilv = {0};
					struct value *sv, *iv;
					if (strcmp(in1.mn, "bsrl") != 0 &&
					    strcmp(in1.mn, "bsrq") != 0 &&
					    strcmp(in1.mn, "bsfl") != 0 &&
					    strcmp(in1.mn, "bsfq") != 0 &&
					    strcmp(in1.mn, "bsr") != 0 &&
					    strcmp(in1.mn, "bsf") != 0)
						goto not_unop;
					is64 = in1.width == 8 ? 1 :
					       in1.width == 4 ? 0 :
					       (dst->expr->type->size == 8 ||
					        src->expr->type->size == 8);
					if (strncmp(in1.mn, "bsr", 3) == 0)
						op = is64 ? IBSRINITL : IBSRINITW;
					else
						op = is64 ? IBSFINITL : IBSFINITW;
					sv = asmopvalue(f, src, &slv, &haslv);
					iv = asmopvalue(f, &o[initi], &ilv, &haslv);
					if (!sv || !iv)
						return false;
					v = funcinst(f, op, 'l', sv, iv);
					lv = funclval(f, dst->expr);
					asmstoreout(f, dst, lv, false, v, 8);
					return true;
				}
			}
			if (in1.nop == 2 && nops == 2 && nout == 1 &&
			    (strncmp(in1.mn, "bsr", 3) == 0 ||
			     strncmp(in1.mn, "bsf", 3) == 0 ||
			     strncmp(in1.mn, "popcnt", 6) == 0)) {
				struct asmop *src = &o[in1.op[0].idx];
				struct asmop *dst = &o[in1.op[1].idx];
				int w, is64;
				uint64_t sel = 0;

				if (src->kind == ASM_REG && src->in && !src->out &&
				    dst->kind == ASM_REG && dst->out) {
					if (in1.width == 8) is64 = 1;
					else if (in1.width == 4) is64 = 0;
					else if (in1.width == 0)
						is64 = dst->expr->type->size == 8 ||
						       src->expr->type->size == 8;
					else
						goto not_unop;
					w = is64 ? 8 : 4;
					if (strncmp(in1.mn, "bsr", 3) == 0 && !rep) {
						if (strcmp(in1.mn + 3, "") != 0 &&
						    strcmp(in1.mn + 3, "l") != 0 &&
						    strcmp(in1.mn + 3, "q") != 0)
							goto not_unop;
						sel = is64 ? XU_BSR64 : XU_BSR32;
					} else if (strncmp(in1.mn, "bsf", 3) == 0) {
						if (strcmp(in1.mn + 3, "") != 0 &&
						    strcmp(in1.mn + 3, "l") != 0 &&
						    strcmp(in1.mn + 3, "q") != 0)
							goto not_unop;
						sel = rep ? (is64 ? XU_TZCNT64 : XU_TZCNT32)
						          : (is64 ? XU_BSF64 : XU_BSF32);
					} else if (strncmp(in1.mn, "popcnt", 6) == 0 && !rep) {
						if (strcmp(in1.mn + 6, "") != 0 &&
						    strcmp(in1.mn + 6, "l") != 0 &&
						    strcmp(in1.mn + 6, "q") != 0)
							goto not_unop;
						sel = is64 ? XU_POPCNT64 : XU_POPCNT32;
					} else
						goto not_unop;
					(void)w;
					{
						bool haslv = false;
						struct lvalue slv = {0};
						if (dst->in && !rep &&
						    (strncmp(in1.mn, "bsr", 3) == 0 ||
						     strncmp(in1.mn, "bsf", 3) == 0)) {
							bool hasdlv = true;
							struct lvalue dlv = funclval(f, dst->expr);
							struct value *sv = asmopvalue(f, src, &slv, &haslv);
							struct value *iv = asmopvalue(f, dst, &dlv, &hasdlv);
							int iop;
							if (!sv || !iv)
								return false;
							if (strncmp(in1.mn, "bsr", 3) == 0)
								iop = is64 ? IBSRINITL : IBSRINITW;
							else
								iop = is64 ? IBSFINITL : IBSFINITW;
							v = funcinst(f, iop, 'l', sv, iv);
							asmstoreout(f, dst, dlv, true, v, 8);
							return true;
						}
						v = asmopvalue(f, src, &slv, &haslv);
						if (!v)
							return false;
						v = funcinst(f, IUNOP, 'l',
						             mkintconst(sel), v);
						lv = funclval(f, dst->expr);
						asmstoreout(f, dst, lv, false, v, 8);
						return true;
					}
				}
			}
		}
	}
not_unop:

	/* native_save_fl(): pushf; pop %0 */
	if (nops == 1 && nout == 1 && nlabels == 0 && clobmask == 0 &&
	    strstr(tmpl, "__raw_save_flags") != NULL &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in) {
		struct lvalue olv = funclval(f, o[0].expr);
		struct value *v = funcinst(f, IFLAGSREAD, 'l', NULL, NULL);
		asmstoreout(f, &o[0], olv, true, v, o[0].expr->type->size);
		return true;
	}

	/* runtime_const_ptr(sym): replace the boot-patched immediate with a
	 * normal load of the (now immutable) symbol value.  Kernel init's
	 * runtime_const_fixup loop simply sees an empty metadata section. */
	if (nops == 3 && nout == 1 && nlabels == 0 && clobmask == 0 &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[0].expr->type->size == 8 &&
	    strstr(tmpl, "runtime_ptr_") != NULL) {
		char sym[256];
		if (asmsectionsym(tmpl, "runtime_ptr_", sym, sizeof sym)) {
			struct value *g = asmglobalval(sym);
			struct value *val = asmloadval(f, g, 8, 0);
			struct lvalue olv = funclval(f, o[0].expr);
			asmstoreout(f, &o[0], olv, true, val, 8);
			return true;
		}
	}

	/* runtime_const_shift_right_32(val, sym): shift low 32 bits right by
	 * the (boot-initialized, immutable) symbol value. */
	if (nops == 1 && nout == 1 && nlabels == 0 && clobmask == 0 &&
	    o[0].kind == ASM_REG && o[0].out && o[0].in &&
	    strstr(tmpl, "runtime_shift_") != NULL) {
		char sym[256];
		if (asmsectionsym(tmpl, "runtime_shift_", sym, sizeof sym)) {
			struct lvalue lv0 = funclval(f, o[0].expr);
			struct value *v = funcinst(f, ILOADW, 'w', lv0.addr, NULL);
			struct value *g = asmglobalval(sym);
			struct value *sh = asmloadval(f, g, 4, 0);
			struct value *r;
			sh = funcinst(f, IAND, 'l', sh, mkintconst(31));
			r = funcinst(f, ISHR, 'w', v, sh);
			asmstoreout(f, &o[0], lv0, true, r, 0);
			return true;
		}
	}

	/* amd_clear_divider(): ALTERNATIVE("", "div %2", X86_BUG_DIV0) with
	 * constant inputs a=0, d=0, r=1.  Lower to inline register setup +
	 * a patchable 2-byte nop alternative instead of an out-of-line thunk. */
	if (nops == 3 && nout == 0 && nlabels == 0 && clobmask == 0 &&
	    strstr(tmpl, "div %2") != NULL &&
	    strstr(tmpl, "ALT: oldinstr") != NULL &&
	    o[0].kind == ASM_REG && o[1].kind == ASM_REG &&
	    o[2].kind == ASM_REG &&
	    o[0].fixedreg == AR_RAX && o[1].fixedreg == AR_RDX) {
		struct asmimm a0, a1, a2;
		if (asmimm_resolve(o[0].expr, &a0) && !a0.sym && a0.off == 0 &&
		    asmimm_resolve(o[1].expr, &a1) && !a1.sym && a1.off == 0 &&
		    asmimm_resolve(o[2].expr, &a2) && !a2.sym && a2.off == 1) {
			funcinst(f, IALTDIV, 0, NULL, NULL);
			return true;
		}
	}

	/* load_unaligned_zeropad(): 8-byte load with EX_TYPE_ZEROPAD fixup */
	if (nops == 2 && nout == 1 && nlabels == 0 && clobmask == 0 &&
	    tmpl[0] == '1' && tmpl[1] == ':' &&
	    strstr(tmpl, "__ex_table") != NULL &&
	    strstr(tmpl, ".long 20") != NULL &&
	    o[0].kind == ASM_REG && o[0].out && !o[0].in &&
	    o[1].kind == ASM_MEM && o[1].in && !o[1].out) {
		struct value *addr = asmopaddr(f, &o[1]);
		struct value *val = funcinst(f, IZEROLOAD, 'l', addr, NULL);
		struct lvalue olv = funclval(f, o[0].expr);
		asmstoreout(f, &o[0], olv, true, val, 8);
		return true;
	}

	p = tmpl;
	if (!asmparse1(&p, &in1, o, nops) || in1.nop == 0)
		return false;

	/* array_index_mask_nospec: cmp %1,%2; sbb %0,%0 */
	if (strcmp(in1.mn, "cmp") == 0 && in1.nop == 2 && *p) {
		const char *q = p;
		struct asm_lins in3;
		if (asmparse1(&q, &in3, o, nops) && !*q && in3.nop == 2 &&
		    strcmp(in3.mn, "sbb") == 0 &&
		    in3.op[0].idx == in3.op[1].idx) {
			struct asmop *szop = &o[in1.op[0].idx];
			struct asmop *ixop = &o[in1.op[1].idx];
			struct asmop *outp = &o[in3.op[0].idx];
			bool haslv = false;
			struct value *sv = asmopvalue(f, szop, &lv, &haslv);
			struct value *iv = asmopvalue(f, ixop, &lv, &haslv);
			struct value *cmp, *ext, *mask;
			if (!sv || !iv || !outp->out)
				return false;
			(void)cmp;
			(void)ext;
			mask = funcinst(f, INOSPEC, 'l', iv, sv);
			asmstoreout(f, outp, lv, false, mask, 8);
			return true;
		}
		return false;
	}

	/* mov loads/stores (including symbol-relative `%a[..]` loads) */
	if (strlen(in1.mn) == 4 && strncmp(in1.mn, "mov", 3) == 0 &&
	    in1.nop == 2) {
		struct asmop *src = &o[in1.op[0].idx];
		struct asmop *dst = &o[in1.op[1].idx];
		if (dst->kind == ASM_REG && dst->out && !dst->in &&
		    src->kind == ASM_MEM) {
			struct value *addr = asmopaddr(f, src);
			struct value *val = asmloadval(f, addr, in1.width, vload);
			struct lvalue olv = funclval(f, dst->expr);
			asmstoreout(f, dst, olv, true, val, in1.width);
			return true;
		}
		if (dst->kind == ASM_MEM &&
		    (src->kind == ASM_REG ||
		     (src->kind == ASM_IMM && !src->imm.sym))) {
			bool haslv = false;
			av = asmopvalue(f, src, &lv, &haslv);
			if (!av)
				return false;
			v = asmopaddr(f, dst);
			asmstoreval(f, v, in1.width, av);
			return true;
		}
		if (dst->kind == ASM_REG && dst->out && !dst->in &&
		    src->kind == ASM_IMM && src->imm.sym &&
		    in1.op[0].mod == 'a') {
			struct value *g = asmglobalval(src->imm.sym);
			struct value *addr = asmaddoff(f, g, src->imm.off);
			struct value *val = asmloadval(f, addr, in1.width, vload);
			struct lvalue olv = funclval(f, dst->expr);
			asmstoreout(f, dst, olv, true, val, in1.width);
			return true;
		}
		/* mov memory -> memory? not handled */
		return false;
	}

	/* xadd / xchg: resultful read-modify-write */
	if (strlen(in1.mn) == 5 &&
	    (strncmp(in1.mn, "xadd", 4) == 0 ||
	     strncmp(in1.mn, "xchg", 4) == 0) && in1.nop == 2) {
		struct asmop *src = &o[in1.op[0].idx];
		struct asmop *dst = &o[in1.op[1].idx];
		int op;
		if (src->kind != ASM_REG || dst->kind != ASM_MEM)
			return false;
		{
			bool haslv = false;
			lv = (struct lvalue){0};
			v = asmopvalue(f, src, &lv, &haslv);
			if (!v || !haslv)
				return false;
		}
		av = asmopaddr(f, dst);
		if (in1.mn[0] == 'x' && in1.mn[1] == 'a')
			op = in1.width == 1 ? IXADDB : in1.width == 2 ? IXADDW :
			     in1.width == 4 ? IXADDL : IXADDQ;
		else
			op = in1.width == 1 ? IXCHGB : in1.width == 2 ? IXCHGW :
			     in1.width == 4 ? IXCHGL : IXCHGQ;
		res = funcinst(f, op, 'l', v, av);
		asmstoreout(f, src, lv, true, res, in1.width);
		return true;
	}

	/* arithmetic RMW: add/sub/and/or/xor [val,] mem */
	{
		static const int wv[4][5] = {
			{IADDMB, ISUBMB, IANDMB, IORMB, IXORMB},
			{IADDMW, ISUBMW, IANDMW, IORMW, IXORMW},
			{IADDML, ISUBML, IANDML, IORML, IXORML},
			{IADDMQ, ISUBMQ, IANDMQ, IORMQ, IXORMQ},
		};
		int wi = in1.width == 1 ? 0 : in1.width == 2 ? 1 :
		         in1.width == 4 ? 2 : in1.width == 8 ? 3 : -1;
		if (wi >= 0 && in1.nop == 1 &&
		    strlen(in1.mn) == 4 &&
		    (strncmp(in1.mn, "inc", 3) == 0 ||
		     strncmp(in1.mn, "dec", 3) == 0)) {
			struct asmop *dst = &o[in1.op[0].idx];
			int kind = in1.mn[0] == 'i' ? 0 : 1;
			if (dst->kind != ASM_MEM)
				return false;
			av = asmopaddr(f, dst);
			funcinst(f, wv[wi][kind], 0, mkintconst(1), av);
			return true;
		}
		if (wi >= 0 && in1.nop == 2) {
			struct asmop *src = &o[in1.op[0].idx];
			struct asmop *dst = &o[in1.op[1].idx];
			int kind = -1, l = (int)strlen(in1.mn) - 1;
			if (l == 3 && strncmp(in1.mn, "add", 3) == 0) kind = 0;
			else if (l == 3 && strncmp(in1.mn, "sub", 3) == 0) kind = 1;
			else if (l == 3 && strncmp(in1.mn, "and", 3) == 0) kind = 2;
			else if (l == 2 && strncmp(in1.mn, "or", 2) == 0) kind = 3;
			else if (l == 3 && strncmp(in1.mn, "xor", 3) == 0) kind = 4;
			if (kind >= 0) {
				if (dst->kind != ASM_MEM ||
				    (src->kind != ASM_REG && src->kind != ASM_IMM))
					return false;
				{
					bool haslv = false;
					v = asmopvalue(f, src, &lv, &haslv);
					if (!v)
						return false;
				}
				av = asmopaddr(f, dst);
				funcinst(f, wv[wi][kind], 0, v, av);
				return true;
			}
		}
	}

	/* bit test/set/clear/change */
	if (in1.nop == 2 &&
	    (strcmp(in1.mn, "btsq") == 0 || strcmp(in1.mn, "btrq") == 0 ||
	     strcmp(in1.mn, "btcq") == 0 || strcmp(in1.mn, "btq") == 0)) {
		struct asmop *bit = &o[in1.op[0].idx];
		struct asmop *mem = &o[in1.op[1].idx];
		bool haslv = false;
		if (mem->kind != ASM_MEM)
			return false;
		v = asmopvalue(f, bit, &lv, &haslv);
		if (!v)
			return false;
		av = asmopaddr(f, mem);
		if (*p) {
			struct asm_lins in3;
			const char *q = p;
			if (!asmparse1(&q, &in3, o, nops) || in3.nop != 1 ||
			    (strcmp(in3.mn, "setc") != 0 &&
			     strcmp(in3.mn, "setb") != 0) || *q)
				return false;
			{
				struct asmop *outp = &o[in3.op[0].idx];
				int op = strcmp(in1.mn, "btsq") == 0 ? IBTSQ :
				         strcmp(in1.mn, "btrq") == 0 ? IBTRQ :
				         strcmp(in1.mn, "btcq") == 0 ? IBTCQ : IBTQ;
				res = funcinst(f, op, 'l', v, av);
				asmstoreout(f, outp, lv, false, res, 1);
				return true;
			}
		}
		{
			int op = strcmp(in1.mn, "btsq") == 0 ? IBTSMQ :
			         strcmp(in1.mn, "btrq") == 0 ? IBTRMQ :
			         strcmp(in1.mn, "btcq") == 0 ? IBTCMQ : 0;
			if (!op)
				return false;
			funcinst(f, op, 0, v, av);
			return true;
		}
	}

	/* cmpxchg forms */
	if (strlen(in1.mn) == 8 && strncmp(in1.mn, "cmpxchg", 7) == 0 &&
	    in1.nop == 2) {
		struct asmop *opnew = &o[in1.op[0].idx];
		struct asmop *opmem = &o[in1.op[1].idx];
		int oldout = -1, oldin = -1, cc = -1;
		bool haslv = false;
		struct value *oldv, *newv;
		struct lvalue oldlv = {0};

		if (opnew->kind != ASM_REG || opmem->kind != ASM_MEM)
			return false;
		for (size_t k = 0; k < nout; k++) {
			if (o[k].out && o[k].kind == ASM_REG &&
			    o[k].fixedreg == AR_RAX) {
				oldout = (int)k;
				break;
			}
		}
		if (oldout < 0)
			return false;
		if (o[oldout].in)
			oldin = oldout;
		else {
			for (size_t k = nout; k < nops; k++) {
				if (o[k].kind == ASM_REG && o[k].tied == oldout) {
					oldin = (int)k;
					break;
				}
			}
		}
		if (oldin < 0)
			oldin = oldout;
		oldv = asmopvalue(f, &o[oldin], &oldlv, &haslv);
		if (!oldv)
			return false;
		if (o[oldout].in && !haslv)
			return false;
		if (!o[oldout].in)
			oldlv = funclval(f, o[oldout].expr);
		newv = asmopvalue(f, opnew, &lv, &haslv);
		if (!newv)
			return false;
		av = asmopaddr(f, opmem);

		/* optional setcc output line */
		if (*p) {
			struct asm_lins in3;
			const char *q = p;
			if (!asmparse1(&q, &in3, o, nops) || in3.nop != 1 ||
			    (strcmp(in3.mn, "setz") != 0 &&
			     strcmp(in3.mn, "sete") != 0))
				return false;
			if (*q)
				return false;
			cc = in3.op[0].idx;
		}
		funcinst(f, ISETRAX, 0, oldv, NULL);
		{
			int op = in1.width == 1 ? ICMPXCHGB :
			         in1.width == 2 ? ICMPXCHGW :
			         in1.width == 4 ? ICMPXCHGL : ICMPXCHGQ;
			res = funcinst(f, op, 'l', newv, av);
		}
		if (cc >= 0) {
			struct value *resm = res, *oldm = oldv, *succ;
			int cclass;
			if (in1.width > 0 && in1.width < 8) {
				unsigned long long mask = in1.width == 1 ? 0xffULL :
				                          in1.width == 2 ? 0xffffULL :
				                                           0xffffffffULL;
				resm = funcinst(f, IAND, 'l', res, mkintconst(mask));
				oldm = funcinst(f, IAND, 'l', oldv, mkintconst(mask));
			}
			if (in1.width == 4) {
				/* compare low 32 bits directly (QBE allows l temps in
				 * w-class ops); avoids masking both operands */
				resm = res;
				oldm = oldv;
				cclass = ICEQW;
			} else
				cclass = ICEQL;
			succ = funcinst(f, cclass, 'w', resm, oldm);
			asmstoreout(f, &o[cc], lv, false, succ, 1);
		}
		asmstoreout(f, &o[oldout], oldlv, true, res, in1.width);
		return true;
	}

	return false;
}

static bool
asmsectionsym(const char *tmpl, const char *prefix, char *out, size_t outsz)
{
	const char *p = strstr(tmpl, prefix);
	size_t n = 0;

	if (!p)
		return false;
	p += strlen(prefix);
	while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
	       (*p >= '0' && *p <= '9') || *p == '_' || *p == '.' || *p == '$') {
		if (n + 1 < outsz)
			out[n++] = *p;
		p++;
	}
	out[n] = 0;
	return n > 0;
}

static bool
asmblank(const char *s)
{
	for (; *s; s++)
		if (*s != ' ' && *s != '\t' && *s != '\n' && *s != '\r' && *s != '\f' && *s != '\v')
			return false;
	return true;
}

static bool
asmflagccok(const char *s)
{
	static const char *const names[] = {
		"o", "no", "b", "c", "nae", "ae", "nb", "nc",
		"e", "z", "ne", "nz", "be", "na", "a", "nbe",
		"s", "ns", "p", "pe", "np", "po",
		"l", "nge", "ge", "nl", "le", "ng", "g", "nle",
	};
	size_t i;

	for (i = 0; i < sizeof names / sizeof names[0]; i++)
		if (strcmp(s, names[i]) == 0)
			return true;
	return false;
}

void
funcasm(struct func *f, const char *tmpl, struct asmoperand *inops, size_t nops,
        size_t nout, char **clobs, size_t nclobs, struct asmlabel *labels,
        size_t nlabels, bool extended, bool isvolatile, struct location asmkwloc)
{
	struct asmop *o;
	struct lvalue *lv;
	struct asbuf tb = {0};
	unsigned clobmask = 0, used = 0, savemask;
	bool clobmem = false;
	unsigned uniq, lblslot = 0;
	int basereg = -1, pad, npush;
	bool hasblock, basic;
	char sym[64], lblpfx[64], after[64];
	struct value *blk = NULL;
	bool wide = cproc_target_ptrsize != 4;
	int slotw = wide ? 8 : 4;
	int slotcls = wide ? 'l' : 'w';
	enum instkind slotstore = wide ? ISTOREL : ISTOREW;
	enum instkind slotload = wide ? ILOADL : ILOADW;

	asmloc = asmkwloc;
	if (isvolatile || clobmem) {
		struct func *rf = f->root ? f->root : f;

		rf->hasvolatileasm = true;
	}
	uniq = ++asmseq;
	snprintf(sym, sizeof sym, "__cproc_asm_%u", uniq);
	snprintf(lblpfx, sizeof lblpfx, ".Lcproc_asm_%u_lbl", uniq);
	snprintf(after, sizeof after, ".Lcproc_asm_%u_after", uniq);
	asmerractive = true;
	asmskip = false;
	if (setjmp(asmerrjmp)) {
		struct value *callee;
		struct asbuf eb = {0};

		asmerractive = false;
		if (asmskip) {
			asmskip = false;
			return;
		}
		callee = xmalloc(sizeof *callee);
		memset(callee, 0, sizeof *callee);
		callee->kind = VALUE_GLOBAL;
		callee->u.name = xmalloc(strlen(sym) + 1);
		strcpy(callee->u.name, sym);
		funcinst(f, ICALL, 0, callee, NULL);
		/* Emitted only if QBE keeps the call: dead branches (e.g.
		 * constant-size switch cases in always_inline helpers) are
		 * optimized away before assembly and never reach .error. */
		sbputs(&eb, ".pushsection .text,\"ax\",@progbits\n\t.error \"cproc ");
		for (const char *q = asmloc.file ? asmloc.file : "<input>"; *q; q++) {
			if (*q == '"' || *q == '\\')
				sbputn(&eb, "\\", 1);
			sbputn(&eb, q, 1);
		}
		sbprintf(&eb, ":%zu: error: ", asmloc.line);
		for (const char *q = asmerrbuf; *q; q++) {
			if (*q == '"' || *q == '\\')
				sbputn(&eb, "\\", 1);
			sbputn(&eb, q, 1);
		}
		sbputs(&eb, "\"\n\t.popsection\n");
		addasmthunk(sym, &eb, NULL);
		return;
	}

	o = xmalloc((nops ? nops : 1) * sizeof *o);
	memset(o, 0, (nops ? nops : 1) * sizeof *o);
	lv = xmalloc((nops ? nops : 1) * sizeof *lv);
	memset(lv, 0, (nops ? nops : 1) * sizeof *lv);

	basic = nops == 0 && !extended;

	/* clobbers */
	for (size_t c = 0; c < nclobs; c++) {
		const char *cl = clobs[c];
		size_t len = strlen(cl);
		int r;

		if (strcmp(cl, "memory") == 0 || strcmp(cl, "cc") == 0 ||
		    strcmp(cl, "flags") == 0 || strcmp(cl, "dirflag") == 0 ||
		    strcmp(cl, "fpsr") == 0 || strcmp(cl, "fpcr") == 0) {
			if (strcmp(cl, "memory") == 0)
				clobmem = true;
			continue;
		}
		if (strncmp(cl, "xmm", 3) == 0 || strncmp(cl, "ymm", 3) == 0 ||
		    strncmp(cl, "zmm", 3) == 0 || strncmp(cl, "mm", 2) == 0 ||
		    strncmp(cl, "tmm", 3) == 0 ||
		    (len >= 2 && cl[0] == 's' && cl[1] == 't') ||
		    (len >= 1 && cl[0] == 'k'))
			continue;
		r = asmregfromname(cl, len);
		if (r < 0)
			asmerr( "unsupported asm clobber '%s'", cl);
		clobmask |= 1u << r;
	}

	/* An empty template with no register operands/clobbers emits no
	 * instructions; lower it to a native no-code memory barrier instead
	 * of an out-of-line call (this is what barrier()/preempt_disable()
	 * and similar kernel macros expand to). */
	if (nops == 0 && nlabels == 0 && clobmask == 0 && asmblank(tmpl)) {
		funcinst(f, IBARRIER, 0, NULL, NULL);
		asmerractive = false;
		return;
	}

	/* classify operands */
	for (size_t i = 0; i < nops; i++) {
		const char *c = inops[i].constraint;
		int hasreg = 0, hasmem = 0, hasimm = 0, out = 0, in = 0;

		o[i].cons = inops[i].constraint;
		o[i].name = inops[i].name;
		o[i].expr = inops[i].expr;
		o[i].tied = -1;
		o[i].fixedreg = -1;
		o[i].reg = -1;
		/* GCC flag output constraint: "=@cc<cond>" (e.g. =@ccz,
		 * =@ccc, =@ccnz).  The operand receives a boolean from setcc
		 * on the flags left by the asm template. */
		if (strncmp(c, "=@cc", 4) == 0 && c[4] != 0) {
			if (i >= nout)
				asmerr( "asm output constraint in input section");
			if (!asmflagccok(c + 4))
				asmerr( "unknown asm flag output '=@cc%s'", c + 4);
			o[i].kind = ASM_FLAG;
			o[i].flagcc = xalloc(strlen(c + 4) + 1);
			strcpy((char *)o[i].flagcc, c + 4);
			o[i].out = 1;
			o[i].in = 0;
			continue;
		}
		if (o[i].cons[0] == '[') {
			const char *ns = o[i].cons + 1;
			size_t nl = strlen(ns);
			int ti = -1;

			if (nl < 2 || ns[nl - 1] != ']')
				asmerr("invalid asm matching constraint '%s'", o[i].cons);
			for (size_t k = 0; k < nops; k++) {
				if (inops[k].name &&
				    strlen(inops[k].name) == nl - 1 &&
				    strncmp(inops[k].name, ns, nl - 1) == 0) {
					ti = (int)k;
					break;
				}
			}
			if (ti < 0)
				asmerr("asm matching constraint refers to unknown operand '%s'", o[i].cons);
			o[i].tied = ti;
			hasreg = 1;
			c = o[i].cons + strlen(o[i].cons); /* skip char loop */
		}
		for (; *c; c++) {
			switch (*c) {
			case '=': out = 1; break;
			case '+': out = in = 1; break;
			case '&': o[i].early = 1; break;
			case '%': case ' ': case '\t': break;
			case 'm': case 'o': case 'V': case '<': case '>':
				hasmem = 1; break;
			case 'i': case 'n': case 'I': case 'J': case 'K':
			case 'L': case 'M': case 'N': case 'O': case 'e':
			case 'Z': case 'C':
				hasimm = 1; break;
			case 'r': case 'q': case 'Q': case 'R': case 'l':
			case 'g': case 'X': case 'p':
				hasreg = 1; break;
			case 'a': hasreg = 1; o[i].fixedreg = AR_RAX; break;
			case 'b': hasreg = 1; o[i].fixedreg = AR_RBX; break;
			case 'c': hasreg = 1; o[i].fixedreg = AR_RCX; break;
			case 'd': hasreg = 1; o[i].fixedreg = AR_RDX; break;
			case 'S': hasreg = 1; o[i].fixedreg = AR_RSI; break;
			case 'D': hasreg = 1; o[i].fixedreg = AR_RDI; break;
			case '0': case '1': case '2': case '3': case '4':
			case '5': case '6': case '7': case '8': case '9':
				o[i].tied = *c - '0';
				hasreg = 1;
				break;
			default:
				asmerr( "unsupported asm constraint '%s'", o[i].cons);
			}
		}
		if (i < nout && !out)
			asmerr( "asm output operand requires '=' or '+' constraint");
		if (i >= nout) {
			if (out)
				asmerr( "asm output constraint in input section");
			in = 1;
		}
		o[i].out = out;
		o[i].in = in;
		if (o[i].tied >= 0)
			o[i].kind = ASM_REG;
		else if (hasreg)
			o[i].kind = ASM_REG;
		else if (hasmem)
			o[i].kind = ASM_MEM;
		else if (hasimm)
			o[i].kind = ASM_IMM;
		else
			asmerr( "asm operand has empty constraint");

		if (o[i].kind == ASM_REG) {
			int rv = asmregvar(inops[i].expr);

			if (rv == -2) {
				o[i].kind = ASM_SP;
				o[i].reg = AR_RSP;
			} else if (rv >= 0) {
				if (o[i].fixedreg >= 0 && o[i].fixedreg != rv)
					asmerr( "asm register variable conflicts with constraint");
				o[i].fixedreg = rv;
			}
		}

		if (o[i].kind == ASM_IMM) {
			if (!asmimm_resolve(inops[i].expr, &o[i].imm)) {
				unsigned long long pm = 0;

				if (!inlcur && curfunc && curfunc->decl &&
				    curfunc->decl->u.func.inlinefn)
					pm = expr_parammask(inops[i].expr, curfunc);
				if (pm) {
					for (size_t k = 0; k < nout; k++)
						markasmdest(inops[k].expr);
					funcneedinline(curfunc->decl, asmloc);
					curfunc->decl->u.func.needmask |= pm;
					asmskip = true;
					longjmp(asmerrjmp, 1);
				}
				asmerr( "asm immediate operand is not a constant expression");
			}
		} else if (o[i].kind == ASM_REG) {
			struct type *t = inops[i].expr->type;

			if (t->kind == TYPEINT128)
				asmerr( "asm register operand cannot have __int128 type");
			if (!((t->prop & PROPINT) || t->kind == TYPEPOINTER))
				asmerr( "asm register operand must have integer or pointer type");
		}
	}

	for (size_t i = 0; i < nops; i++)
		if (o[i].out)
			markasmdest(o[i].expr);
	if (asmlower(f, tmpl, o, nops, nout, labels, nlabels, clobmask,
	             extended, isvolatile, clobmem)) {
		asmerractive = false;
		return;
	}
	if (!asmthunk_safe(tmpl, extended, clobmask, o, nops)) {
		asmerr("unsafe inline asm template: hardcoded register, stack "
		       "operation, or branch/return cannot be preserved by the "
		       "out-of-line asm thunk");
		return;
	}
	/* assign registers: fixed constraints/register variables first so
	 * generic operands (e.g. "=qm") do not steal e.g. rax from "+a". */
	for (int pass = 0; pass < 2; pass++) {
		for (size_t i = 0; i < nops; i++) {
			int r;

			if (o[i].kind == ASM_IMM || o[i].kind == ASM_SP ||
			    o[i].kind == ASM_FLAG)
				continue;
			if (o[i].kind == ASM_REG && o[i].tied >= 0)
				continue; /* handled after targets are assigned */
			if (o[i].kind == ASM_REG && o[i].fixedreg >= 0) {
				if (pass != 0)
					continue;
			} else {
				if (pass != 1)
					continue;
			}
			if (pass == 0) {
				r = o[i].fixedreg;
				if (clobmask & (1u << r))
					asmerr("asm operand conflicts with clobber");
				/* Explicit fixed registers / register variables
				 * may be shared between operands, e.g.
				 * "=D"(page) with "D"(page), or "+r"(tos) with
				 * "r"(tos) for a register variable. */
				used |= 1u << r;
				o[i].reg = r;
				continue;
			}
			r = asmpickreg(used | clobmask);
			if (r < 0)
				asmerr( "too many registers in asm operands");
			if ((used | clobmask) & (1u << r))
				asmerr( "asm operand conflicts with fixed register or clobber");
			used |= 1u << r;
			o[i].reg = r;
		}
	}
	/* tied operands reuse their target's register */
	for (size_t i = 0; i < nops; i++) {
		if (o[i].kind != ASM_REG || o[i].tied < 0)
			continue;
		if ((size_t)o[i].tied >= i || o[o[i].tied].reg < 0)
			asmerr( "asm matching constraint must refer to an earlier register operand");
		o[i].reg = o[o[i].tied].reg;
	}

	hasblock = nlabels > 0;
	for (size_t i = 0; i < nops; i++)
		if (o[i].kind != ASM_IMM && o[i].kind != ASM_SP)
			hasblock = true;
	if (!hasblock) {
		/* flag outputs alone also need the thunk block */
		for (size_t i = 0; i < nops; i++)
			if (o[i].kind == ASM_FLAG)
				hasblock = true;
	}
	if (nlabels)
		lblslot = slotw * nops;

	if (hasblock) {
		static const int pref64[] = {
			AR_RBX, AR_R12, AR_R13, AR_R14, AR_R15,
			AR_R11, AR_R10, AR_R9, AR_R8,
			AR_RSI, AR_RDI, AR_RDX, AR_RCX, AR_RAX,
		};
		static const int pref32[] = {
			AR_RBX, AR_RSI, AR_RDI, AR_RDX, AR_RCX, AR_RAX,
		};
		const int *pref = wide ? pref64 : pref32;
		size_t npref = wide ? countof(pref64) : countof(pref32);

		for (size_t i = 0; i < npref; i++)
			if (!((used | clobmask) & (1u << pref[i]))) {
				basereg = pref[i];
				break;
			}
		if (basereg < 0)
			asmerr( "no free register for asm thunk base");
		used |= 1u << basereg;
	}

	savemask = clobmask | used;
	if (basic)
		savemask |= wide ? ASM_CALLEE_SAVED_AMD64 : ASM_CALLEE_SAVED_I386;
	savemask &= wide ? ASM_CALLEE_SAVED_AMD64 : ASM_CALLEE_SAVED_I386;
	npush = 0;
	for (int r = 0; r < AR_NREG; r++)
		if (savemask & (1u << r))
			npush++;
	pad = wide ? ((npush % 2 == 0) ? 8 : 0) : 0;

	/* build the thunk */
	sbputs(&tb, ".pushsection .text,\"ax\",@progbits\n");
	sbprintf(&tb, "\t.type %s, @function\n%s:\n", sym, sym);
	for (int r = 0; r < AR_NREG; r++)
		if (savemask & (1u << r))
			sbprintf(&tb, wide ? "\tpushq %%%s\n" : "\tpushl %%%s\n",
			         asmregfull(r));
	if (pad)
		sbputs(&tb, "\tsubq $8, %rsp\n");
	if (hasblock) {
		if (wide)
			sbprintf(&tb, "\tmovq %%rdi, %%%s\n",
			         asmregfull(basereg));
		else if (getenv("QBE_REGPARM3") && atoi(getenv("QBE_REGPARM3")))
			/* i386 realmode is compiled with -mregparm=3: the
			 * single block argument arrives in %eax, not on the
			 * cdecl stack. */
			sbprintf(&tb, "\tmovl %%eax, %%%s\n",
			         asmregfull(basereg));
		else
			sbprintf(&tb, "\tmovl %d(%%esp), %%%s\n",
			         4 + 4 * npush, asmregfull(basereg));
		if (nlabels)
			sbprintf(&tb, "\tmovl $0, %u(%%%s)\n", lblslot,
			         asmregfull(basereg));
		for (size_t i = 0; i < nops; i++) {
			if (o[i].kind == ASM_IMM || o[i].kind == ASM_SP ||
			    o[i].kind == ASM_FLAG)
				continue;
			if (o[i].kind == ASM_REG && !o[i].in)
				continue;
			sbprintf(&tb, wide ? "\tmovq %zu(%%%s), %%%s\n"
			                   : "\tmovl %zu(%%%s), %%%s\n",
			         slotw * i, asmregfull(basereg),
			         asmregfull(o[i].reg));
		}
		for (size_t i = 0; i < nops; i++)
			if (o[i].kind == ASM_FLAG)
				sbprintf(&tb, wide ? "\tmovq $0, %zu(%%%s)\n"
				                   : "\tmovl $0, %zu(%%%s)\n",
				         slotw * i, asmregfull(basereg));
	}
	asmexpand(&tb, tmpl, o, nops, labels, nlabels, lblpfx, uniq, extended);
	for (size_t i = 0; i < nops; i++)
		if (o[i].kind == ASM_FLAG)
			sbprintf(&tb, "\n\tset%s %zu(%%%s)\n", o[i].flagcc,
			         slotw * i, asmregfull(basereg));
	sbprintf(&tb, "\n%s:\n", after);
	if (hasblock) {
		for (size_t i = 0; i < nops; i++) {
			if (o[i].kind != ASM_REG || !o[i].out)
				continue;
			sbprintf(&tb, wide ? "\tmovq %%%s, %zu(%%%s)\n"
			                   : "\tmovl %%%s, %zu(%%%s)\n",
			         asmregfull(o[i].reg), slotw * i,
			         asmregfull(basereg));
		}
	}
	if (pad)
		sbputs(&tb, "\taddq $8, %rsp\n");
	for (int r = AR_NREG - 1; r >= 0; r--)
		if (savemask & (1u << r))
			sbprintf(&tb, wide ? "\tpopq %%%s\n" : "\tpopl %%%s\n",
			         asmregfull(r));
	sbputs(&tb, "\tret\n");
	if (nlabels) {
		for (size_t k = 0; k < nlabels; k++) {
			sbprintf(&tb, "%s%zu:\n", lblpfx, k);
			sbprintf(&tb, "\tmovl $%zu, %u(%%%s)\n", k + 1,
			         lblslot, asmregfull(basereg));
			sbprintf(&tb, "\tjmp %s\n", after);
		}
	}
	sbprintf(&tb, "\t.size %s, .-%s\n", sym, sym);
	sbputs(&tb, ".popsection\n");

	/* emit caller side */
	if (hasblock)
		blk = asmalloc(f, slotw * (nops + (nlabels ? 1 : 0)));

	for (size_t i = 0; i < nops; i++) {
		struct type *t = o[i].expr->type;

		if (o[i].kind == ASM_IMM || o[i].kind == ASM_SP)
			continue;
		if (o[i].out) {
			if (o[i].kind == ASM_MEM) {
				struct bitfield mb;

				lv[i].addr = asmmemaddr(f, o[i].expr, &mb);
				if (mb.before || mb.after)
					asmerr( "asm memory operand is a bit-field");
				funcinst(f, slotstore, 0, lv[i].addr,
				         asmslot(f, blk, slotw * i));
			} else {
				lv[i] = funclval(f, o[i].expr);
			}
			if (o[i].kind == ASM_MEM) {
				/* address already stored above */
			} else if (o[i].in) {
				struct value *v;
				v = funcload(f, t, o[i].expr->qual, lv[i]);
				v = convert(f, &typeulong, t, v);
				funcinst(f, slotstore, 0, v,
				         asmslot(f, blk, slotw * i));
			}
		} else if (o[i].kind == ASM_MEM) {
			struct bitfield mb;

			funcinst(f, slotstore, 0,
			         asmmemaddr(f, o[i].expr, &mb),
			         asmslot(f, blk, slotw * i));
			if (mb.before || mb.after)
				asmerr( "asm memory operand is a bit-field");
		} else {
			struct value *v;
			v = funcexpr(f, o[i].expr);
			v = convert(f, &typeulong, t, v);
			funcinst(f, slotstore, 0, v,
			         asmslot(f, blk, slotw * i));
		}
	}

	{
		struct value *callee = xmalloc(sizeof *callee);
		memset(callee, 0, sizeof *callee);
		callee->kind = VALUE_GLOBAL;
		callee->u.name = xmalloc(strlen(sym) + 1);
		strcpy(callee->u.name, sym);
		funcinst(f, ICALL, 0, callee, NULL);
		if (hasblock)
			funcinst(f, IARG, wide ? ptrclass : 'w', blk, NULL);
	}

	for (size_t i = 0; i < nout; i++) {
		struct type *t = o[i].expr->type;
		struct value *v;

		if ((o[i].kind != ASM_REG && o[i].kind != ASM_FLAG) || !o[i].out)
			continue;
		v = funcinst(f, slotload, slotcls,
		             asmslot(f, blk, slotw * i), NULL);
		/* The template may have written only the low byte/word/dword
		 * of the output register (e.g. "setc %al" for a bool), so
		 * truncate the full-register store to the operand width before
		 * C conversion (otherwise high register bits leak into bool/
		 * narrow conversions). */
		if (t->size > 0 && t->size < (wide ? 8 : 4))
			v = funcinst(f, IAND, slotcls, v,
			             mkintconst((1ULL << (t->size * 8)) - 1));
		v = convert(f, t, &typeulong, v);
		funcstore(f, t, o[i].expr->qual, lv[i], v, QUALNONE);
	}

	if (nlabels) {
		struct value *lvlab;
		lvlab = funcinst(f, ILOADW, 'w',
		                 asmslot(f, blk, lblslot), NULL);
		for (size_t k = 0; k < nlabels; k++) {
			struct block *next = mkblock("asm_goto_next");
			struct value *cmp;

			cmp = funcinst(f, ICEQW, 'w', lvlab,
			               mkintconst(k + 1));
			funcjnz(f, cmp, NULL, labels[k].go->label, next);
			funclabel(f, next);
		}
	}

	asmerractive = false;
	addasmthunk(sym, &tb, NULL);
}

void
qbeout_begin(void)
{
	realout = stdout;
	out = &mainoutbuf;
}

static bool
ref_line(const char *buf, size_t len, bool line_only)
{
	bool found = false;
	/* kept for compatibility; unused */
	(void)buf; (void)len; (void)line_only;
	return found;
}

static void
scan_inline_line(const char *line, size_t len, struct inlinefn ***work, size_t *nwork, size_t *cap)
{
	size_t i = 0;
	while (i < len) {
		if (line[i] != '$') {
			i++;
			continue;
		}
		i++;
		const char *nm;
		size_t nl;
		if (i < len && line[i] == '"') {
			i++;
			nm = line + i;
			while (i < len && line[i] != '"')
				i++;
			nl = (line + i) - nm;
		} else {
			nm = line + i;
			while (i < len) {
				unsigned char c = (unsigned char)line[i];
				if (!(isalnum(c) || c == '_' || c == '.' || c == '$'))
					break;
				i++;
			}
			nl = (line + i) - nm;
		}
		if (!nl)
			continue;
		size_t b = inlinefn_hash(nm, nl) & (inlinefn_nbuckets - 1);
		struct inlinefn *f;
		for (f = inlinefn_buckets[b]; f; f = f->hnext) {
			if (!f->emit && f->namelen == nl &&
			    memcmp(f->name, nm, nl) == 0) {
				f->emit = true;
				if (*nwork >= *cap) {
					*cap = *cap ? *cap * 2 : 64;
					*work = xreallocarray(*work, *cap, sizeof(**work));
				}
				(*work)[(*nwork)++] = f;
				break;
			}
		}
	}
}

static void
scan_qbe_function(const char *buf, size_t flen, struct inlinefn ***work, size_t *nwork, size_t *cap)
{
	struct qblk *blks;
	size_t nblks;

	qbe_reachable(buf, flen, &blks, &nblks);
	for (size_t k = 0; k < nblks; k++) {
		if (!blks[k].reachable)
			continue;
		const char *q = buf + blks[k].ins_start, *bend = buf + blks[k].ins_end;
		while (q < bend) {
			const char *nl = memchr(q, '\n', bend - q);
			size_t ll = nl ? (size_t)(nl - q) : (size_t)(bend - q);
			scan_inline_line(q, ll, work, nwork, cap);
			if (!nl)
				break;
			q = nl + 1;
		}
	}
	free(blks);
}

static void
scan_inline_refs(const char *buf, size_t len, struct inlinefn ***work, size_t *nwork, size_t *cap)
{
	const char *p = buf, *end = buf + len;
	while (p < end) {
		const char *nl = memchr(p, '\n', end - p);
		size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
		if (ll > 9 && memcmp(p, "function ", 9) == 0) {
			const char *q = nl ? nl + 1 : end;
			while (q < end) {
				const char *nl2 = memchr(q, '\n', end - q);
				size_t l2 = nl2 ? (size_t)(nl2 - q) : (size_t)(end - q);
				if (l2 > 0 && q[0] == '}')
					break;
				if (!nl2) {
					q = end;
					break;
				}
				q = nl2 + 1;
			}
			const char *fend = q;
			if (fend < end && *fend == '}')
				fend = memchr(fend, '\n', end - fend);
			if (fend && *fend == '\n')
				fend++;
			const char *body = nl ? nl + 1 : end;
			scan_qbe_function(body, fend > body ? (size_t)(fend - body) : 0, work, nwork, cap);
			p = fend ? fend : end;
		} else {
			scan_inline_line(p, ll, work, nwork, cap);
			p = nl ? nl + 1 : end;
		}
	}
}

static struct asmthunk **thunk_buckets;
static size_t thunk_nbuckets;

static void
thunk_buildmap(void)
{
	size_t n = 0, cap = 64;
	struct asmthunk *t;

	for (t = asmthunks; t; t = t->next)
		n++;
	while (cap < n * 2 + 1)
		cap *= 2;
	thunk_buckets = xreallocarray(NULL, cap, sizeof(*thunk_buckets));
	for (size_t i = 0; i < cap; i++)
		thunk_buckets[i] = NULL;
	thunk_nbuckets = cap;
	for (t = asmthunks; t; t = t->next) {
		size_t b = inlinefn_hash(t->sym, strlen(t->sym)) & (cap - 1);
		t->hnext = thunk_buckets[b];
		thunk_buckets[b] = t;
	}
}

static void
mark_thunk_prefix(const char *s, size_t len)
{
	for (size_t l = len; l > 0; l--) {
		size_t b = inlinefn_hash(s, l) & (thunk_nbuckets - 1);
		for (struct asmthunk *t = thunk_buckets[b]; t; t = t->hnext) {
			if (!t->used && strlen(t->sym) == l &&
			    memcmp(t->sym, s, l) == 0) {
				t->used = true;
				break;
			}
		}
	}
}

static void
mark_asm_refs(const char *buf, size_t len)
{
	const char *p = buf, *end = buf + len;

	while (p < end) {
		const char *d = memchr(p, '$', (size_t)(end - p));
		if (!d)
			break;
		const char *q = d + 1;
		while (q < end && (isalnum((unsigned char)*q) || *q == '_' || *q == '.' || *q == '$'))
			q++;
		if (q > d + 1)
			mark_thunk_prefix(d + 1, (size_t)(q - (d + 1)));
		p = q > d ? q : d + 1;
	}
}

static void
mark_string_refs(const char *buf, size_t len, int rawasm)
{
	const char *p = buf, *end = buf + len;
	const char *pat = rawasm ? ".Lstring." : "$.Lstring.";
	size_t patlen = rawasm ? 9U : 10U;

	while (p + patlen <= end) {
		const char *d = memchr(p, pat[0], (size_t)(end - p));
		if (!d || d + patlen > end)
			break;
		if (memcmp(d, pat, patlen) == 0) {
			const char *q = d + patlen;
			if (q < end && isdigit((unsigned char)*q)) {
				unsigned long id = 0;
				while (q < end && isdigit((unsigned char)*q)) {
					if (id <= 100000000)
						id = id * 10 + (unsigned)(*q - '0');
					q++;
				}
				if (id < stringmap_cap && stringmap[id])
					stringmap[id]->used = 1;
				p = q;
				continue;
			}
		}
		p = d + 1;
	}
}

int
qbeout_finish(void)
{
	mainbuf = mainoutbuf.buf;
	mainlen = mainoutbuf.len;
	if (!mainbuf)
		mainbuf = xmalloc(1);
	if (realout) {
		struct inlinefn **work = NULL;
		size_t nwork = 0, cap = 0, i;
		inlinefn_buildmap();
		scan_inline_refs(mainbuf, mainlen, &work, &nwork, &cap);
		for (struct inlinefn *f = inlinefns; f; f = f->next)
			if (f->used) {
				if (nwork >= cap) {
					cap = cap ? cap * 2 : 64;
					work = xreallocarray(work, cap, sizeof(*work));
				}
				work[nwork++] = f;
			}
		for (i = 0; i < nwork; i++)
			scan_inline_refs(work[i]->body, work[i]->len, &work, &nwork, &cap);
		thunk_buildmap();
		mark_thunk_prefix("", 0);
		mark_asm_refs(mainbuf, mainlen);
		mark_string_refs(mainbuf, mainlen, 0);
		for (struct inlinefn *f = inlinefns; f; f = f->next) {
			if (!f->emit)
				continue;
			mark_asm_refs(f->body, f->len);
			mark_string_refs(f->body, f->len, 0);
			for (struct datatext *d = f->deferred; d; d = d->next)
				mark_string_refs(d->text, d->len, 0);
		}
		for (struct asmthunk *t = asmthunks; t; t = t->next)
			mark_string_refs(t->text, t->len, 1);
		fwrite(mainbuf, 1, mainlen, realout);
		for (struct stringdata *sd = stringdatas; sd; sd = sd->next)
			if (sd->used)
				fwrite(sd->text, 1, sd->len, realout);
		for (struct inlinefn *f = inlinefns; f; f = f->next) {
			if (!f->emit)
				continue;
			for (struct datatext *d = f->deferred; d; d = d->next)
				fwrite(d->text, 1, d->len, realout);
			fwrite(f->body, 1, f->len, realout);
		}
		out = &rawoutbuf;
		for (struct asmthunk *t = asmthunks; t; t = t->next) {
			if (t->used && t->err)
				error(&t->loc, "%s", t->err);
			if (t->used)
				emitrawasmif(t->sym, t->text, t->len);
		}
		if (rawoutbuf.len)
			fwrite(rawoutbuf.buf, 1, rawoutbuf.len, realout);
		free(work);
		fflush(realout);
		return ferror(realout) ? 1 : 0;
	}
	return 0;
}

static void emitfunc_emit(struct func *f, bool global);

/* An inline function whose body needs a constant argument (asm "i" operand
 * from a parameter) cannot be compiled as an ordinary function.  Its captured
 * body is emitted only if something in the kept translation unit references
 * the symbol (address taken, indirect call); in that case the assembler gets
 * a deferred .error instead of the call ending up as an undefined symbol. */
static void
funcinlinediag(struct func *f)
{
	struct decl *d = f->decl;
	struct asbuf eb = {0};
	char msg[512];
	const char *file = d->u.func.inldiag.file ? d->u.func.inldiag.file : "<input>";
	const char *q;

	snprintf(msg, sizeof msg,
	         "%s:%zu: error: asm immediate operand in inline function '%s' "
	         "is not a constant expression; the function cannot be "
	         "referenced out of line",
	         file, d->u.func.inldiag.line, d->name);
	sbputs(&eb, ".pushsection .text,\"ax\",@progbits\n\t.error \"");
	for (q = msg; *q; q++) {
		if (*q == '"' || *q == '\\')
			sbputn(&eb, "\\", 1);
		sbputn(&eb, q, 1);
	}
	sbputs(&eb, "\"\n\t.popsection\n");
	funcdeferasm(f, eb.s, eb.len);
}

void
emitfunc(struct func *f, bool global)
{
	bool need;

	need = f->decl->u.func.needsinline;
	if (need && !f->decl->u.func.inlineonly) {
		/* An externally visible inline definition still needs a real
		 * symbol; emit it, and report the operand that cannot be
		 * made constant in an out-of-line copy. */
		if (f->decl->u.func.inldiagset)
			funcinlinediag(f);
	}
	funcresolvegotos(f);
	if (f->decl->u.func.inlineonly) {
		struct inlinefn *in;
		struct outbuf *saved = out;
		struct outbuf cap = {0};

		out = &cap;
		emitfunc_emit(f, false);
		out = saved;
		if (!cap.buf)
			cap.buf = xmalloc(1);
		classify_inline_body(f, cap.buf, cap.len);
		/* Kept with the inline copy: only written if the symbol is
		 * actually referenced by code that is emitted. */
		if (need && f->decl->u.func.inldiagset)
			funcinlinediag(f);
		in = xmalloc(sizeof(*in));
		in->name = f->decl->asmname ? f->decl->asmname : f->decl->name;
		in->namelen = strlen(in->name);
		in->body = cap.buf;
		in->len = cap.len;
		in->deferred = f->deferred;
		in->emit = f->decl->used;
		in->used = f->decl->used;
		in->next = NULL;
		*inlinetail = in;
		inlinetail = &in->next;
		return;
	}
	emitfunc_emit(f, global);
	for (struct datatext *d = f->deferred; d; d = d->next)
		ob_putn(d->text, d->len);
}

static void
emitfunc_emit(struct func *f, bool global)
{
	struct block *b;
	struct inst **inst, **instend;
	struct decl *p;
	struct value *v;

	if (f->end->jump.kind == JUMP_NONE) {
		v = NULL;
		/* implicitly return 0 from main if we reach the end of the function */
		if (strcmp(f->name, "main") == 0 && f->type->base == &typeint)
			v = mkintconst(0);
		funcret(f, v);
	}
	if (f->decl->used)
		ob_putn("used\n", 5);
	if (f->decl->hidden)
		ob_putn("hidden\n", 7);
	if (f->decl->weak)
		ob_putn("weak\n", 5);
	else if (global)
		ob_putn("export\n", 7);
	if (f->decl->u.func.alwaysinline)
		ob_putn("alwaysinline\n", 13);
	else if (f->decl->u.func.noinlineattr)
		ob_putn("noinline\n", 9);
	else if (f->decl->u.func.inlinefn)
		ob_putn("inline\n", 7);
	if (f->decl->section)
		printf("section \"%s\" \"ax\"\n", f->decl->section);
	ob_putn("function ", 9);
	if (f->type->base != &typevoid) {
		emitclass(qbetype(f->type->base).base, f->type->base->value);
		ob_putc(' ');
	}
	emitname(f->decl->value);
	ob_putc('(');
	for (p = f->type->u.func.params, v = f->paramtemps; p; p = p->next, ++v) {
		if (p != f->type->u.func.params)
			ob_putn(", ", 2);
		emitclass(qbetype(p->type).base, p->type->value);
		ob_putc(' ');
		emitname(v);
	}
	if (f->type->u.func.isvararg) {
		if (f->type->u.func.params)
			ob_putn(", ", 2);
		ob_putn("...", 3);
	}
	ob_putn(") {\n", 4);
	for (b = f->start; b; b = b->next) {
		emitname(&b->label);
		ob_putc('\n');
		if (b->phi.res.kind) {
			ob_putc('\t');
			emitvalue(&b->phi.res);
			ob_putn(" =", 2);
			ob_putc(b->phi.class);
			ob_putn(" phi ", 5);
			emitname(&b->phi.blk[0]->label);
			ob_putc(' ');
			emitvalue(b->phi.val[0]);
			ob_putn(", ", 2);
			emitname(&b->phi.blk[1]->label);
			ob_putc(' ');
			emitvalue(b->phi.val[1]);
			ob_putc('\n');
		}
		instend = (struct inst **)((char *)b->insts.val + b->insts.len);
		for (inst = b->insts.val; inst != instend;)
			inst = emitinst(inst, instend);
		emitjump(&b->jump);
	}
	ob_putn("}\n", 2);
}

static void
dataitem(struct expr *expr, unsigned long long size)
{
	struct decl *decl;
	size_t i, w;
	unsigned c;

	switch (expr->kind) {
	case EXPRCAST:
		dataitem(expr->base, size);
		break;
	case EXPRUNARY:
		if (expr->op != TBAND)
			fatal("not a address expr");
		expr = expr->base;
		if (expr->kind != EXPRIDENT)
			error(&tok.loc, "initializer is not a constant expression");
		decl = expr->u.ident.decl;
		if (decl->kind == DECLOBJECT && decl->u.obj.storage != SDSTATIC)
			error(&tok.loc, "initializer is not a constant expression");
		emitname(decl->value);
		break;
	case EXPRBINARY:
		if (expr->op == TSUB && expr->u.binary.r->kind == EXPRCONST &&
		    expr->u.binary.r->u.constant.u == 0) {
			dataitem(expr->u.binary.l, size);
			break;
		}
		if (expr->op != TADD || expr->u.binary.r->kind != EXPRCONST)
			error(&tok.loc, "initializer is not a constant expression");
		dataitem(expr->u.binary.l, 0);
		fputs(" + ", stdout);
		dataitem(expr->u.binary.r, 0);
		break;
	case EXPRCONST:
		if (expr->type->kind == TYPEINT128) {
			printf("l %llu, l %llu", expr->u.constant.u,
			       expr->consthi);
		} else if (expr->type->prop & PROPFLOAT) {
#ifndef CPROC_NO_FLOAT
			printf("%c_%.17g", expr->type->size == 4 ? 's' : 'd', expr->u.constant.f);
#else
			fatal("floating-point constants are not supported on Cproc-Linux");
#endif
		} else
			ob_putu(expr->u.constant.u);
		break;
	case EXPRSTRING:
		w = expr->type->base->size;
		if (w == 1) {
			ob_putc('"');
			for (i = 0; i < expr->u.string.size && i < size; ++i) {
				c = ((unsigned char *)expr->u.string.data)[i];
				if (isprint(c) && c != '"' && c != '\\')
					ob_putc((char)c);
				else
					ob_putoct3(c);
			}
			ob_putc('"');
		} else {
			for (i = 0; i < expr->u.string.size && i * w < size; ++i) {
				switch (w) {
				case 2: ob_putu(((uint_least16_t *)expr->u.string.data)[i]); ob_putc(' '); break;
				case 4: ob_putu(((uint_least32_t *)expr->u.string.data)[i]); ob_putc(' '); break;
				default: assert(0);
				}
			}
		}
		if (i * w < size) {
			ob_putn(", z ", 4);
			ob_putu(size - (unsigned long long)i * w);
		}
		break;
	default:
		error(&tok.loc, "initializer is not a constant expression");
	}
}

static struct init *
expandinits(struct init *init, unsigned long long base)
{
	struct init *out = NULL, **tail = &out, *cur, *n;

	for (cur = init; cur; cur = cur->next) {
		if (cur->expr->kind == EXPRCOMPOUND) {
			struct init *sub = expandinits(cur->expr->u.compound.init,
				base + cur->start);
			while (sub) {
				n = sub;
				sub = sub->next;
				n->next = NULL;
				*tail = n;
				tail = &n->next;
			}
		} else {
			n = mkinit(base + cur->start, base + cur->end,
				cur->bits, cur->expr);
			*tail = n;
			tail = &n->next;
		}
	}
	return out;
}

void
emitrawasm(const void *data, size_t len)
{
	const unsigned char *p = data;
	ob_putn("rawasm \"", 8);
	for (size_t i = 0; i < len; i++)
		ob_putoct3(p[i]);
	ob_putn("\"\n", 2);
}

void
emitrawasmif(const char *sym, const void *data, size_t len)
{
	const unsigned char *p = data;
	ob_putn("rawasmif \"", 10);
	ob_puts(sym);
	ob_putn("\" \"", 3);
	for (size_t i = 0; i < len; i++)
		ob_putoct3(p[i]);
	ob_putn("\"\n", 2);
}

void
emitalias(struct decl *d)
{
	if (!d->aliasname)
		return;
	if (d->hidden)
		fputs("hidden ", stdout);
	if (d->weak)
		fputs("weak ", stdout);
	if (d->linkage == LINKEXTERN)
		fputs("export ", stdout);
	if (d->used)
		fputs("used ", stdout);
	fprintf(stdout, "alias \"%s\" \"%s\"\n",
		d->asmname ? d->asmname : d->name, d->aliasname);
}

static int
type_readonly(struct type *t, enum typequal q)
{
	if (q & QUALVOLATILE)
		return 0;
	if (q & QUALCONST)
		return 1;
	if (t->kind == TYPEARRAY)
		return type_readonly(t->base, t->qual);
	return 0;
}

static int
decl_isstring(struct decl *d)
{
	size_t i;

	if (!stringdeclset_cap)
		return 0;
	i = ((uintptr_t)d >> 4) & (stringdeclset_cap - 1);
	while (stringdeclset[i]) {
		if (stringdeclset[i] == d)
			return 1;
		i = (i + 1) & (stringdeclset_cap - 1);
	}
	return 0;
}

static int
decl_readonly(struct decl *d)
{
	if (decl_isstring(d))
		return 1;
	return type_readonly(d->type, d->qual);
}

static void
emitdataraw(struct decl *d, struct init *init)
{
	struct init *cur;
	struct type *t;
	unsigned long long offset = 0, start, end, bits = 0, totalsize;
	size_t i;
	int align;

	align = d->u.obj.align;
	init = expandinits(init, 0);
	for (cur = init; cur; cur = cur->next)
		cur->expr = eval(cur->expr);
	/*
	 * cproc-linux: remember file-scope const scalars initialised with a
	 * constant.  asm "i" operands must then use the value, not the
	 * symbol address (the address would neither be an immediate the
	 * assembler accepts nor the value GCC substitutes).  A const pointer
	 * initialised with an address constant is also remembered: its value
	 * is that address, not the address of the pointer object.
	 */
	if (init && !init->next &&
	    ((d->qual & QUALCONST) || (d->type->qual & QUALCONST)) &&
	    d->u.obj.storage != SDTHREAD && d->type->size > 0 &&
	    d->type->size <= 8 &&
	    ((d->type->prop & PROPINT) || d->type->kind == TYPEPOINTER) &&
	    init->start == 0 && init->end == d->type->size &&
	    !init->bits.before && !init->bits.after) {
		struct asmimm im;

		if (init->expr->kind == EXPRCONST) {
			d->u.obj.constinit_valid = true;
			d->u.obj.constinit = init->expr->u.constant.u;
		} else if (d->type->kind == TYPEPOINTER &&
		           asmimm_resolve1(init->expr, &im, false) && im.sym) {
			d->u.obj.constinit_valid = true;
			d->u.obj.constsym = im.sym;
			d->u.obj.constoff = im.off;
		}
	}
	totalsize = d->type->size;
	for (cur = init; cur; cur = cur->next)
		if (cur->end > totalsize)
			totalsize = cur->end;
	if (d->hidden)
		puts("hidden");
	if (d->weak)
		puts("weak");
	if (d->used)
		puts("used");
	if (d->section) {
		const char *fl = (d->type->qual & QUALCONST) || strstr(d->section, "rodata") || strstr(d->section, "read_only") ? "a" : "aw";
		printf("section \"%s\" \"%s\"\n", d->section, fl);
	} else if (d->u.obj.storage != SDTHREAD && decl_readonly(d)) {
		if (decl_isstring(d))
			/* cproc-linux busybox fix: string literals in a
			 * SHF_MERGE|SHF_STRINGS section lose the tail after an
			 * embedded NUL when GNU ld merges them (breaks BusyBox
			 * getopt32("^...\0-2") option strings).  Use plain
			 * non-mergeable .rodata for string literals. */
			puts("section \".rodata\" \"a\"");
		else
			puts("section \".rodata\" \"a\"");
	}
	if (d->u.obj.storage == SDTHREAD)
		fputs("thread ", stdout);
	if (d->linkage == LINKEXTERN)
		fputs("export ", stdout);
	fputs("data ", stdout);
	emitname(d->value);
	ob_putn(" = align ", 9);
	ob_putu((unsigned)align);
	ob_putn(" { ", 3);

	while (init) {
		cur = init;
		while ((init = init->next) && init->start * 8 + init->bits.before < cur->end * 8 - cur->bits.after) {
			/*
			XXX: Currently, if multiple union members are
			initialized, these assertions may not hold.
			(https://todo.sr.ht/~mcf/cproc/38)
			*/
			assert(cur->expr->kind == EXPRSTRING);
			assert(init->expr->kind == EXPRCONST);
			i = (init->start - cur->start) / cur->expr->type->base->size;
			switch (cur->expr->type->base->size) {
			case 1: ((unsigned char *)cur->expr->u.string.data)[i]  = init->expr->u.constant.u; break;
			case 2: ((uint_least16_t *)cur->expr->u.string.data)[i] = init->expr->u.constant.u; break;
			case 4: ((uint_least32_t *)cur->expr->u.string.data)[i] = init->expr->u.constant.u; break;
			}
		}
		start = cur->start + cur->bits.before / 8;
		end = cur->end - (cur->bits.after + 7) / 8;
		if (offset < start && bits) {
			printf("b %u, ", (unsigned)bits);  /* unfinished byte from previous bit-field */
			++offset;
			bits = 0;
		}
		if (offset < start)
			printf("z %llu, ", start - offset);
		if (cur->bits.before || cur->bits.after) {
			/* little-endian target specific */
			assert(cur->expr->type->prop & PROPINT);
			assert(cur->expr->kind == EXPRCONST);
			bits |= cur->expr->u.constant.u << cur->bits.before % 8;
			for (offset = start; offset < end; ++offset, bits >>= 8)
				printf("b %u, ", (unsigned)bits & 0xff);
			/*
			clear the upper `after` bits in the last byte,
			or all bits when `after` is 0 (we ended on a
			byte boundary).
			*/
			bits &= 0x7f >> (cur->bits.after + 7) % 8;
		} else {
			t = cur->expr->type;
			if (t->kind == TYPEARRAY)
				t = t->base;
			if (t->kind == TYPEINT128) {
				dataitem(cur->expr, cur->end - cur->start);
			} else {
				ob_putc(qbetype(t).data);
				ob_putc(' ');
				dataitem(cur->expr, cur->end - cur->start);
			}
			ob_putn(", ", 2);
		}
		offset = end;
	}
	if (bits) {
		printf("b %u, ", (unsigned)bits);
		++offset;
	}
	assert(offset <= totalsize);
	if (offset < totalsize)
		printf("z %llu ", totalsize - offset);
	puts("}");
}

void
emitdata(struct decl *d, struct init *init)
{
	char *buf;
	size_t len;
	struct outbuf *saved = out;
	struct outbuf cap = {0};
	struct func *root;
	bool isstring;

	/* String literals are deduplicated by content across the whole TU
	 * (stringdecl()), so the first reference may occur in an inline
	 * function that is later dropped.  Record their data in a TU-wide list
	 * and emit only the entries referenced by kept code. */
	isstring = decl_isstring(d);
	out = &cap;
	emitdataraw(d, init);
	out = saved;
	buf = cap.buf;
	len = cap.len;
	if (!buf)
		buf = xmalloc(1);
	if (isstring) {
		struct stringdata *sd = xmalloc(sizeof *sd);
		sd->text = buf;
		sd->len = len;
		sd->id = d->value ? d->value->id : 0;
		sd->used = 0;
		sd->next = NULL;
		*stringdatatail = sd;
		stringdatatail = &sd->next;
		if (sd->id != 0) {
			if (sd->id >= stringmap_cap) {
				size_t ncap = stringmap_cap ? stringmap_cap * 2 : 64;
				while (ncap <= sd->id)
					ncap *= 2;
				stringmap = xreallocarray(stringmap, ncap, sizeof *stringmap);
				memset(stringmap + stringmap_cap, 0,
				       (ncap - stringmap_cap) * sizeof *stringmap);
				stringmap_cap = ncap;
			}
			stringmap[sd->id] = sd;
		}
		return;
	}
	if (curfunc) {
		struct datatext *dt;

		root = curfunc->root ? curfunc->root : curfunc;
		dt = xmalloc(sizeof *dt);
		dt->text = buf;
		dt->len = len;
		dt->next = root->deferred;
		root->deferred = dt;
	} else {
		ob_putn(buf, len);
		free(buf);
	}
}
