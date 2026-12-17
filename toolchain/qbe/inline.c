#include "all.h"
#include <string.h>

extern int qbe_code16;
extern int qbe_kernel_cmodel;

/* cproc-linux: small-function inliner.
 *
 * cproc emits static inline and file-local helper functions as ordinary
 * out-of-line functions.  This pass runs after all functions of one input
 * have been parsed and before the QBE optimization pipeline.  It clones
 * straight-line local functions (< 80 instructions, no branches or
 * phis) into their call sites, then drops local functions that are no
 * longer referenced.  Inlining happens on the parsed IL, so the normal
 * QBE passes (slot promotion, SSA, GVN, etc.) optimize the combined
 * body afterwards.
 */

enum {
	INLINE_MAX_INS = 400,
	INLINE_MAX_BLK = 80,
	/* a function with a single call site in the input unit is not
	 * duplicated by inlining, so it is worth inlining even when it is
	 * large; this is the classic "called once" heuristic and is what
	 * makes constant arguments of local helpers visible to the
	 * optimizer. */
	INLINE_ONE_INS = 400,
	INLINE_ONE_BLK = 80,
	INLINE_MAX_EXTRA = 8192,
	INLINE_MULTI_INS = 80,
	INLINE_MULTI_BLK = 16,
};

/* Ops that have no side effects and cannot raise a machine exception, so
 * an unused result can simply be dropped.  Divisions are excluded. */
static int
presimpl_pure(int op)
{
	if (isalloc(op))
		return 1;
	if (op >= Oadd && op <= Oshl)
		return op != Odiv && op != Orem && op != Oudiv && op != Ourem;
	if (op >= Oceqw && op <= Ocuod)
		return 1;
	if (op >= Oextsb && op <= Ocast)
		return 1;
	if (op == Ocopy)
		return 1;
	return 0;
}

static int
presimpl_consttruth(Fn *fn, Ref r, int *truth)
{
	Con *c;

	if (rtype(r) != RCon || r.val >= (uint)fn->ncon)
		return 0;
	c = &fn->con[r.val];
	if (c->type != CBits)
		return 0;
	*truth = (uint32_t)c->bits.i != 0;
	return 1;
}

/* Width in bytes written by an integer store, 0 when the instruction does
 * not carry an integer constant that a load may recover. */
static int
presimpl_storewidth(int op)
{
	switch (op) {
	case Ostoreb: return 1;
	case Ostoreh: return 2;
	case Ostorew: return 4;
	case Ostorel: return 8;
	default: return 0;
	}
}

/* Width in bytes read by an integer load, 0 for a non-integer load.  A
 * constant stored at one width may only be forwarded to a load of the same
 * width: a narrower load truncates and a wider one reads bytes the store
 * did not write. */
static int
presimpl_loadwidth(Ins *i)
{
	switch (i->op) {
	case Oloadsb:
	case Oloadub: return 1;
	case Oloadsh:
	case Oloaduh: return 2;
	case Oloadsw:
	case Oloaduw: return 4;
	case Oload: return i->cls == Kw ? 4 : i->cls == Kl ? 8 : 0;
	default: return 0;
	}
}

/* Constant a store puts in memory, truncated to the stored width so that a
 * later load of that width reads the same bits. */
static Ref
presimpl_storeval(Fn *fn, Ref v, int w)
{
	Con c;
	int64_t x;

	if (w <= 0 || rtype(v) != RCon || v.val >= (uint)fn->ncon)
		return R;
	if (fn->con[v.val].type != CBits)
		return R;
	x = fn->con[v.val].bits.i;
	switch (w) {
	case 1: x = (uint8_t)x; break;
	case 2: x = (uint16_t)x; break;
	case 4: x = (uint32_t)x; break;
	default: break;
	}
	if (x == fn->con[v.val].bits.i)
		return v;
	c = fn->con[v.val];
	c.bits.i = x;
	return newcon(&c, fn);
}

/* Constant a load of width w recovers from a stored constant.  Only an
 * exact-width integer load is forwarded; sign-extending loads extend the
 * stored bits. */
static Ref
presimpl_loadval(Fn *fn, Ref v, int w, Ins *ld)
{
	Con c;
	int64_t x;

	if (w <= 0 || presimpl_loadwidth(ld) != w)
		return R;
	if (rtype(v) != RCon || v.val >= (uint)fn->ncon)
		return R;
	if (fn->con[v.val].type != CBits)
		return R;
	x = fn->con[v.val].bits.i;
	switch (ld->op) {
	case Oloadsb: x = (int8_t)x; break;
	case Oloadub: x = (uint8_t)x; break;
	case Oloadsh: x = (int16_t)x; break;
	case Oloaduh: x = (uint16_t)x; break;
	case Oloadsw: x = (int32_t)x; break;
	case Oloaduw: x = (uint32_t)x; break;
	case Oload: x = ld->cls == Kw ? (uint32_t)x : x; break;
	default: return R;
	}
	if (x == fn->con[v.val].bits.i)
		return v;
	c = fn->con[v.val];
	c.bits.i = x;
	return newcon(&c, fn);
}

/* May this instruction write memory that a tracked slot could alias?  Plain
 * stores are handled separately; anything that is not a known pure
 * operation is conservatively treated as a clobber. */
static int
presimpl_memclob(int op)
{
	if (op >= NPubOp)
		return 1;
	if (op == Ocall || op == Obarrier || op == Ovastart)
		return 1;
	if (isload(op) || op == Ocopy || op == Odbgloc)
		return 0;
	if (ispar(op) || isarg(op))
		return 0;
	return !presimpl_pure(op);
}

static void
presimpl_phi_drop(Blk *blk, Blk *pred)
{
	Phi *p;
	uint k;

	for (p = blk->phi; p; p = p->link) {
		for (k = 0; k < p->narg; k++) {
			if (p->blk[k] == pred) {
				p->narg--;
				p->arg[k] = p->arg[p->narg];
				p->blk[k] = p->blk[p->narg];
				break;
			}
		}
	}
}

/* Lightweight pre-inline cleanup of parsed (non-SSA) IL.
 *
 * cproc lowers constant `if (0)` / `switch (sizeof(...))` macros to
 * ordinary blocks and comparison instructions; QBE only folds those
 * later in GVN.  Before inlining, such dead blocks, constant branch
 * chains and dead pure ops inflate the block/instruction counts and
 * make small always_inline helpers look huge (e.g. get_current/percpu/
 * atomic helpers).  Fold constant conditions, redirect those branches,
 * drop unreachable blocks, fix phis, and eliminate unused pure ops. */
static void
presimpl(Fn *fn)
{
	static uint pgen;
	Blk *b, *s, *next, *first, **tail;
	Phi *p;
	Ins *i;
	Ref *cval;
	uint *ndef;
	Blk **defblk;
	uchar *alloct;
	uint *use;
	uint nblk, t, gen, nreach, k, w, bi;
	Blk **queue;
	int truth, changed;

	if (!fn->start)
		return;
	fillcfg(fn);
	filldom(fn);
	nblk = fn->nblk;
	cval = emalloc(fn->ntmp * sizeof cval[0]);
	ndef = emalloc(fn->ntmp * sizeof ndef[0]);
	defblk = emalloc(fn->ntmp * sizeof defblk[0]);
	alloct = emalloc(fn->ntmp);
	memset(ndef, 0, fn->ntmp * sizeof ndef[0]);
	memset(alloct, 0, fn->ntmp);
	for (t = 0; t < (uint)fn->ntmp; t++)
		cval[t] = R, defblk[t] = NULL;
	/* Pre-scan definitions, including phis, so that only single-def
	 * temporaries are tracked; QBE also accepts non-SSA input. */
	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link)
			if (rtype(p->to) == RTmp && p->to.val >= Tmp0 &&
			    p->to.val < (uint)fn->ntmp)
				ndef[p->to.val]++;
		for (i = b->ins; i < &b->ins[b->nins]; i++)
			if (rtype(i->to) == RTmp && i->to.val >= Tmp0 &&
			    i->to.val < (uint)fn->ntmp) {
				ndef[i->to.val]++;
				defblk[i->to.val] = b;
				if (isalloc(i->op))
					alloct[i->to.val] = 1;
			}
	}
	for (bi = 0; bi < nblk; bi++) {
		Ref *slotval;
		int *slotw;
		uint *slottouch, nslottouch;
		uint k2, s;
		int isbase;

		/* Forward a constant stored into a local slot to the loads
		 * in the same block (cproc emits alloc/store/load for
		 * parameter copies and for loop variables).  Only direct,
		 * single-definition alloc results are tracked, and every
		 * store is an alias barrier: a store through any pointer may
		 * overwrite any tracked slot, so all entries are dropped.
		 * Calls, blits, variadic setup and inline-assembly memory
		 * operations clobber memory as well. */
		slotval = emalloc(fn->ntmp * sizeof slotval[0]);
		slotw = emalloc(fn->ntmp * sizeof slotw[0]);
		slottouch = emalloc(fn->ntmp * sizeof slottouch[0]);
		for (t = 0; t < (uint)fn->ntmp; t++) {
			slotval[t] = R;
			slotw[t] = 0;
		}
		nslottouch = 0;
		b = fn->rpo[bi];
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			Ref v;
			int has, ws;

			/* A tracked base redefined by anything other than its
			 * own alloc no longer denotes the tracked object. */
			if (rtype(i->to) == RTmp && i->to.val < (uint)fn->ntmp &&
			    slotw[i->to.val] && !isalloc(i->op)) {
				slotval[i->to.val] = R;
				slotw[i->to.val] = 0;
			}
			/* Any use of a tracked base other than as the
			 * address of a load or store lets the address escape:
			 * something else may write through it. */
			for (k2 = 0; k2 < 2; k2++) {
				if (rtype(i->arg[k2]) != RTmp ||
				    i->arg[k2].val >= (uint)fn->ntmp)
					continue;
				s = i->arg[k2].val;
				if (!slotw[s])
					continue;
				isbase = (k2 == 0 && isload(i->op)) ||
				         (k2 == 1 && isstore(i->op));
				if (!isbase) {
					slotval[s] = R;
					slotw[s] = 0;
				}
			}
			if (isalloc(i->op)) {
				if (rtype(i->to) == RTmp &&
				    i->to.val < (uint)fn->ntmp) {
					slotval[i->to.val] = R;
					slotw[i->to.val] = 0;
				}
				continue;
			}
			if (isstore(i->op)) {
				ws = presimpl_storewidth(i->op);
				/* the store may alias every tracked slot */
				for (k2 = 0; k2 < nslottouch; k2++) {
					slotval[slottouch[k2]] = R;
					slotw[slottouch[k2]] = 0;
				}
				nslottouch = 0;
				if (ws > 0 && rtype(i->arg[1]) == RTmp &&
				    (s = i->arg[1].val) < (uint)fn->ntmp &&
				    alloct[s] && ndef[s] == 1 && defblk[s] == b) {
					v = R;
					if (rtype(i->arg[0]) == RCon)
						v = i->arg[0];
					else if (rtype(i->arg[0]) == RTmp &&
					         i->arg[0].val >= Tmp0 &&
					         i->arg[0].val < (uint)fn->ntmp &&
					         ndef[i->arg[0].val] == 1)
						v = cval[i->arg[0].val];
					v = presimpl_storeval(fn, v, ws);
					if (!req(v, R)) {
						slotval[s] = v;
						slotw[s] = ws;
						slottouch[nslottouch++] = s;
					}
				}
				continue;
			}
			if (isload(i->op) && !i->vol &&
			    rtype(i->arg[0]) == RTmp &&
			    (s = i->arg[0].val) < (uint)fn->ntmp &&
			    defblk[s] == b && slotw[s] &&
			    rtype(i->to) == RTmp && i->to.val >= Tmp0 &&
			    i->to.val < (uint)fn->ntmp)
				cval[i->to.val] = presimpl_loadval(fn, slotval[s],
				                                   slotw[s], i);
			else if (rtype(i->to) == RTmp && i->to.val >= Tmp0 &&
			         i->to.val < (uint)fn->ntmp)
				cval[i->to.val] = R;

			if (i->op == Ocall || i->op == Obarrier || i->vol ||
			    presimpl_memclob(i->op)) {
				for (k2 = 0; k2 < nslottouch; k2++) {
					slotval[slottouch[k2]] = R;
					slotw[slottouch[k2]] = 0;
				}
				nslottouch = 0;
			}

			if (rtype(i->to) != RTmp || i->to.val < Tmp0 ||
			    i->to.val >= (uint)fn->ntmp)
				continue;
			t = i->to.val;
			if (ndef[t] != 1)
				continue;
			has = 0;
			v = foldref(fn, i);
			if (!req(v, R))
				has = 1;
			else if (i->op == Ocopy && rtype(i->arg[0]) == RCon) {
				v = i->arg[0];
				has = 1;
			} else if (i->op == Ocopy && rtype(i->arg[0]) == RTmp &&
			           i->arg[0].val >= Tmp0 &&
			           i->arg[0].val < (uint)fn->ntmp &&
			           ndef[i->arg[0].val] == 1 &&
			           defblk[i->arg[0].val] &&
			           dom(defblk[i->arg[0].val], b)) {
				v = cval[i->arg[0].val];
				has = !req(v, R);
			} else if (req(cval[t], R))
				has = 0;
			else {
				v = cval[t];
				has = 1;
			}
			cval[t] = has ? v : R;
		}
		free(slotval);
		free(slotw);
		free(slottouch);
		/* Fold constant conditional jumps. */
		if (b->jmp.type == Jjnz && b->s1 && b->s2) {
			Ref r = b->jmp.arg;
			Blk *taken, *dead;
			int ok = 0;
			if (presimpl_consttruth(fn, r, &truth))
				ok = 1;
			else if (rtype(r) == RTmp && r.val >= Tmp0 &&
			         r.val < (uint)fn->ntmp && ndef[r.val] == 1 &&
			         defblk[r.val] && dom(defblk[r.val], b) &&
			         presimpl_consttruth(fn, cval[r.val], &truth))
				ok = 1;
			if (ok) {
				taken = truth ? b->s1 : b->s2;
				dead = truth ? b->s2 : b->s1;
				if (dead != taken)
					presimpl_phi_drop(dead, b);
				b->jmp.type = Jjmp;
				b->jmp.arg = R;
				b->s1 = taken;
				b->s2 = NULL;
			}
		}
	}
	free(cval);
	free(ndef);
	free(defblk);
	free(alloct);

	/* Reachability from entry, preserving original block order. */
	if (++pgen == 0) {
		for (b = fn->start; b; b = b->link)
			b->visit = 0;
		pgen = 1;
	}
	gen = pgen;
	queue = emalloc(nblk * sizeof queue[0]);
	nreach = 0;
	fn->start->visit = gen;
	queue[nreach++] = fn->start;
	for (t = 0; t < nreach; t++) {
		b = queue[t];
		for (k = 0; k < 2; k++) {
			s = k ? b->s2 : b->s1;
			if (s && s->visit != gen) {
				s->visit = gen;
				queue[nreach++] = s;
			}
		}
	}
	free(queue);

	/* Drop phi arguments coming from unreachable blocks. */
	for (b = fn->start; b; b = b->link) {
		if (b->visit != gen)
			continue;
		for (p = b->phi; p; p = p->link) {
			w = 0;
			for (k = 0; k < p->narg; k++) {
				s = p->blk[k];
				if (s && s->visit == gen &&
				    (s->s1 == b || s->s2 == b)) {
					p->arg[w] = p->arg[k];
					p->blk[w] = s;
					w++;
				}
			}
			p->narg = w;
		}
	}

	/* Rebuild the block list, dropping unreachable blocks. */
	first = NULL;
	tail = &first;
	nreach = 0;
	for (b = fn->start; b; b = next) {
		next = b->link;
		if (b->visit == gen) {
			*tail = b;
			tail = &b->link;
			nreach++;
		}
		b->visit = 0;
	}
	*tail = NULL;
	fn->start = first;
	fn->nblk = nreach;

	/* Merge straight-line empty chains (e.g. the folded switch dispatch
	 * blocks) so block counts reflect actual control flow. */
	fillcfg(fn);
	simplcfg(fn);

	/* Dead pure-op elimination (useful before inline cost analysis). */
	use = emalloc(fn->ntmp * sizeof use[0]);
	for (t = 0; t < (uint)fn->ntmp; t++)
		use[t] = 0;
	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link)
			for (k = 0; k < p->narg; k++)
				if (rtype(p->arg[k]) == RTmp &&
				    p->arg[k].val >= Tmp0 &&
				    p->arg[k].val < (uint)fn->ntmp)
					use[p->arg[k].val]++;
		for (i = b->ins; i < &b->ins[b->nins]; i++)
			for (k = 0; k < 2; k++)
				if (rtype(i->arg[k]) == RTmp &&
				    i->arg[k].val >= Tmp0 &&
				    i->arg[k].val < (uint)fn->ntmp)
					use[i->arg[k].val]++;
		if (rtype(b->jmp.arg) == RTmp &&
		    b->jmp.arg.val >= Tmp0 &&
		    b->jmp.arg.val < (uint)fn->ntmp)
			use[b->jmp.arg.val]++;
	}
	if (rtype(fn->retr) == RTmp && fn->retr.val >= Tmp0 &&
	    fn->retr.val < (uint)fn->ntmp)
		use[fn->retr.val]++;
	do {
		changed = 0;
		for (b = fn->start; b; b = b->link) {
			w = 0;
			for (k = 0; k < b->nins; k++) {
				i = &b->ins[k];
				if (rtype(i->to) == RTmp &&
				    i->to.val >= Tmp0 &&
				    i->to.val < (uint)fn->ntmp &&
				    use[i->to.val] == 0 &&
				    presimpl_pure(i->op)) {
					for (t = 0; t < 2; t++) {
						Ref a = i->arg[t];
						if (rtype(a) == RTmp &&
						    a.val >= Tmp0 &&
						    a.val < (uint)fn->ntmp)
							use[a.val]--;
					}
					changed = 1;
					continue;
				}
				b->ins[w++] = *i;
			}
			b->nins = w;
		}
	} while (changed);
	free(use);

	/* Drop any blocks made empty by dead-op elimination. */
	simplcfg(fn);
}

struct cand {
	int ok;
	int nblk;
	int nin;
	int cost;
	int ncall;
	int npar;
	int retjmp;
	int inlattr;
};

struct fmap {
	Fn **fns;
	int n;
	int *tab;
	int mask;
};

static char **extrefs;
static int nextref, capextrefs;

void
qbe_inline_reset(void)
{
	nextref = 0;
	free(extrefs);
	extrefs = 0;
	capextrefs = 0;
}

void
qbe_inline_ref(const char *name)
{
	if (!name)
		return;
	if (nextref >= capextrefs) {
		capextrefs = capextrefs ? capextrefs * 2 : 32;
		extrefs = realloc(extrefs, capextrefs * sizeof(extrefs[0]));
		if (!extrefs)
			die("out of memory");
	}
	extrefs[nextref++] = (char *)name;
}

static uint32_t
strhashn(const char *s, size_t n)
{
	uint32_t h;
	size_t i;

	h = 0;
	for (i = 0; i < n; i++)
		h = (uchar)s[i] + 17 * h;
	return h;
}

static void
fmap_init(struct fmap *m, Fn **fns, int n)
{
	int cap, i;
	uint32_t h;

	m->fns = fns;
	m->n = n;
	cap = 16;
	while (cap < 2 * n + 8)
		cap *= 2;
	m->mask = cap - 1;
	m->tab = emalloc(cap * sizeof(m->tab[0]));
	for (i = 0; i < cap; i++)
		m->tab[i] = -1;
	for (i = 0; i < n; i++) {
		h = strhashn(fns[i]->name, strlen(fns[i]->name));
		h &= (uint32_t)m->mask;
		while (m->tab[h] != -1)
			h = (h + 1) & (uint32_t)m->mask;
		m->tab[h] = i;
	}
}

static void
fmap_free(struct fmap *m)
{
	free(m->tab);
	m->tab = 0;
}

static int
fmap_findn(struct fmap *m, const char *s, size_t n)
{
	uint32_t h;
	int i;

	h = strhashn(s, n) & (uint32_t)m->mask;
	while ((i = m->tab[h]) != -1) {
		if (strlen(m->fns[i]->name) == n &&
		    memcmp(m->fns[i]->name, s, n) == 0)
			return i;
		h = (h + 1) & (uint32_t)m->mask;
	}
	return -1;
}

static int
fmap_find(struct fmap *m, const char *s)
{
	return fmap_findn(m, s, strlen(s));
}

static int
retcls(int jt)
{
	switch (jt) {
	case Jretw:
	case Jretsb:
	case Jretub:
	case Jretsh:
	case Jretuh:
		return Kw;
	case Jretl:
		return Kl;
	case Jrets:
		return Ks;
	case Jretd:
		return Kd;
	default:
		return -1;
	}
}

static int
refok(Fn *fn, Ref r)
{
	if (req(r, R))
		return 1;
	switch (rtype(r)) {
	case RTmp:
		return r.val >= Tmp0 && r.val < (uint)fn->ntmp;
	case RCon:
		return r.val < (uint)fn->ncon;
	case RType:
	case RInt:
		return 1;
	default:
		return 0;
	}
}

static int
analyze(Fn *fn, struct cand *c)
{
	Blk *b;
	Phi *p;
	Ins *i;
	uint j, k;
	int npar, nin, cost, t, cl, ok, nblk;
	int retj;
	const char *nm;
	uchar *isalloc;

	memset(c, 0, sizeof *c);
	if (fn->vararg || fn->retty >= 0)
		return 0;
	if (fn->lnk.inlattr == InlNo)
		return 0;
	if (fn->lnk.export || fn->lnk.weak || fn->lnk.hidden ||
	    fn->lnk.used || fn->lnk.sec || fn->lnk.thread || fn->lnk.common)
		return 0;
	if (!fn->start)
		return 0;

	for (t = Tmp0; t < fn->ntmp; t++) {
		cl = fn->tmp[t].cls;
		if (cl < Kw || cl > Kd)
			return 0;
	}

	npar = 0;
	for (j = 0; j < fn->start->nins; j++) {
		i = &fn->start->ins[j];
		if (!ispar(i->op))
			break;
		if (i->op != Opar && i->op != Oparc)
			return 0;
		/* A by-value aggregate argument is passed by reference to
		 * a copy the calling convention makes.  Inlining binds the
		 * callee's parameter to the caller's object, so a store to
		 * the parameter would mutate the caller's value; refuse
		 * these callees instead of materializing a private copy. */
		if (i->op == Oparc)
			return 0;
		if (rtype(i->to) != RTmp || i->to.val < Tmp0)
			return 0;
		cl = fn->tmp[i->to.val].cls;
		if (cl < Kw || cl > Kd || i->cls != cl)
			return 0;
		npar++;
	}

	nblk = 0;
	for (b = fn->start; b; b = b->link)
		nblk++;
	if (nblk > INLINE_MAX_BLK)
		return 0;
	if (fn->start->phi)
		return 0;

	nin = 0;
	cost = 0;
	ok = 1;
	retj = -1;
	isalloc = emalloc(fn->ntmp);
	for (b = fn->start; b && ok; b = b->link) {
		for (p = b->phi; p; p = p->link) {
			if (rtype(p->to) != RTmp || p->to.val < Tmp0 ||
			    p->to.val >= (uint)fn->ntmp) {
				ok = 0;
				break;
			}
			cl = fn->tmp[p->to.val].cls;
			if (cl < Kw || cl > Kd) {
				ok = 0;
				break;
			}
			for (k = 0; k < p->narg; k++)
				if (!refok(fn, p->arg[k])) {
					ok = 0;
					break;
				}
			nin++;
			cost++;
		}
		if (!ok)
			break;
		for (j = 0; j < b->nins; j++) {
			i = &b->ins[j];
			nin++;
			if (i->op >= NPubOp && !ispar(i->op) &&
			    !isarg(i->op) && i->op != Ocall) {
				ok = 0;
				break;
			}
			if (ispar(i->op)) {
				if (b != fn->start || j >= (uint)npar) {
					ok = 0;
					break;
				}
			}
			if (i->op == Ovastart || i->op == Ovaarg) {
				ok = 0;
				break;
			}
			/* These read the current machine frame/stack/flags at
			 * the point of execution; inlining changes their
			 * observable value. */
			if (i->op == Oretaddr || i->op == Oframeaddr ||
			    i->op == Ogetrsp || i->op == Oflagsread) {
				ok = 0;
				break;
			}
			if (isalloc(i->op)) {
				if (b != fn->start ||
				    rtype(i->arg[0]) != RCon ||
				    i->arg[0].val == 0 ||
				    i->arg[0].val >= (uint)fn->ncon ||
				    fn->con[i->arg[0].val].type != CBits) {
					ok = 0;
					break;
				}
				if (rtype(i->to) == RTmp &&
				    i->to.val >= Tmp0 && i->to.val < (uint)fn->ntmp)
					isalloc[i->to.val] = 1;
			}
			if (!ispar(i->op) && !isalloc(i->op) && i->op != Oarg) {
				if (i->op == Obarrier)
					; /* emits no code */
				else if (i->op == Ocall)
					cost += 4;
				else if (isstore(i->op)) {
					if (!(rtype(i->arg[1]) == RTmp &&
					      i->arg[1].val < (uint)fn->ntmp &&
					      isalloc[i->arg[1].val]))
						cost++;
				} else if (isload(i->op)) {
					if (!(rtype(i->arg[0]) == RTmp &&
					      i->arg[0].val < (uint)fn->ntmp &&
					      isalloc[i->arg[0].val]))
						cost++;
				} else
					cost++;
			}
			if (isarg(i->op) && i->op != Oarg && i->op != Oargc) {
				ok = 0;
				break;
			}
			if (i->op == Oarg || i->op == Oargc) {
				if (i->op == Oarg && !req(i->arg[1], R)) {
					ok = 0;
					break;
				}
				if (j + 1 >= b->nins ||
				    (b->ins[j+1].op != Oarg &&
				     b->ins[j+1].op != Oargc &&
				     b->ins[j+1].op != Ocall)) {
					ok = 0;
					break;
				}
			}
			if (i->op == Ocall) {
				if (!req(i->arg[1], R) &&
				    rtype(i->arg[1]) != RType) {
					ok = 0;
					break;
				}
				if (rtype(i->arg[0]) == RCon &&
				    i->arg[0].val < (uint)fn->ncon) {
					Con *co = &fn->con[i->arg[0].val];
					if (co->type == CAddr) {
						nm = str(co->sym.id);
						if (strcmp(nm, fn->name) == 0) {
							ok = 0;
							break;
						}
					}
				}
			}
			if (!refok(fn, i->to) ||
			    !refok(fn, i->arg[0]) ||
			    !refok(fn, i->arg[1])) {
				ok = 0;
				break;
			}
		}
		if (!ok)
			break;
		switch (b->jmp.type) {
		case Jjmp:
			if (!b->s1 || b->s2 || !req(b->jmp.arg, R)) {
				ok = 0;
				break;
			}
			break;
		case Jjnz:
			if (!b->s1 || !b->s2 || req(b->jmp.arg, R) ||
			    !refok(fn, b->jmp.arg)) {
				ok = 0;
				break;
			}
			break;
		case Jret0:
			if (!req(b->jmp.arg, R) || b->s1 || b->s2) {
				ok = 0;
				break;
			}
			if (retj == -1)
				retj = Jret0;
			else if (retj != Jret0) {
				ok = 0;
				break;
			}
			break;
		default:
			if (!isret(b->jmp.type) ||
			    req(b->jmp.arg, R) ||
			    retcls(b->jmp.type) < 0 ||
			    !refok(fn, b->jmp.arg) ||
			    b->s1 || b->s2) {
				ok = 0;
				break;
			}
			if (retj == -1)
				retj = b->jmp.type;
			else if (retj != b->jmp.type) {
				ok = 0;
				break;
			}
			break;
		}
	}
	free(isalloc);
	if (!ok || retj < 0 || nin > INLINE_MAX_INS)
		return 0;
	c->ok = 1;
	c->nin = nin;
	c->nblk = nblk;
	c->nblk = nblk;
	c->cost = cost;
	c->npar = npar;
	c->retjmp = retj;
	c->inlattr = fn->lnk.inlattr;
	return 1;
}

static Ref
mapref(Fn *caller, Fn *callee, Ref *tmap, Ref r)
{
	if (req(r, R))
		return R;
	switch (rtype(r)) {
	case RTmp:
		if (r.val < Tmp0 || r.val >= (uint)callee->ntmp)
			die("inline: bad temp ref");
		return tmap[r.val];
	case RCon:
		if (r.val == 0)
			return CON(0);
		if (r.val >= (uint)callee->ncon)
			die("inline: bad const ref");
		return newcon(&callee->con[r.val], caller);
	case RType:
	case RInt:
		return r;
	default:
		die("inline: unsupported ref");
	}
	return R;
}

static void
insadd(Ins **arr, uint *n, uint *cap, Ins x)
{
	if (*n >= *cap) {
		*cap = *cap ? *cap * 2 : 32;
		*arr = realloc(*arr, *cap * sizeof(**arr));
		if (!*arr)
			die("out of memory");
	}
	(*arr)[(*n)++] = x;
}

static int
bmap_find(Blk **blks, int n, Blk *b)
{
	int i;

	for (i = 0; i < n; i++)
		if (blks[i] == b)
			return i;
	die("inline: unknown block");
	return -1;
}

static uint inline_seq;

static void
blkappend(Blk *b, Ins x)
{
	uint n;

	n = b->nins;
	vgrow(&b->ins, n + 1);
	b->ins[n] = x;
	b->nins = n + 1;
}

static int
try_inline(Fn *caller, Fn *callee, Blk *b, uint arg_idx, uint call_idx,
           int npar, int retjmp, int *addedp)
{
	Ins *i, *par, *ai;
	Ref *tmap;
	Ins *allocs = 0, *body = 0;
	uint nalloc = 0, capalloc = 0, nbody = 0, capbody = 0;
	uint j, k, n, startpos, tail;
	Blk *cb, *sb, *cont, **cblks, **nbmap, **retblks;
	Phi *p, *np, *rp, **plink;
	Ref call_to, rv, *retvals;
	int call_cls, t, cl, ncb, ci, ok, nret;
	uint seq;
	Ins cp;

	if ((int)(call_idx - arg_idx) != npar)
		return 0;
	for (j = 0; j < (uint)npar; j++) {
		par = &callee->start->ins[j];
		ai = &b->ins[arg_idx + j];
		if (par->op == Oparc) {
			if (ai->op != Oargc || ai->cls != par->cls)
				return 0;
			if (!req(ai->arg[0], par->arg[0]) ||
			    rtype(ai->arg[1]) != RTmp ||
			    ai->arg[1].val < Tmp0 ||
			    ai->arg[1].val >= (uint)caller->ntmp)
				return 0;
			continue;
		}
		if (ai->op != Oarg || ai->cls != par->cls)
			return 0;
		if (rtype(ai->arg[0]) == RTmp) {
			if (ai->arg[0].val < Tmp0 ||
			    ai->arg[0].val >= (uint)caller->ntmp)
				return 0;
			cl = caller->tmp[ai->arg[0].val].cls;
			if (cl != par->cls &&
			    !(par->cls == Kw && cl == Kl))
				return 0;
		}
	}
	call_to = b->ins[call_idx].to;
	call_cls = b->ins[call_idx].cls;
	if (retjmp == Jret0) {
		if (!req(call_to, R))
			return 0;
	} else {
		int rc = retcls(retjmp);
		if (rc < 0)
			return 0;
		if (!req(call_to, R)) {
			if (call_cls != rc)
				return 0;
			if (rtype(call_to) != RTmp || call_to.val < Tmp0)
				return 0;
		}
	}

	tmap = emalloc(callee->ntmp * sizeof(tmap[0]));
	for (t = 0; t < callee->ntmp; t++)
		tmap[t] = R;
	for (t = Tmp0; t < callee->ntmp; t++) {
		cl = callee->tmp[t].cls;
		tmap[t] = newtmp("inl", cl, caller);
	}

	ncb = 0;
	for (cb = callee->start; cb; cb = cb->link)
		ncb++;
	cblks = emalloc(ncb * sizeof(cblks[0]));
	nbmap = emalloc(ncb * sizeof(nbmap[0]));
	retblks = emalloc(ncb * sizeof(retblks[0]));
	retvals = emalloc(ncb * sizeof(retvals[0]));
	nret = 0;
	seq = ++inline_seq;
	ci = 0;
	for (cb = callee->start; cb; cb = cb->link, ci++)
		cblks[ci] = cb;
	for (ci = 0; ci < ncb; ci++) {
		nbmap[ci] = newblk();
		nbmap[ci]->name = strf(PFn, "%s.inl%u", cblks[ci]->name, seq);
	}
	cont = newblk();
	cont->name = strf(PFn, "inlcont.%u", seq);
	ok = 1;
	for (ci = 0; ci < ncb && ok; ci++) {
		cb = cblks[ci];
		for (p = cb->phi; p; p = p->link) {
			np = alloc(sizeof *np);
			np->to = mapref(caller, callee, tmap, p->to);
			np->cls = p->cls;
			np->visit = 0;
			np->narg = p->narg;
			np->arg = vnew(p->narg, sizeof np->arg[0], PFn);
			np->blk = vnew(p->narg, sizeof np->blk[0], PFn);
			for (k = 0; k < p->narg; k++) {
				np->arg[k] = mapref(caller, callee, tmap, p->arg[k]);
				np->blk[k] = nbmap[bmap_find(cblks, ncb, p->blk[k])];
			}
			np->link = NULL;
			plink = &nbmap[ci]->phi;
			while (*plink)
				plink = &(*plink)->link;
			*plink = np;
		}
		nbody = 0;
		if (cb == callee->start) {
			for (j = 0; j < (uint)npar; j++) {
				par = &callee->start->ins[j];
				ai = &b->ins[arg_idx + j];
				cp = (Ins){
					.op = Ocopy,
					.cls = par->cls,
					.to = tmap[par->to.val],
					.arg = {par->op == Oparc
						? ai->arg[1] : ai->arg[0], R},
					.vol = 0,
				};
				insadd(&body, &nbody, &capbody, cp);
			}
		}
		for (j = 0; j < cb->nins; j++) {
			i = &cb->ins[j];
			if (cb == callee->start && j < (uint)npar)
				continue;
			if (isalloc(i->op)) {
				Ins na;
				na = *i;
				na.to = mapref(caller, callee, tmap, i->to);
				na.arg[0] = mapref(caller, callee, tmap, i->arg[0]);
				na.arg[1] = mapref(caller, callee, tmap, i->arg[1]);
				na.vol = 0;
				insadd(&allocs, &nalloc, &capalloc, na);
				continue;
			}
			Ins ni;
			ni = *i;
			ni.to = mapref(caller, callee, tmap, i->to);
			ni.arg[0] = mapref(caller, callee, tmap, i->arg[0]);
			ni.arg[1] = mapref(caller, callee, tmap, i->arg[1]);
			insadd(&body, &nbody, &capbody, ni);
		}
		nbmap[ci]->jmp.type = Jjmp;
		nbmap[ci]->jmp.arg = R;
		nbmap[ci]->s1 = cont;
		nbmap[ci]->s2 = NULL;
		if (isret(cb->jmp.type)) {
			if (cb->jmp.type != Jret0 && !req(call_to, R)) {
				rv = mapref(caller, callee, tmap, cb->jmp.arg);
				retblks[nret] = nbmap[ci];
				retvals[nret] = rv;
				nret++;
			}
		} else if (cb->jmp.type == Jjmp) {
			nbmap[ci]->s1 = nbmap[bmap_find(cblks, ncb, cb->s1)];
		} else if (cb->jmp.type == Jjnz) {
			nbmap[ci]->jmp.type = Jjnz;
			nbmap[ci]->jmp.arg = mapref(caller, callee, tmap, cb->jmp.arg);
			nbmap[ci]->s1 = nbmap[bmap_find(cblks, ncb, cb->s1)];
			nbmap[ci]->s2 = nbmap[bmap_find(cblks, ncb, cb->s2)];
		} else
			ok = 0;
		if (nbody)
			idup(nbmap[ci], body, nbody);
	}
	if (!ok) {
		free(body);
		free(allocs);
		free(tmap);
		free(cblks);
		free(nbmap);
		free(retblks);
		free(retvals);
		return 0;
	}

	if (nret == 1) {
		cp = (Ins){.op = Ocopy, .cls = call_cls,
		           .to = call_to, .arg = {retvals[0], R}, .vol = 0};
		blkappend(retblks[0], cp);
	} else if (nret > 1) {
		rp = alloc(sizeof *rp);
		rp->to = call_to;
		rp->cls = call_cls;
		rp->visit = 0;
		rp->narg = nret;
		rp->arg = vnew(nret, sizeof rp->arg[0], PFn);
		rp->blk = vnew(nret, sizeof rp->blk[0], PFn);
		for (j = 0; j < (uint)nret; j++) {
			rp->arg[j] = retvals[j];
			rp->blk[j] = retblks[j];
		}
		rp->link = NULL;
		rp->link = cont->phi;
		cont->phi = rp;
	}

	sb = caller->start;
	startpos = 0;
	while (startpos < sb->nins && ispar(sb->ins[startpos].op))
		startpos++;
	if (nalloc) {
		n = sb->nins;
		vgrow(&sb->ins, n + nalloc);
		memmove(&sb->ins[startpos + nalloc], &sb->ins[startpos],
		        (n - startpos) * sizeof(Ins));
		memcpy(&sb->ins[startpos], allocs, nalloc * sizeof(Ins));
		sb->nins = n + nalloc;
		if (b == sb && arg_idx >= startpos) {
			arg_idx += nalloc;
			call_idx += nalloc;
		}
	}

	n = b->nins;
	tail = n - (call_idx + 1);
	cont->jmp = b->jmp;
	cont->s1 = b->s1;
	cont->s2 = b->s2;
	if (tail) {
		vgrow(&cont->ins, tail);
		memcpy(cont->ins, &b->ins[call_idx + 1], tail * sizeof(Ins));
		cont->nins = tail;
	}
	{
		Blk *succ[2];
		succ[0] = cont->s1;
		succ[1] = cont->s2;
		for (j = 0; j < 2; j++) {
			if (!succ[j])
				continue;
			if (j == 1 && succ[1] == succ[0])
				continue;
			for (p = succ[j]->phi; p; p = p->link)
				for (k = 0; k < p->narg; k++)
					if (p->blk[k] == b)
						p->blk[k] = cont;
		}
	}
	b->nins = arg_idx;
	b->jmp.type = Jjmp;
	b->jmp.arg = R;
	b->s1 = nbmap[0];
	b->s2 = NULL;
	cont->link = b->link;
	b->link = nbmap[0];
	for (ci = 0; ci < ncb; ci++)
		nbmap[ci]->link = (ci + 1 < ncb) ? nbmap[ci + 1] : cont;

	*addedp = 0;
	for (ci = 0; ci < ncb; ci++)
		*addedp += nbmap[ci]->nins;
	*addedp += nalloc + 1;

	free(body);
	free(allocs);
	free(tmap);
	free(cblks);
	free(nbmap);
	free(retblks);
	free(retvals);
	return 1;
}

static int
count_ins(Fn *fn)
{
	Blk *b;
	int n = 0;

	for (b = fn->start; b; b = b->link)
		n += b->nins;
	return n;
}

static int
inl_allowed(struct cand *c)
{
	if (qbe_code16)
		return !(c->ncall > 1 && c->cost > 8);
	if (c->ncall <= 1)
		return c->nin <= INLINE_ONE_INS && c->nblk <= INLINE_ONE_BLK;
	if (c->nin > INLINE_MULTI_INS || c->nblk > INLINE_MULTI_BLK)
		return 0;
	switch (c->inlattr) {
	case InlAlways:
		return c->cost <= 64;
	case InlPlain:
		return c->cost <= 8;
	default:
		return c->cost <= 8;
	}
}

static void
inline_caller(Fn *caller, struct fmap *m, struct cand *cands)
{
	Blk *b;
	Ins *in;
	uint idx, as, k;
	int extra = 0, ci, cins, added, restart;
	Con *co;

	do {
		restart = 0;
		for (b = caller->start; b && !restart; b = b->link) {
			idx = 0;
			while (idx < b->nins) {
				in = &b->ins[idx];
				if (in->op == Ocall) {
					as = idx;
					while (as > 0 && isarg(b->ins[as-1].op))
						as--;
					for (k = as; k < idx; k++)
						if (b->ins[k].op != Oarg &&
						    b->ins[k].op != Oargc)
							break;
					if (k == idx && !req(in->arg[0], R) &&
					    rtype(in->arg[0]) == RCon &&
					    in->arg[0].val < (uint)caller->ncon) {
						co = &caller->con[in->arg[0].val];
						if (co->type == CAddr && co->sym.type == SGlo) {
							const char *nm = str(co->sym.id);
							ci = fmap_find(m, nm);
							if (ci >= 0 && m->fns[ci] != caller &&
							    m->fns[ci]->dbgfileno == caller->dbgfileno &&
							    cands[ci].ok &&
							    inl_allowed(&cands[ci])) {
								cins = count_ins(m->fns[ci]);
								if (extra + cins + 2 <= INLINE_MAX_EXTRA &&
								    try_inline(caller, m->fns[ci], b,
								               as, idx, cands[ci].npar,
								               cands[ci].retjmp, &added)) {
									extra += added;
									restart = 1;
									break;
								}
							}
						}
					}
				}
				idx++;
			}
		}
	} while (restart);
}

static struct fmap *walkmap;
static uchar *walkkeep;
static void
rawtok(const char *s, size_t n)
{
	int i;

	i = fmap_findn(walkmap, s, n);
	if (i >= 0)
		walkkeep[i] = 1;
}

static void
scanrefs(Fn *fn, struct fmap *m, uchar *keep, int *queue, int *qt)
{
	Blk *b;
	Phi *p;
	Ins *i;
	Ref r;
	uint j;
	Con *co;
	int k;
	const char *nm;

#define SCANREF(x) do { \
		Ref r_ = (x); \
		if (rtype(r_) == RCon && r_.val < (uint)fn->ncon) { \
			co = &fn->con[r_.val]; \
			if (co->type == CAddr) { \
				nm = str(co->sym.id); \
				k = fmap_find(m, nm); \
				if (k >= 0 && !keep[k]) { \
					keep[k] = 1; \
					queue[(*qt)++] = k; \
				} \
			} \
		} \
	} while (0)

	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link)
			for (j = 0; j < p->narg; j++)
				SCANREF(p->arg[j]);
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			r = i->arg[0];
			SCANREF(r);
			r = i->arg[1];
			SCANREF(r);
		}
		r = b->jmp.arg;
		SCANREF(r);
	}
	r = fn->retr;
	SCANREF(r);
#undef SCANREF
}

/* cproc-linux: dead argument elision.
 *
 * GCC's IPA pass replaces the arguments of a call with arbitrary values when
 * the callee (defined in the same translation unit) does not read the
 * corresponding parameter.  Besides saving code this drops address
 * computations, so a reference to a linker-script symbol disappears from an
 * argument that is never examined.  Linux relies on that: with CPU
 * mitigations configured out, alternative.c still calls the no-op stubs
 *
 *     apply_retpolines(__retpoline_sites, __retpoline_sites_end);
 *
 * whose parameter lists are unused, and the stub sections are then not
 * emitted by vmlinux.lds.S.  Pass a zero in place of such an argument; the
 * call ABI is unchanged, only the value is.
 *
 * Only plain scalar parameters (Opar) of non-variadic, non-aggregate-return
 * callees are considered, and only direct calls to a named function in the
 * same input are rewritten.  Argument expressions still run where they have
 * side effects; only the value handed to an unused parameter changes.
 */
struct deada {
	int npar;
	uint *partmp;
	uchar *pdead; /* per parameter: value is never read */
	uchar ok;
};

static void
deadcount(Ref r, Fn *fn, uint *ucount)
{
	if (rtype(r) == RTmp && r.val < (uint)fn->ntmp)
		ucount[r.val]++;
}

/* Count real uses of every temporary.  Definitions (instruction results and
 * parameter slots) are not uses. */
static void
deadscan(Fn *fn, uint *ucount)
{
	Blk *b;
	Phi *p;
	Ins *i;
	uint j;

	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link)
			for (j = 0; j < p->narg; j++)
				deadcount(p->arg[j], fn, ucount);
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (ispar(i->op))
				continue;
			deadcount(i->arg[0], fn, ucount);
			deadcount(i->arg[1], fn, ucount);
		}
		deadcount(b->jmp.arg, fn, ucount);
	}
	deadcount(fn->retr, fn, ucount);
}

/* The single instruction defining temp t, or NULL when it has no
 * instruction definition or more than one.  A phi definition is not an
 * instruction and makes the result ambiguous. */
static Ins *
paramdef(Fn *fn, uint t)
{
	Blk *b;
	Phi *p;
	Ins *i, *d;

	d = NULL;
	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link)
			if (req(p->to, TMP(t)))
				return NULL;
		for (i = b->ins; i < &b->ins[b->nins]; i++)
			if (req(i->to, TMP(t))) {
				if (d)
					return NULL;
				d = i;
			}
	}
	return d;
}

/* Is parameter temp p never read?  cproc spills every parameter into a stack
 * slot on entry, so a parameter that is only stored into a slot that is
 * never read (and never escapes) is unused as well: the store is dead. */
static int
paramunused(Fn *fn, uint p, uint *ucount)
{
	Blk *b;
	Phi *p_;
	Ins *i, *d;
	uint j, s;

	for (b = fn->start; b; b = b->link) {
		for (p_ = b->phi; p_; p_ = p_->link) {
			for (j = 0; j < p_->narg; j++)
				if (req(p_->arg[j], TMP(p)))
					return 0;
		}
		if (req(b->jmp.arg, TMP(p)))
			return 0;
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (ispar(i->op))
				continue;
			if (req(i->arg[0], TMP(p))) {
				/* p spilled into a dead slot?  The slot must
				 * be a local allocation of this function
				 * whose only use is this store; any other
				 * pointer (a parameter, a loaded value) may
				 * point at observable memory. */
				if (!(isstore(i->op) && !i->vol &&
				      rtype(i->arg[1]) == RTmp &&
				      (s = i->arg[1].val) < (uint)fn->ntmp &&
				      ucount[s] == 1 &&
				      (d = paramdef(fn, s)) != NULL &&
				      isalloc(d->op)))
					return 0;
				continue;
			}
			if (req(i->arg[1], TMP(p)))
				return 0;
			if (req(i->to, TMP(p)) && !ispar(i->op))
				return 0;
		}
	}
	if (req(fn->retr, TMP(p)))
		return 0;
	return 1;
}

static void
deadarg(Fn **fns, int nfns, struct fmap *m)
{
	struct deada *da;
	int i, j, k, ci;
	uint as, idx, nargs, *ucount;
	Blk *b;
	Ins *in, *a;
	Fn *fn;
	Con *co, c;

	da = emalloc(nfns * sizeof da[0]);
	memset(da, 0, nfns * sizeof da[0]);
	for (i = 0; i < nfns; i++) {
		fn = fns[i];
		if (!fn->start || fn->vararg || fn->retty >= 0)
			continue;
		for (j = 0; (uint)j < fn->start->nins; j++) {
			in = &fn->start->ins[j];
			if (!ispar(in->op))
				break;
			if (in->op == Opare)
				break;
			if (in->op != Opar || rtype(in->to) != RTmp)
				goto next;
			da[i].npar++;
		}
		da[i].partmp = emalloc(da[i].npar * sizeof da[i].partmp[0]);
		for (j = 0, k = 0; (uint)j < fn->start->nins && k < da[i].npar; j++) {
			in = &fn->start->ins[j];
			if (in->op == Opar)
				da[i].partmp[k++] = in->to.val;
		}
		da[i].pdead = emalloc(da[i].npar ? da[i].npar : 1);
		memset(da[i].pdead, 0, da[i].npar ? da[i].npar : 1);
		ucount = emalloc(fn->ntmp * sizeof ucount[0]);
		memset(ucount, 0, fn->ntmp * sizeof ucount[0]);
		deadscan(fn, ucount);
		for (j = 0; j < da[i].npar; j++)
			da[i].pdead[j] = paramunused(fn, da[i].partmp[j], ucount);
		free(ucount);
		da[i].ok = 1;
	next:;
	}
	for (i = 0; i < nfns; i++) {
		fn = fns[i];
		for (b = fn->start; b; b = b->link) {
			idx = 0;
			while (idx < b->nins) {
				in = &b->ins[idx];
				if (in->op == Ocall &&
				    !req(in->arg[0], R) &&
				    rtype(in->arg[0]) == RCon &&
				    in->arg[0].val < (uint)fn->ncon) {
					co = &fn->con[in->arg[0].val];
					/* SExt only marks "may be defined in
					 * another input"; a direct call still
					 * names the symbol. */
					if (co->type == CAddr &&
					    (co->sym.type == SGlo ||
					     co->sym.type == SExt)) {
						ci = fmap_find(m, str(co->sym.id));
						/* An exported default-visibility
						 * callee may be interposed by
						 * another object, so the
						 * function that actually runs
						 * need not be the one analyzed
						 * here: keep the real argument.
						 * Hidden symbols and kernel
						 * builds (which rely on elision
						 * for apply_retpolines) keep
						 * the old behavior. */
						if (ci >= 0 && ci != i && da[ci].ok &&
						    !fns[ci]->lnk.weak &&
						    (!fns[ci]->lnk.export ||
						     fns[ci]->lnk.hidden ||
						     qbe_kernel_cmodel)) {
							as = idx;
							while (as > 0 &&
							       isarg(b->ins[as-1].op))
								as--;
							nargs = idx - as;
							/* Only plain scalar argument
							 * slots line up with plain
							 * parameters; skip calls with
							 * aggregate/env/vararg markers. */
							for (k = 0; (uint)k < nargs; k++)
								if (b->ins[as + k].op != Oarg)
									break;
							if ((uint)k != nargs)
								goto nextcall;
							for (k = 0; (uint)k < nargs &&
							            k < da[ci].npar; k++) {
								a = &b->ins[as + k];
								if (!da[ci].pdead[k])
									continue;
								memset(&c, 0, sizeof c);
								c.type = CBits;
								c.bits.i = 0;
								c.flt = a->cls == Ks ? 1 :
								        a->cls == Kd ? 2 : 0;
								a->arg[0] = newcon(&c, fn);
							}
						nextcall:;
						}
					}
				}
				idx++;
			}
		}
	}
	for (i = 0; i < nfns; i++) {
		free(da[i].partmp);
		free(da[i].pdead);
	}
	free(da);
}

int
qbe_inline(Fn **fns, int nfns)
{
	struct fmap m;
	struct cand *cands;
	uchar *keep;
	int *queue;
	int i, qt, qh, w, leaf;
	Blk *b;
	Ins *in;

	if (nfns <= 0)
		return nfns;
	for (i = 0; i < nfns; i++)
		presimpl(fns[i]);
	fmap_init(&m, fns, nfns);
	deadarg(fns, nfns, &m);
	cands = emalloc(nfns * sizeof(cands[0]));
	for (i = 0; i < nfns; i++)
		analyze(fns[i], &cands[i]);
	for (i = 0; i < nfns; i++) {
		Fn *fn = fns[i];
		for (b = fn->start; b; b = b->link) {
			for (in = b->ins; in < &b->ins[b->nins]; in++) {
				if (in->op != Ocall || req(in->arg[0], R) ||
				    rtype(in->arg[0]) != RCon ||
				    in->arg[0].val >= (uint)fn->ncon)
					continue;
				Con *co = &fn->con[in->arg[0].val];
				if (co->type == CAddr && co->sym.type == SGlo) {
					const char *nm = str(co->sym.id);
					int ci = fmap_find(&m, nm);
					if (ci >= 0)
						cands[ci].ncall++;
				}
			}
		}
	}
	for (i = 0; i < nfns; i++)
		inline_caller(fns[i], &m, cands);

	for (i = 0; i < nfns; i++) {
		leaf = 1;
		for (b = fns[i]->start; b; b = b->link)
			for (in = b->ins; in < &b->ins[b->nins]; in++)
				if (in->op == Ocall || in->op == Ovastart)
					leaf = 0;
		fns[i]->leaf = leaf;
	}

	keep = emalloc(nfns * sizeof(keep[0]));
	queue = emalloc(nfns * sizeof(queue[0]));
	for (i = 0; i < nfns; i++) {
		Fn *fn = fns[i];
		if (fn->lnk.export || fn->lnk.weak || fn->lnk.hidden ||
		    fn->lnk.used || fn->lnk.sec || fn->lnk.thread ||
		    fn->lnk.common || alias_mentions(fn->name))
			keep[i] = 1;
	}
	for (i = 0; i < nextref; i++) {
		qt = fmap_find(&m, extrefs[i]);
		if (qt >= 0)
			keep[qt] = 1;
	}
	walkmap = &m;
	walkkeep = keep;
	rawasm_walk(rawtok);
	qt = 0;
	for (i = 0; i < nfns; i++)
		if (keep[i])
			queue[qt++] = i;
	qh = 0;
	while (qh < qt) {
		Fn *fn = fns[queue[qh++]];
		scanrefs(fn, &m, keep, queue, &qt);
	}
	w = 0;
	for (i = 0; i < nfns; i++)
		if (keep[i])
			fns[w++] = fns[i];

	free(queue);
	free(keep);
	free(cands);
	fmap_free(&m);
	return w;
}

/* cproc-linux: pre-SSA loop rotation.
 *
 * cproc emits while loops in the classic header-test shape:
 *
 *     H: cond; jnz B, E
 *     B: ...; jmp H
 *     E:
 *
 * This costs an extra unconditional branch per iteration and makes the
 * loop body span two chained TBs under TCG.  Clone the (pure) condition
 * block to a new latch block H2 and redirect the backedge to H2:
 *
 *     H:  cond; jnz B, E      (entry guard)
 *     B:  ...; jmp H2
 *     H2: cond; jnz B, E
 *
 * The block layout pass then places H2 right after the latch and emits the
 * backedge as a single conditional branch.  Runs before SSA/promotion, so
 * loop-carried variables are ordinary alloc/load/store instructions and the
 * cloned condition simply re-reads their current values. */

static int
rotpure(Ins *i)
{
	if (i->op >= NPubOp)
		return 0;
	if (i->vol)
		return 0;
	if (pinned(i) || iscprocasm(i->op))
		return 0;
	if (i->op == Ocall || i->op == Obarrier)
		return 0;
	if (isstore(i->op) || isalloc(i->op) || ispar(i->op) || isarg(i->op))
		return 0;
	if (i->op == Ovastart || i->op == Ovaarg)
		return 0;
	if (i->op == Oretaddr || i->op == Oframeaddr ||
	    i->op == Ogetrsp || i->op == Oflagsread)
		return 0;
	return 1;
}

static void
rotmark(Blk *b, Blk *avoid)
{
	if (!b || b == avoid || b->visit)
		return;
	b->visit = 1;
	rotmark(b->s1, avoid);
	rotmark(b->s2, avoid);
}

static Ref
rotmapref(Ref r, Ref *map, int oldnt)
{
	if (rtype(r) == RTmp && r.val >= Tmp0 && r.val < (uint)oldnt
	&& !req(map[r.val], R))
		return map[r.val];
	return r;
}

static int
tryrotate(Fn *fn, Blk *h)
{
	Blk *b, *latch, *body, *exitb, *h2;
	Ins *i, *ni;
	Phi *p;
	Ref *map, r;
	int oldnt, nins, outside, nlat, ci, ret;
	uchar *isdef;
	uint a;

	if (h == fn->start || h->phi)
		return 0;
	if (h->jmp.type != Jjnz || !h->s1 || !h->s2 || h->s1 == h->s2)
		return 0;
	if (req(h->jmp.arg, R))
		return 0;
	body = h->s1;
	exitb = h->s2;
	if (body == h || exitb == h || body == exitb)
		return 0;
	if (body->phi || exitb->phi)
		return 0;
	nins = h->nins;
	if (nins == 0)
		return 0;
	for (i = h->ins; i < &h->ins[nins]; i++)
		if (!rotpure(i))
			return 0;
	/* all temps defined in the condition must be local to it */
	oldnt = fn->ntmp;
	isdef = emalloc((size_t)oldnt);
	ret = 0;
	for (i = h->ins; i < &h->ins[nins]; i++) {
		if (rtype(i->to) != RTmp)
			continue;
		if (i->to.val < Tmp0 || i->to.val >= (uint)oldnt)
			goto done;
		if (isdef[i->to.val])
			goto done;
		isdef[i->to.val] = 1;
	}
	for (b = fn->start; b; b = b->link) {
		if (b == h)
			continue;
		for (p = b->phi; p; p = p->link) {
			if (rtype(p->to) == RTmp && p->to.val < (uint)oldnt
			&& isdef[p->to.val])
				goto done;
			for (a = 0; a < p->narg; a++) {
				r = p->arg[a];
				if (rtype(r) == RTmp && r.val < (uint)oldnt
				&& isdef[r.val])
					goto done;
			}
		}
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (rtype(i->to) == RTmp && i->to.val < (uint)oldnt
			&& isdef[i->to.val])
				goto done;
			for (a = 0; a < 2; a++) {
				r = i->arg[a];
				if (rtype(r) == RTmp && r.val < (uint)oldnt
				&& isdef[r.val])
					goto done;
			}
		}
		r = b->jmp.arg;
		if (rtype(r) == RTmp && r.val < (uint)oldnt && isdef[r.val])
			goto done;
	}
	free(isdef);
	isdef = 0;

	/* find backedge(s) to h from the body */
	for (b = fn->start; b; b = b->link)
		b->visit = 0;
	rotmark(body, h);
	latch = 0;
	nlat = 0;
	outside = 0;
	for (b = fn->start; b; b = b->link) {
		if (b == h)
			continue;
		if (b->s1 != h && b->s2 != h)
			continue;
		if (!b->visit) {
			outside++;
			continue;
		}
		if (b->jmp.type != Jjmp || b->s1 != h || b->s2)
			latch = 0, nlat = 99;
		else {
			latch = b;
			nlat++;
		}
	}
	for (b = fn->start; b; b = b->link)
		b->visit = 0;
	if (nlat != 1 || !latch || outside == 0)
		goto done;

	/* clone h with fresh result temporaries */
	map = emalloc((size_t)oldnt * sizeof map[0]);
	for (int t = 0; t < oldnt; t++)
		map[t] = R;
	for (i = h->ins; i < &h->ins[nins]; i++) {
		if (rtype(i->to) == RTmp) {
			map[i->to.val] = newtmp("rot", i->cls, fn);
			fn->tmp[map[i->to.val].val].cls = i->cls;
		}
	}
	h2 = newblk();
	h2->name = strf(PFn, "%s.rot", h->name);
	h2->nins = nins;
	vgrow(&h2->ins, nins);
	for (ci = 0; ci < nins; ci++) {
		i = &h->ins[ci];
		ni = &h2->ins[ci];
		*ni = *i;
		if (rtype(i->to) == RTmp)
			ni->to = map[i->to.val];
		ni->arg[0] = rotmapref(i->arg[0], map, oldnt);
		ni->arg[1] = rotmapref(i->arg[1], map, oldnt);
	}
	h2->jmp.type = Jjnz;
	h2->jmp.arg = rotmapref(h->jmp.arg, map, oldnt);
	h2->s1 = body;
	h2->s2 = exitb;
	free(map);
	/* insert h2 right after latch and redirect the backedge */
	latch->s1 = h2;
	h2->link = latch->link;
	latch->link = h2;
	ret = 1;
done:
	free(isdef);
	return ret;
}

void
qbe_rotate(Fn *fn)
{
	Blk *b, *next;

	for (b = fn->start; b; b = next) {
		next = b->link;
		tryrotate(fn, b);
	}
}

/* cproc-linux: small SSA peepholes before GCM/isel.
 *  - extuw(xor(D, and(B, 255))) with D an unsigned byte -> extub(xor(D, B))
 *  - Oextuw from an instruction that already writes a 32-bit register on
 *    amd64 becomes Ouwcopy, which the emitter drops when coalesced. */
static int
con255(Fn *fn, Ref r)
{
	return rtype(r) == RCon && r.val < (uint)fn->ncon
		&& fn->con[r.val].type == CBits
		&& fn->con[r.val].bits.i == 255;
}

static int
conbits(Fn *fn, Ref r, int64_t *v)
{
	if (rtype(r) != RCon || r.val >= (uint)fn->ncon)
		return 0;
	if (fn->con[r.val].type != CBits)
		return 0;
	*v = fn->con[r.val].bits.i;
	return 1;
}

static int
storewidth(int op)
{
	switch (op) {
	case Ostoreb: return 1;
	case Ostoreh: return 2;
	case Ostorew: return 4;
	case Ostorel: return 8;
	case Ostores: return 4;
	case Ostored: return 8;
	default: return 0;
	}
}

static int
has_uwcopy(void)
{
	return strcmp(T.name, "amd64_sysv") == 0
		|| strcmp(T.name, "amd64_apple") == 0
		|| strcmp(T.name, "amd64_win") == 0
		|| strcmp(T.name, "i386") == 0;
}

void
qbe_peephole(Fn *fn)
{
	Blk *b;
	Ins *i, *d, *a;
	Ref r, x, y;
	int m;

	for (b = fn->start; b; b = b->link) {
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (i->op != Oextuw || rtype(i->arg[0]) != RTmp)
				continue;
			x = i->arg[0];
			if (x.val >= (uint)fn->ntmp)
				continue;
			d = fn->tmp[x.val].def;
			if (!d || fn->tmp[x.val].nuse != 1 || d->op != Oxor
			|| d->cls != Kw)
				continue;
			/* try to match xor(D, and(B, 255)) */
			for (m = 0; m < 2; m++) {
				Ref aa = d->arg[m], bb = d->arg[1-m];
				if (rtype(aa) != RTmp || aa.val >= (uint)fn->ntmp)
					continue;
				a = fn->tmp[aa.val].def;
				if (!a || fn->tmp[aa.val].nuse != 1
				|| a->op != Oand || a->cls != Kw)
					continue;
				if (!con255(fn, a->arg[1]))
					continue;
				if (rtype(a->arg[0]) != RTmp
				|| a->arg[0].val >= (uint)fn->ntmp
				|| fn->tmp[a->arg[0].val].cls != Kw)
					continue;
				if (rtype(bb) != RTmp || bb.val >= (uint)fn->ntmp)
					continue;
				if (fn->tmp[bb.val].width != Wub)
					continue;
				/* rewrite to xor(D, B) then extub */
				d->arg[m] = a->arg[0];
				d->arg[1-m] = bb;
				*a = (Ins){.op = Onop};
				i->op = Oextub;
				break;
			}
		}
	}
	/* mark zero-extensions whose input is already 32-bit-clean.
	 * Ouwcopy is only implemented by the x86 backends and relies on
	 * the defining op writing a 32-bit register (zeroing the upper
	 * half); Ocast can emit a 64-bit move with dirty upper bits. */
	if (has_uwcopy())
	for (b = fn->start; b; b = b->link) {
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (i->op != Oextuw || rtype(i->arg[0]) != RTmp)
				continue;
			x = i->arg[0];
			if (x.val >= (uint)fn->ntmp)
				continue;
			d = fn->tmp[x.val].def;
			if (!d || d->cls != Kw)
				continue;
			if (ispar(d->op) || d->op == Ocall || d->op == Ovaarg
			|| d->op == Oparc || d->op == Opare || d->op == Ocast)
				continue;
			i->op = Ouwcopy;
		}
		(void)r;
		(void)y;
	}
	/* sub x, const -> add x, -const so address selection's add
	 * matcher can fold the offset into memory operands and GCM's
	 * sinking keeps it foldable. */
	for (b = fn->start; b; b = b->link) {
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			Con *c;
			int64_t cv, nv;

			if (i->op != Osub || i->cls != Kl
			|| rtype(i->arg[1]) != RCon
			|| i->arg[1].val >= (uint)fn->ncon)
				continue;
			c = &fn->con[i->arg[1].val];
			if (c->type != CBits)
				continue;
			cv = c->bits.i;
			if (cv == INT64_MIN)
				continue;
			nv = -cv;
			if (nv < INT32_MIN || nv > INT32_MAX)
				continue;
			{
				Con nc = *c;
				nc.bits.i = nv;
				i->op = Oadd;
				i->arg[1] = newcon(&nc, fn);
			}
		}
	}
	/* sub 0, x -> neg x; neg(shr(x, width-1)) -> sar(x, width-1) */
	for (b = fn->start; b; b = b->link) {
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			int64_t cv;
			if (i->op == Osub && (i->cls == Kw || i->cls == Kl)
			&& rtype(i->arg[1]) == RTmp
			&& conbits(fn, i->arg[0], &cv) && cv == 0) {
				i->op = Oneg;
				i->arg[0] = i->arg[1];
				i->arg[1] = R;
			}
			if (i->op != Oneg || (i->cls != Kw && i->cls != Kl)
			|| rtype(i->arg[0]) != RTmp || i->arg[0].val >= (uint)fn->ntmp)
				continue;
			d = fn->tmp[i->arg[0].val].def;
			if (!d || d->op != Oshr || d->cls != i->cls)
				continue;
			if (!conbits(fn, d->arg[1], &cv))
				continue;
			if (cv != (i->cls == Kw ? 31 : 63))
				continue;
			i->op = Osar;
			i->arg[0] = d->arg[0];
			i->arg[1] = d->arg[1];
		}
	}
	/* Local dead store elimination for identical stacked stores with no
	 * intervening memory read or side effect. */
	for (b = fn->start; b; b = b->link) {
		Ins **pend;
		uint np = 0, k, keep, nw;
		pend = emalloc((b->nins + 1) * sizeof pend[0]);
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (i->vol || isload(i->op)) {
				np = 0;
				continue;
			}
			nw = isstore(i->op) ? (uint)storewidth(i->op) : 0;
			if (nw) {
				keep = 0;
				for (k = 0; k < np; k++) {
					if (req(pend[k]->arg[1], i->arg[1])
					&& (uint)storewidth(pend[k]->op) <= nw)
						*pend[k] = (Ins){.op = Onop};
					else
						pend[keep++] = pend[k];
				}
				np = keep;
				pend[np++] = i;
				continue;
			}
			if (i->op == Ocall || i->op == Obarrier || pinned(i)
			|| isalloc(i->op) || ispar(i->op) || isarg(i->op))
				np = 0;
		}
		free(pend);
	}
}

/* cproc-linux: materialize global-address constants feeding Oadd into
 * explicit temporaries before GCM, so loop-invariant symbol bases (e.g.
 * table lookups $table + index*scale) are hoisted to the loop preheader
 * instead of emitting a fresh lea inside the loop during isel. */
void
qbe_splitaddr(Fn *fn)
{
	Blk *b;
	Ins *i, *ni;
	uint n, add, w;
	int m;
	Ref r[2];

	for (b = fn->start; b; b = b->link) {
		n = b->nins;
		add = 0;
		for (i = b->ins; i < &b->ins[n]; i++) {
			if (i->op != Oadd || i->cls != Kl)
				continue;
			for (m = 0; m < 2; m++)
				if (rtype(i->arg[m]) == RCon
				&& i->arg[m].val < (uint)fn->ncon
				&& fn->con[i->arg[m].val].type == CAddr)
					add++;
		}
		if (!add)
			continue;
		ni = vnew(n + add, sizeof(Ins), PFn);
		w = 0;
		for (i = b->ins; i < &b->ins[n]; i++) {
			r[0] = i->arg[0];
			r[1] = i->arg[1];
			if (i->op == Oadd && i->cls == Kl) {
				for (m = 0; m < 2; m++) {
					if (rtype(r[m]) != RCon || r[m].val >= (uint)fn->ncon
					|| fn->con[r[m].val].type != CAddr)
						continue;
					Ref t = newtmp("sym", Kl, fn);
					ni[w++] = (Ins){
						.op = Ocopy, .cls = Kl,
						.to = t, .arg = {r[m], R}, .vol = 0,
					};
					r[m] = t;
				}
			}
			ni[w] = *i;
			ni[w].arg[0] = r[0];
			ni[w].arg[1] = r[1];
			w++;
		}
		b->ins = ni;
		b->nins = w;
	}
}

/* cproc-linux: small local list-scheduling pass after GCM.
 * Swap adjacent pure instructions and loads to shorten live ranges:
 *  - a pure op and a following load that shares an input with it are
 *    reordered load-first, so the op can reuse the dying input register;
 *  - a pure op not depending on a preceding load is hoisted ahead of it
 *    when it does not share inputs, so its input can die before the load. */
static int
rotuses(Ins *i, Ref r)
{
	return req(i->arg[0], r) || req(i->arg[1], r);
}

static int
rotpureop(Ins *i)
{
	if (i->op == Onop || pinned(i) || isload(i->op) || isstore(i->op))
		return 0;
	return 1;
}

static int
rotshare(Ins *a, Ins *c)
{
	int m, n;
	for (m = 0; m < 2; m++)
		for (n = 0; n < 2; n++)
			if (!req(a->arg[m], R) && req(a->arg[m], c->arg[n]))
				return 1;
	return 0;
}

void
qbe_sched(Fn *fn)
{
	Blk *b;
	Ins *in, tmp;
	uint i, n;
	int changed, swapped;

	for (b = fn->start; b; b = b->link) {
		in = b->ins;
		n = b->nins;
		changed = 1;
		while (changed) {
			changed = 0;
			for (i = 0; i + 1 < n; i++) {
				Ins *a = &in[i], *c = &in[i + 1];
				swapped = 0;
				if (rotpureop(a) && isload(c->op)
				&& !rotuses(c, a->to) && !req(a->to, R)) {
					if (rotshare(a, c))
						swapped = 1;
				} else if (isload(a->op) && rotpureop(c)
				&& !rotuses(c, a->to) && !req(c->to, R)
				&& (c->op == Oshr || c->op == Oshl
				    || c->op == Osar || c->op == Orol
				    || c->op == Oror)
				&& !rotshare(c, a)) {
					swapped = 1;
				}
				if (swapped) {
					tmp = *a; *a = *c; *c = tmp;
					changed = 1;
				}
			}
		}
	}
}
