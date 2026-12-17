#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "cc.h"

struct object {
	unsigned long long offset;
	struct type *type;
	union {
		struct member *mem;
		unsigned long long idx;
	} u;
	bool iscur;
};

struct initrange {
	struct object *array;
	unsigned long long first, last, step;
};

struct rangeframe {
	struct initrange *ranges;
	int nranges;
	struct init **old;
	size_t nold, capold;
};

struct initparser {
	/* TODO: keep track of type depth, and allocate maximum possible
	   number of nested objects in initializer */
	struct object obj[32], *cur, *sub;
	struct init *init, **last;
	struct initrange ranges[32];
	int nranges;
	struct rangeframe frames[32];
	int nframes;
};

struct init *
mkinit(unsigned long long start, unsigned long long end, struct bitfield bits, struct expr *expr)
{
	struct init *init;

	init = xalloc(sizeof(*init));
	init->start = start;
	init->end = end;
	init->expr = expr;
	init->bits = bits;
	init->next = NULL;

	return init;
}

static void
initadd(struct initparser *p, struct init *new)
{
	struct init **init, *old;

	init = p->last;
	for (; old = *init; init = &old->next) {
		if (old->end * 8 - old->bits.after <= new->start * 8 + new->bits.before)
			continue;
		/* no overlap, insert before `old` */
		if (new->end * 8 - new->bits.after <= old->start * 8 + old->bits.before)
			break;
		/* replace any initializers that `new` covers */
		if (old->end * 8 - old->bits.after <= new->end * 8 - new->bits.after) {
			do old = old->next;
			while (old && old->end * 8 - old->bits.after <= new->end * 8 - new->bits.after);
			break;
		}
		/* `old` covers `new`, keep looking */
	}
	new->next = old;
	*init = new;
	p->last = &new->next;
}

static void
subobj(struct initparser *p, struct type *t, unsigned long long off)
{
	/* the subobject could be incomplete if it's a flexible array member */
	if (t->incomplete && t->kind != TYPEARRAY)
		error(&tok.loc, "initializer specified for incomplete type");
	off += p->sub->offset;
	if (++p->sub == p->obj + countof(p->obj))
		fatal("internal error: too many designators");
	p->sub->type = t;
	p->sub->offset = off;
	p->sub->iscur = false;
}

static bool
findmember(struct initparser *p, const char *name)
{
	struct member *m;

	for (m = p->sub->type->u.structunion.members; m; m = m->next) {
		if (m->name) {
			if (strcmp(m->name, name) == 0) {
				p->sub->u.mem = m;
				subobj(p, m->type, m->offset);
				return true;
			}
		} else {
			subobj(p, m->type, m->offset);
			if (findmember(p, name))
				return true;
			--p->sub;
		}
	}
	return false;
}

static void
designator(struct scope *s, struct initparser *p)
{
	struct type *t;
	char *name;

	p->last = &p->init;
	p->sub = p->cur;
	p->nranges = 0;
	for (;;) {
		t = p->sub->type;
		switch (tok.kind) {
		case TLBRACK: {
			struct object *arr = p->sub;
			unsigned long long first, last, step, need;

			if (t->kind != TYPEARRAY)
				error(&tok.loc, "index designator is only valid for array types");
			step = t->base->size;
			if (step == 0)
				error(&tok.loc, "index designator on zero-sized array element");
			next();
			first = intconstexpr(s, false);
			last = first;
			if (consume(TELLIPSIS))
				last = intconstexpr(s, false);
			if (last < first)
				error(&tok.loc, "empty range designator");
			if (first > ULLONG_MAX / step ||
			    last > ULLONG_MAX / step - 1)
				error(&tok.loc, "index designator is too large");
			if (t->incomplete) {
				need = (last + 1) * step;
				if (need > t->size)
					t->size = need;
			} else if (last >= t->size / step) {
				error(&tok.loc, "index designator is larger than array length");
			}
			p->sub->u.idx = first * step;
			expect(TRBRACK, "for index designator");
			subobj(p, t->base, p->sub->u.idx);
			if (last != first) {
				struct initrange *r;

				if (p->nranges >= (int)countof(p->ranges))
					fatal("internal error: too many range designators");
				r = &p->ranges[p->nranges++];
				r->array = arr;
				r->first = first;
				r->last = last;
				r->step = step;
			}
			break;
		}
		case TPERIOD:
			if (t->kind != TYPESTRUCT && t->kind != TYPEUNION)
				error(&tok.loc, "member designator only valid for struct/union types");
			next();
			name = expect(TIDENT, "for member designator");
			if (!findmember(p, name))
				error(&tok.loc, "%s has no member named '%s'", t->kind == TYPEUNION ? "union" : "struct", name);
			break;
		default:
			expect(TASSIGN, "after designator");
			return;
		}
	}
}

static void
add_range_scalar(struct initparser *p, int dim, unsigned long long delta,
                 unsigned long long start, unsigned long long end,
                 struct bitfield bits, struct expr *expr)
{
	struct initrange *r;
	unsigned long long i;

	if (dim == p->nranges) {
		initadd(p, mkinit(start + delta, end + delta, bits, expr));
		return;
	}
	r = &p->ranges[dim];
	for (i = r->first; ; i++) {
		add_range_scalar(p, dim + 1,
		                 delta + (i - r->first) * r->step,
		                 start, end, bits, expr);
		if (i == r->last)
			break;
	}
}

static void
add_range_nodes(struct initparser *p, struct initrange *ranges, int nranges,
                struct init **nodes, size_t nnodes, int dim,
                unsigned long long delta)
{
	struct initrange *r;
	unsigned long long i;
	size_t k;

	if (dim == nranges) {
		if (delta == 0)
			return;
		for (k = 0; k < nnodes; k++)
			initadd(p, mkinit(nodes[k]->start + delta,
			                  nodes[k]->end + delta,
			                  nodes[k]->bits, nodes[k]->expr));
		return;
	}
	r = &ranges[dim];
	for (i = r->first; ; i++) {
		add_range_nodes(p, ranges, nranges, nodes, nnodes,
		                dim + 1, delta + (i - r->first) * r->step);
		if (i == r->last)
			break;
	}
}

static void
finish_ranges(struct initrange *ranges, int nranges)
{
	int i;

	for (i = 0; i < nranges; i++)
		ranges[i].array->u.idx = ranges[i].last * ranges[i].step;
}

static void
focus(struct initparser *p)
{
	struct type *t;

	switch (p->sub->type->kind) {
	case TYPEARRAY:
		t = p->sub->type->base;
		p->sub->u.idx = 0;
		if (p->sub->type->incomplete)
			p->sub->type->size = t->size;
		break;
	case TYPESTRUCT:
	case TYPEUNION:
		p->sub->u.mem = p->sub->type->u.structunion.members;
		t = p->sub->u.mem->type;
		break;
	default:
		fatal("internal error: init cursor has unexpected type");
	}
	subobj(p, t, 0);
}

static void
advance(struct initparser *p)
{
	struct type *t;

	for (;;) {
		--p->sub;
		t = p->sub->type;
		switch (t->kind) {
		case TYPEARRAY:
			p->sub->u.idx += t->base->size;
			if (p->sub->u.idx == t->size) {
				if (!t->incomplete)
					break;
				t->size += t->base->size;
			}
			subobj(p, t->base, p->sub->u.idx);
			return;
		case TYPESTRUCT:
			p->sub->u.mem = p->sub->u.mem->next;
			if (p->sub->u.mem) {
				subobj(p, p->sub->u.mem->type, p->sub->u.mem->offset);
				return;
			}
			break;
		}
		if (p->sub == p->cur)
			error(&tok.loc, "too many initializers for type");
	}
}

/* 6.7.9 Initialization */
struct init *
parseinit(struct scope *s, struct type *t)
{
	struct initparser p;
	struct expr *expr;
	struct type *base;
	struct bitfield bits;

	p.cur = NULL;
	p.sub = p.obj;
	p.sub->offset = 0;
	p.sub->type = t;
	p.sub->iscur = false;
	p.init = NULL;
	p.last = &p.init;
	p.nranges = 0;
	p.nframes = 0;
	if (t->incomplete && t->kind != TYPEARRAY)
		error(&tok.loc, "initializer specified for incomplete type");
	if (t->kind == TYPEARRAY && t->base->size == 0)
		error(&tok.loc, "initializer specified for variable length array type");
	for (;;) {
		if (p.cur) {
			if (tok.kind == TLBRACK || tok.kind == TPERIOD)
				designator(s, &p);
			else if (p.sub != p.cur)
				advance(&p);
			else if (p.cur->type->kind == TYPESTRUCT || p.cur->type->kind == TYPEUNION)
				focus(&p);
		}
		if (consume(TLBRACE)) {
			if (consume(TRBRACE)){
				if (p.cur && p.cur == p.sub) {
					/* An empty inner initializer `{}` for the
					 * first element of an array, e.g.
					 * `struct S a[] = { {} };`, must still
					 * focus on that element so the array gets
					 * its one element's size. */
					if (p.cur->type->prop & PROPSCALAR)
						error(&tok.loc, "nested braces around scalar initializer");
					assert(p.cur->type->kind == TYPEARRAY);
					focus(&p);
					goto next;
				}
				if (p.nranges) {
					finish_ranges(p.ranges, p.nranges);
					p.nranges = 0;
				}
				if (p.sub->type->incomplete && p.sub->type->kind == TYPEARRAY) {
					p.sub->type->size = 0;
					p.sub->type->incomplete = false;
				}
				goto next;
			}
			if (p.nframes >= (int)countof(p.frames))
				fatal("internal error: too many nested initializer ranges");
			{
				struct rangeframe *fr = &p.frames[p.nframes++];
				struct init *n;

				fr->ranges = NULL;
				fr->nranges = 0;
				fr->old = NULL;
				fr->nold = fr->capold = 0;
				if (p.nranges) {
					fr->nranges = p.nranges;
					fr->ranges = xmalloc(fr->nranges * sizeof *fr->ranges);
					memcpy(fr->ranges, p.ranges,
					       fr->nranges * sizeof *fr->ranges);
					for (n = p.init; n; n = n->next) {
						if (fr->nold == fr->capold) {
							fr->capold = fr->capold ? fr->capold * 2 : 16;
							fr->old = xreallocarray(fr->old, fr->capold,
							                        sizeof *fr->old);
						}
						fr->old[fr->nold++] = n;
					}
					p.nranges = 0;
				}
			}
			if (p.cur == p.sub) {
				if (p.cur->type->prop & PROPSCALAR)
					error(&tok.loc, "nested braces around scalar initializer");
				assert(p.cur->type->kind == TYPEARRAY);
				focus(&p);
			}
			p.cur = p.sub;
			p.cur->iscur = true;
			continue;
		}
		expr = assignexpr(s);
		for (;;) {
			t = p.sub->type;
			switch (t->kind) {
			case TYPEARRAY:
				if (!expr->decayed || expr->base->kind != EXPRSTRING || !(t->base->prop & PROPINT))
					break;
				base = t->base;
				expr = expr->base;
				if (!(base->prop & PROPCHAR && expr->type->base->prop & PROPCHAR) && !typecompatible(base, expr->type->base))
					error(&tok.loc, "cannot initialize array with string literal of different width");
				if (t->incomplete)
					t->size = expr->type->size;
				goto add;
			case TYPESTRUCT:
			case TYPEUNION:
				if (typecompatible(expr->type, t))
					goto add;
				if (t->kind == TYPEUNION && (t->prop & PROPTRANSPARENT)) {
					struct member *m;
					for (m = t->u.structunion.members; m; m = m->next) {
						if (typecompatible(expr->type, m->type)) {
							p.sub->u.mem = m;
							subobj(&p, m->type, m->offset);
							expr = exprassign(expr, p.sub->type);
							goto add;
						}
					}
				}
				break;
			default:  /* scalar type */
				assert(t->prop & PROPSCALAR);
				expr = exprassign(expr, t);
				goto add;
			}
			focus(&p);
		}
	add:
		if (p.sub > p.obj && (p.sub[-1].type->kind == TYPESTRUCT || p.sub[-1].type->kind == TYPEUNION))
			bits = p.sub[-1].u.mem->bits;
		else
			bits = (struct bitfield){0};
		if (p.nranges) {
			add_range_scalar(&p, 0, 0, p.sub->offset,
			                 p.sub->offset + p.sub->type->size,
			                 bits, expr);
			finish_ranges(p.ranges, p.nranges);
			p.nranges = 0;
		} else {
			initadd(&p, mkinit(p.sub->offset, p.sub->offset + p.sub->type->size, bits, expr));
		}
		for (;;) {
			if (p.sub->type->incomplete)
				p.sub->type->incomplete = false;
		next:
			if (!p.cur)
				return p.init;
			if (tok.kind == TCOMMA) {
				next();
				if (tok.kind != TRBRACE)
					break;
			} else if (tok.kind != TRBRACE) {
				error(&tok.loc, "expected ',' or '}' after initializer");
			}
			next();
			p.sub = p.cur;
			do p.cur = p.cur == p.obj ? NULL : p.cur - 1;
			while (p.cur && !p.cur->iscur);
			if (p.nframes > 0) {
				struct rangeframe *fr = &p.frames[--p.nframes];

				if (fr->nranges > 0) {
					struct init **nodes = NULL;
					size_t nnodes = 0, cap = 0, k;
					struct init *n;

					for (n = p.init; n; n = n->next) {
						bool old = false;

						for (k = 0; k < fr->nold; k++) {
							if (fr->old[k] == n) {
								old = true;
								break;
							}
						}
						if (old)
							continue;
						if (nnodes == cap) {
							cap = cap ? cap * 2 : 16;
							nodes = xreallocarray(nodes, cap,
							                      sizeof *nodes);
						}
						nodes[nnodes++] = n;
					}
					add_range_nodes(&p, fr->ranges, fr->nranges,
					                nodes, nnodes, 0, 0);
					finish_ranges(fr->ranges, fr->nranges);
					free(nodes);
					free(fr->ranges);
					free(fr->old);
					fr->ranges = NULL;
					fr->old = NULL;
					fr->nranges = 0;
					fr->nold = fr->capold = 0;
				}
			}
		}
	}
}
