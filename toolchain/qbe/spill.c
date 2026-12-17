#include "all.h"

static void
aggreg(Blk *hd, Blk *b)
{
	int k;

	/* aggregate looping information at
	 * loop headers */
	bsunion(hd->gen, b->gen);
	for (k=0; k<2; k++)
		if (b->nlive[k] > hd->nlive[k])
			hd->nlive[k] = b->nlive[k];
}

static void
tmpuse(Ref r, int use, int loop, Fn *fn)
{
	Mem *m;
	Tmp *t;

	if (rtype(r) == RMem) {
		m = &fn->mem[r.val];
		tmpuse(m->base, 1, loop, fn);
		tmpuse(m->index, 1, loop, fn);
	}
	else if (rtype(r) == RTmp && r.val >= Tmp0) {
		t = &fn->tmp[r.val];
		t->nuse += use;
		t->ndef += !use;
		t->cost += loop;
	}
}

/* evaluate spill costs of temporaries,
 * this also fills usage information
 * requires rpo, preds
 */
void
fillcost(Fn *fn)
{
	int n;
	uint a;
	Blk *b;
	Ins *i;
	Tmp *t;
	Phi *p;

	loopiter(fn, aggreg);
	if (debug['S']) {
		fprintf(stderr, "\n> Loop information:\n");
		for (b=fn->start; b; b=b->link) {
			for (a=0; a<b->npred; ++a)
				if (b->id <= b->pred[a]->id)
					break;
			if (a != b->npred) {
				fprintf(stderr, "\t%-10s", b->name);
				fprintf(stderr, " (% 3d ", b->nlive[0]);
				fprintf(stderr, "% 3d) ", b->nlive[1]);
				dumpts(b->gen, fn->tmp, stderr);
			}
		}
	}
	for (t=fn->tmp; t-fn->tmp < fn->ntmp; t++) {
		t->cost = t-fn->tmp < Tmp0 ? UINT_MAX : 0;
		t->nuse = 0;
		t->ndef = 0;
	}
	for (b=fn->start; b; b=b->link) {
		for (p=b->phi; p; p=p->link) {
			t = &fn->tmp[p->to.val];
			tmpuse(p->to, 0, 0, fn);
			for (a=0; a<p->narg; a++) {
				n = p->blk[a]->loop;
				t->cost += n;
				tmpuse(p->arg[a], 1, n, fn);
			}
		}
		n = b->loop;
		for (i=b->ins; i<&b->ins[b->nins]; i++) {
			tmpuse(i->to, 0, n, fn);
			tmpuse(i->arg[0], 1, n, fn);
			tmpuse(i->arg[1], 1, n, fn);
		}
		tmpuse(b->jmp.arg, 1, n, fn);
	}
	if (debug['S']) {
		fprintf(stderr, "\n> Spill costs:\n");
		for (n=Tmp0; n<fn->ntmp; n++)
			fprintf(stderr, "\t%-10s %d\n",
				fn->tmp[n].name,
				fn->tmp[n].cost);
		fprintf(stderr, "\n");
	}
}

static BSet *fst; /* temps to prioritize in registers (for tcmp1) */
static Tmp *tmp;  /* current temporaries (for tcmpX) */
static int ntmp;  /* current # of temps (for limit) */
static int locs;  /* stack size used by locals */
static int slot4; /* next slot of 4 bytes */
static int slot8; /* ditto, 8 bytes */
static BSet mask[2][1]; /* class masks */

static int
tcmp0(const void *pa, const void *pb)
{
	uint ca, cb;

	ca = tmp[*(int *)pa].cost;
	cb = tmp[*(int *)pb].cost;
	return (cb < ca) ? -1 : (cb > ca);
}

static int
tcmp1(const void *pa, const void *pb)
{
	int c;

	c = bshas(fst, *(int *)pb) - bshas(fst, *(int *)pa);
	return c ? c : tcmp0(pa, pb);
}

static Ref
slot(int t)
{
	int s;

	assert(t >= Tmp0 && "cannot spill register");
	s = tmp[t].slot;
	if (s == -1) {
		/* specific to NAlign == 3 */
		/* nice logic to pack stack slots
		 * on demand, there can be only
		 * one hole and slot4 points to it
		 *
		 * invariant: slot4 <= slot8
		 */
		if (KWIDE(tmp[t].cls)) {
			s = slot8;
			if (slot4 == slot8)
				slot4 += 2;
			slot8 += 2;
		} else {
			s = slot4;
			if (slot4 == slot8) {
				slot8 += 2;
				slot4 += 1;
			} else
				slot4 = slot8;
		}
		s += locs;
		tmp[t].slot = s;
	}
	return SLOT(s);
}

/* restricts b to hold at most k
 * temporaries, preferring those
 * present in f (if given), then
 * those with the largest spill
 * cost
 */
static void
limit(BSet *b, int k, BSet *f)
{
	static int *tarr, maxt;
	int i, t, nt;

	nt = bscount(b);
	if (nt <= k)
		return;
	if (nt > maxt) {
		free(tarr);
		tarr = emalloc(nt * sizeof tarr[0]);
		maxt = nt;
	}
	for (i=0, t=0; bsiter(b, &t); t++) {
		bsclr(b, t);
		tarr[i++] = t;
	}
	if (nt > 1) {
		if (!f)
			qsort(tarr, nt, sizeof tarr[0], tcmp0);
		else {
			fst = f;
			qsort(tarr, nt, sizeof tarr[0], tcmp1);
		}
	}
	for (i=0; i<k && i<nt; i++)
		bsset(b, tarr[i]);
	for (; i<nt; i++)
		slot(tarr[i]);
}

/* spills temporaries to fit the
 * target limits using the same
 * preferences as limit(); assumes
 * that k1 gprs and k2 fprs are
 * currently in use
 */
static void
limit2(BSet *b1, int k1, int k2, BSet *f)
{
	BSet b2[1];

	bsinit(b2, ntmp); /* todo, free those */
	bscopy(b2, b1);
	bsinter(b1, mask[0]);
	bsinter(b2, mask[1]);
	/* Cproc-Linux patch: keep one register of each class free as
	 * rega scratch.  Spill's kept set is not the whole story
	 * for rega: at an instruction rega must also materialize
	 * the defining temporary at its spill store (and, for a
	 * live-through temp spill evicted mid-block, setup keeps
	 * it allocated from the block-end out set), so a kept set
	 * sized at the full register count can leave rega needing
	 * an (ngpr+1)th register -- fatal on i386 (6 allocatable
	 * GPRs), latent on the wider targets.  Reserving one reg
	 * per class restores the invariant rega relies on. */
	{
		int ov = 0, r;

		if (k1) {
			for (r = 0; r < T.nrsave[0] && T.rsave[r] >= 0; r++)
				if (T.rglob & BIT(T.rsave[r]))
					ov++;
		}
		limit(b1, T.ngpr - k1 - 1 + ov, f);
	}
	limit(b2, T.nfpr - k2 - 1, f);
	bsunion(b1, b2);
}

static void
sethint(BSet *u, bits r)
{
	int t;

	for (t=Tmp0; bsiter(u, &t); t++)
		tmp[phicls(t, tmp)].hint.m |= r;
}

/* reloads temporaries in u that are
 * not in v from their slots
 */
static void
reloads(BSet *u, BSet *v)
{
	int t;

	for (t=Tmp0; bsiter(u, &t); t++)
		if (!bshas(v, t))
			emit(Oload, tmp[t].cls, TMP(t), slot(t), R);
}

static void
store(Ref r, int s)
{
	if (s != -1)
		emit(Ostorew + tmp[r.val].cls, 0, R, r, SLOT(s));
}

static int
regcpy(Ins *i)
{
	return (i->op == Ocopy || i->op == Ousereg) && isreg(i->arg[0]);
}

static Ins *
dopm(Blk *b, Ins *i, BSet *v)
{
	int n, t;
	BSet u[1];
	Ins *i1;
	bits r;

	bsinit(u, ntmp); /* todo, free those */
	/* consecutive copies from
	 * registers need to be handled
	 * as one large instruction
	 *
	 * fixme: there is an assumption
	 * that calls are always followed
	 * by copy instructions here, this
	 * might not be true if previous
	 * passes change
	 */
	i1 = ++i;
	do {
		i--;
		t = i->to.val;
		if (!req(i->to, R))
		if (bshas(v, t)) {
			bsclr(v, t);
			store(i->to, tmp[t].slot);
		}
		bsset(v, i->arg[0].val);
	} while (i != b->ins && regcpy(i-1));
	bscopy(u, v);
	if (i != b->ins && (i-1)->op == Ocall) {
		v->t[0] &= ~T.retregs((i-1)->arg[1], 0);
		limit2(v, T.nrsave[0], T.nrsave[1], 0);
		for (n=0, r=0; T.rsave[n]>=0; n++)
			r |= BIT(T.rsave[n]);
		v->t[0] |= T.argregs((i-1)->arg[1], 0);
	} else {
		limit2(v, 0, 0, 0);
		r = v->t[0];
	}
	sethint(v, r);
	reloads(u, v);
	do
		emiti(*--i1);
	while (i1 != i);
	return i;
}

static void
merge(BSet *u, Blk *bu, BSet *v, Blk *bv)
{
	int t;

	if (bu->loop <= bv->loop)
		bsunion(u, v);
	else
		for (t=0; bsiter(v, &t); t++)
			if (tmp[t].slot == -1)
				bsset(u, t);
}

/* Post-pass spill-slot compaction (Cproc-Linux).
 * slot() above bump-allocates a fresh word (or aligned pair)
 * for every spilled temporary for the whole function and
 * never reuses one.  After the main spill loop has run --
 * with slot() and limit2() untouched --
 * temporaries whose live intervals (computed at spill()
 * entry from the pristine in/out sets, before the main
 * loop clobbers b->in/b->out) do not overlap may share a
 * slot word.  A linear scan over those intervals recolors
 * the words >= locs; any irregularity bails to the exact
 * original (identity) frame.  Wide temporaries keep an
 * even offset from locs, preserving slot()'s slot8 parity
 * invariant (see the alignment formula at the end of
 * spill()). */
struct Cent {
	int t, start, end, oldrel, newrel, width;
};

static int
centcmp(const void *pa, const void *pb)
{
	const struct Cent *a, *b;

	a = pa;
	b = pb;
	if (a->start != b->start)
		return a->start - b->start;
	if (a->width != b->width)
		return b->width - a->width;
	if (a->end != b->end)
		return b->end - a->end;
	return a->t - b->t;
}

static void
cdef(Ref r, int pos, int *st, int *dn)
{
	if (rtype(r) == RTmp && r.val >= Tmp0 && (int)r.val < ntmp) {
		dn[r.val]++;
		if (pos < st[r.val])
			st[r.val] = pos;
	}
}

static void
cuse(Ref r, int pos, Fn *fn, int *en)
{
	Mem *m;

	if (rtype(r) == RTmp && r.val >= Tmp0 && (int)r.val < ntmp) {
		if (pos > en[r.val])
			en[r.val] = pos;
	} else if (rtype(r) == RMem && (int)r.val < fn->nmem) {
		m = &fn->mem[r.val];
		cuse(m->base, pos, fn, en);
		cuse(m->index, pos, fn, en);
	}
}

static int
crefmap(Ref *rp, int locv, int hwm, int *wmap)
{
	int sv, nr;

	if (rtype(*rp) != RSlot)
		return 1;
	sv = rsval(*rp);
	if (sv < locv)
		return 1;
	if (sv >= locv + hwm)
		return 0;
	nr = wmap[sv - locv];
	if (nr < 0)
		return 0;
	*rp = SLOT(locv + nr);
	return 1;
}

static int
crefapply(Ref *rp, int locv, int hwm, int *wmap, int apply)
{
	Ref cv;

	if (apply)
		return crefmap(rp, locv, hwm, wmap);
	cv = *rp;
	return crefmap(&cv, locv, hwm, wmap);
}

/* enumerate every place a spill RSlot can hide after the
 * main loop: block jmp.arg, phi.to/args, insn to/args
 * (covers reloads() stores/loads and the slot() writes at
 * insn args, phi.to and jmp.arg), and fn->mem base/index
 * defensively.  With apply==0 this only validates. */
static int
crefwalk(Fn *fn, int locv, int hwm, int *wmap, int apply)
{
	Blk *b;
	Ins *i;
	Phi *p;
	Mem *m;
	uint idx, a;
	int n;

	for (idx=0; idx<fn->nblk; idx++) {
		b = fn->rpo[idx];
		if (!b)
			continue;
		if (!crefapply(&b->jmp.arg, locv, hwm, wmap, apply))
			return 0;
		for (p=b->phi; p; p=p->link) {
			if (!crefapply(&p->to, locv, hwm, wmap, apply))
				return 0;
			for (a=0; a<p->narg; a++)
				if (!crefapply(&p->arg[a],
						locv, hwm, wmap, apply))
					return 0;
		}
		for (i=b->ins; i<&b->ins[b->nins]; i++) {
			if (!crefapply(&i->to, locv, hwm, wmap, apply))
				return 0;
			for (n=0; n<2; n++)
				if (!crefapply(&i->arg[n],
						locv, hwm, wmap, apply))
					return 0;
		}
	}
	for (n=0; n<fn->nmem; n++) {
		m = &fn->mem[n];
		if (!crefapply(&m->base, locv, hwm, wmap, apply))
			return 0;
		if (!crefapply(&m->index, locv, hwm, wmap, apply))
			return 0;
	}
	return 1;
}

/* spill code insertion
 * requires spill costs, rpo, liveness
 *
 * Note: this will replace liveness
 * information (in, out) with temporaries
 * that must be in registers at block
 * borders
 *
 * Be careful with:
 * - Ocopy instructions to ensure register
 *   constraints
 */
void
spill(Fn *fn)
{
	Blk *b, *s1, *s2, *hd, **bp;
	int j, l, t, k, lvarg[2], ncopy, nr;
	uint n;
	BSet u[1], v[1], w[1];
	Ins *i, *cpre, *rel, *s;
	Phi *p;
	Mem *m;
	bits r;
	int *cst, *cen, *cdn, *cbstart, *cbend, *cid2;
	int cbail, cpos, cidx, chdidx, csucck;
	const char *cwhy;

	tmp = fn->tmp;
	ntmp = fn->ntmp;
	bsinit(u, ntmp);
	bsinit(v, ntmp);
	bsinit(w, ntmp);
	bsinit(mask[0], ntmp);
	bsinit(mask[1], ntmp);
	/* No guard word between fast allocs [0, fn->slot) and spill
	 * slots: the historical i386 8-byte va_arg overread is gone
	 * (va_arg advances 32-bit pointers), and arm64/rv64/other
	 * targets never needed one.  Invalid IL that overreads an
	 * alloc is outside the memory model. */
	locs = fn->slot;
	slot4 = 0;
	slot8 = 0;
	for (t=0; t<ntmp; t++) {
		k = 0;
		if (t >= T.fpr0 && t < T.fpr0 + T.nfpr)
			k = 1;
		if (t >= Tmp0)
			k = KBASE(tmp[t].cls);
		bsset(mask[k], t);
	}

	/* Compaction intervals, from the pristine liveness
	 * sets (the main loop below replaces b->in/b->out).
	 * Positions are RPO-linearized: one slot for the
	 * block head (phi defs live there), then one per
	 * instruction; a block's end is its last position.
	 * Phi-arg uses sit at the predecessor block's end
	 * (liveon() semantics).  Any structural surprise
	 * sets cbail and the function keeps its identity
	 * frame. */
	cst = cen = cdn = cbstart = cbend = cid2 = 0;
	cbail = 0;
	cwhy = "bad cfg";
	if (fn->nblk > 0 && ntmp > 0) {
		cst = emalloc(ntmp * sizeof cst[0]);
		cen = emalloc(ntmp * sizeof cen[0]);
		cdn = emalloc(ntmp * sizeof cdn[0]);
		cbstart = emalloc(fn->nblk * sizeof cbstart[0]);
		cbend = emalloc(fn->nblk * sizeof cbend[0]);
		cid2 = emalloc(fn->nblk * sizeof cid2[0]);
		for (t=0; t<ntmp; t++) {
			cst[t] = INT_MAX;
			cen[t] = -1;
		}
		for (cidx=0; cidx<(int)fn->nblk; cidx++) {
			cid2[cidx] = -1;
			b = fn->rpo[cidx];
			if (!b) {
				cbail = 1;
				continue;
			}
			if (b->id < fn->nblk && fn->rpo[b->id] == b)
				cid2[b->id] = cidx;
			else
				cbail = 1;
		}
		cpos = 0;
		for (cidx=0; cidx<(int)fn->nblk; cidx++) {
			b = fn->rpo[cidx];
			if (!b)
				continue;
			cbstart[cidx] = cpos;
			for (p=b->phi; p; p=p->link)
				cdef(p->to, cpos, cst, cdn);
			cpos++;
			for (i=b->ins; i<&b->ins[b->nins]; i++, cpos++) {
				cdef(i->to, cpos, cst, cdn);
				for (k=0; k<2; k++) {
					if (rtype(i->arg[k]) == RSlot
					&& rsval(i->arg[k]) >= locs)
						cbail = 1;
					cuse(i->arg[k], cpos, fn, cen);
				}
			}
			cbend[cidx] = cpos - 1;
			if (rtype(b->jmp.arg) == RSlot
			&& rsval(b->jmp.arg) >= locs)
				cbail = 1;
			cuse(b->jmp.arg, cbend[cidx], fn, cen);
		}
		/* phi-arg uses at predecessor ends; done in a
		 * second pass because a backedge predecessor
		 * is linearized after its header */
		for (cidx=0; cidx<(int)fn->nblk; cidx++) {
			b = fn->rpo[cidx];
			if (!b)
				continue;
			for (p=b->phi; p; p=p->link)
				for (n=0; n<p->narg; n++) {
					Blk *pb;

					pb = p->blk[n];
					if (!pb || pb->id >= fn->nblk
					|| cid2[pb->id] < 0) {
						cbail = 1;
						continue;
					}
					if (rtype(p->arg[n]) == RSlot
					&& rsval(p->arg[n]) >= locs)
						cbail = 1;
					cuse(p->arg[n],
						cbend[cid2[pb->id]], fn, cen);
				}
		}
		/* loop soundness: a temporary live across a
		 * backedge (in the header's pristine in set
		 * or the latch's pristine out set) spans the
		 * whole loop in linearized order */
		for (cidx=0; cidx<(int)fn->nblk; cidx++) {
			b = fn->rpo[cidx];
			if (!b)
				continue;
			for (csucck=0; csucck<2; csucck++) {
				Blk *su;

				su = csucck ? b->s2 : b->s1;
				if (!su || su->id > b->id)
					continue;
				if (su->id >= fn->nblk
				|| cid2[su->id] < 0) {
					cbail = 1;
					continue;
				}
				chdidx = cid2[su->id];
				for (t=Tmp0; bsiter(su->in, &t); t++)
					if (t < ntmp) {
						if (cbstart[chdidx] < cst[t])
							cst[t] = cbstart[chdidx];
						if (cbend[cidx] > cen[t])
							cen[t] = cbend[cidx];
					}
				for (t=Tmp0; bsiter(b->out, &t); t++)
					if (t < ntmp) {
						if (cbstart[chdidx] < cst[t])
							cst[t] = cbstart[chdidx];
						if (cbend[cidx] > cen[t])
							cen[t] = cbend[cidx];
					}
			}
		}
		for (t=Tmp0; t<ntmp; t++)
			if (cen[t] < 0 && cst[t] != INT_MAX)
				cen[t] = cst[t];
		if (!cbail)
			cwhy = 0;
	} else
		cbail = 1;

	for (bp=&fn->rpo[fn->nblk]; bp!=fn->rpo;) {
		b = *--bp;
		/* invariant: all blocks with bigger rpo got
		 * their in,out updated. */

		/* 1. find temporaries in registers at
		 * the end of the block (put them in v) */
		curi = 0;
		s1 = b->s1;
		s2 = b->s2;
		hd = 0;
		if (s1 && s1->id <= b->id)
			hd = s1;
		if (s2 && s2->id <= b->id)
		if (!hd || s2->id >= hd->id)
			hd = s2;
		if (hd) {
			/* back-edge */
			bszero(v);
			hd->gen->t[0] |= fn->rglob; /* don't spill registers */
			for (k=0; k<2; k++) {
				n = k == 0 ? T.ngpr : T.nfpr;
				bscopy(u, b->out);
				bsinter(u, mask[k]);
				bscopy(w, u);
				bsinter(u, hd->gen);
				bsdiff(w, hd->gen);
				if (bscount(u) < n) {
					j = bscount(w); /* live through */
					l = hd->nlive[k];
					limit(w, n - (l - j), 0);
					bsunion(u, w);
				} else
					limit(u, n, 0);
				bsunion(v, u);
			}
		} else if (s1) {
			/* avoid reloading temporaries
			 * in the middle of loops */
			bszero(v);
			liveon(w, b, s1);
			merge(v, b, w, s1);
			if (s2) {
				liveon(u, b, s2);
				merge(v, b, u, s2);
				bsinter(w, u);
			}
			limit2(v, 0, 0, w);
		} else {
			bscopy(v, b->out);
			if (rtype(b->jmp.arg) == RCall)
				v->t[0] |= T.retregs(b->jmp.arg, 0);
		}
		if (rtype(b->jmp.arg) == RTmp) {
			t = b->jmp.arg.val;
			assert(KBASE(tmp[t].cls) == 0);
			bsset(v, t);
			limit2(v, 0, 0, NULL);
			if (!bshas(v, t))
				b->jmp.arg = slot(t);
		}
		for (t=Tmp0; bsiter(b->out, &t); t++)
			if (!bshas(v, t))
				slot(t);
		bscopy(b->out, v);

		/* 2. process the block instructions */
		curi = &insb[NIns];
		for (i=&b->ins[b->nins]; i!=b->ins;) {
			i--;
			if (regcpy(i)) {
				i = dopm(b, i, v);
				continue;
			}
			ncopy = 0;
			cpre = curi;
			if (i->op == Ocall) {
				/* Count fixed-register result copies that
				 * immediately follow this call; spill/rega
				 * rely on call+copy adjacency to model call
				 * clobbers and argument registers. */
				Ins *ci;

				for (ci = i + 1; ci < &b->ins[b->nins] && regcpy(ci); ci++)
					ncopy++;
			}
			bszero(w);
			if (!req(i->to, R)) {
				assert(rtype(i->to) == RTmp);
				t = i->to.val;
				if (bshas(v, t))
					bsclr(v, t);
				else {
					/* make sure we have a reg
					 * for the result */
					assert(t >= Tmp0 && "dead reg");
					bsset(v, t);
					bsset(w, t);
				}
			}
			j = T.memargs(i->op);
			for (n=0; n<2; n++)
				if (rtype(i->arg[n]) == RMem)
					j--;
			for (n=0; n<2; n++)
				switch (rtype(i->arg[n])) {
				case RMem:
					t = i->arg[n].val;
					m = &fn->mem[t];
					if (rtype(m->base) == RTmp) {
						bsset(v, m->base.val);
						bsset(w, m->base.val);
					}
					if (rtype(m->index) == RTmp) {
						bsset(v, m->index.val);
						bsset(w, m->index.val);
					}
					break;
				case RTmp:
					t = i->arg[n].val;
					lvarg[n] = bshas(v, t);
					bsset(v, t);
					if (j-- <= 0)
						bsset(w, t);
					break;
				}
			bscopy(u, v);
			limit2(v, 0, 0, w);
			for (n=0; n<2; n++)
				if (rtype(i->arg[n]) == RTmp) {
					t = i->arg[n].val;
					if (!bshas(v, t)) {
						/* do not reload if the
						 * argument is dead
						 */
						if (!lvarg[n])
							bsclr(u, t);
						i->arg[n] = slot(t);
					}
				}
			reloads(u, v);
			if (!req(i->to, R)) {
				t = i->to.val;
				store(i->to, tmp[t].slot);
				if (t >= Tmp0)
					/* in case i->to was a
					 * dead temporary */
					bsclr(v, t);
			}
			emiti(*i);
			if (i->op == Ocall && ncopy > 0) {
				/* Keep the result copies immediately after
				 * the call: move reloads emitted for this
				 * call behind them. */
				nr = (int)(cpre - curi) - 1;
				if (nr > 0) {
					s = curi;
					rel = alloc(nr * sizeof *rel);
					memcpy(rel, s + 1, nr * sizeof *rel);
					memmove(s + 1, s + 1 + nr,
					        ncopy * sizeof *rel);
					memcpy(s + 1 + ncopy, rel,
					       nr * sizeof *rel);
				}
			}
			r = v->t[0]; /* Tmp0 is NBit */
			if (r)
				sethint(v, r);
		}
		if (b == fn->start)
			assert(v->t[0] == (fn->rglob | fn->reg));
		else
			assert(v->t[0] == fn->rglob);

		for (p=b->phi; p; p=p->link) {
			assert(rtype(p->to) == RTmp);
			t = p->to.val;
			if (bshas(v, t)) {
				bsclr(v, t);
				store(p->to, tmp[t].slot);
			} else if (bshas(b->in, t))
				/* only if the phi is live */
				p->to = slot(p->to.val);
		}
		bscopy(b->in, v);
		idup(b, curi, &insb[NIns]-curi);
	}

	/* Compaction post-pass; on any doubt this is a
	 * no-op and the original size computation below
	 * runs unchanged. */
	{
		int orig_hwm, doc, nent, cap, new_hwm, ns;
		int ei, ai, na, w, alloc;
		struct Cent *ents;
		unsigned char *used;
		int *active, *wmap;

		ents = 0;
		used = 0;
		active = 0;
		wmap = 0;
		orig_hwm = slot8;
		doc = !cbail && orig_hwm > 0;
		nent = 0;
		if (doc) {
			for (t=Tmp0; t<ntmp; t++) {
				if (tmp[t].slot < locs)
					continue;
				if (tmp[t].slot >= locs + orig_hwm
				|| cdn[t] != 1 || cst[t] == INT_MAX
				|| cst[t] > cen[t]
				|| (KWIDE(tmp[t].cls)
					&& ((tmp[t].slot - locs) & 1))) {
					doc = 0;
					cwhy = "bad spilled temp interval";
					break;
				}
				nent++;
			}
		}
		new_hwm = orig_hwm;
		if (doc && nent > 0) {
			ents = emalloc(nent * sizeof ents[0]);
			ei = 0;
			for (t=Tmp0; t<ntmp; t++) {
				if (tmp[t].slot < locs)
					continue;
				ents[ei].t = t;
				ents[ei].start = cst[t];
				ents[ei].end = cen[t];
				ents[ei].oldrel = tmp[t].slot - locs;
				ents[ei].newrel = -1;
				ents[ei].width = KWIDE(tmp[t].cls) ? 2 : 1;
				ei++;
			}
			qsort(ents, nent, sizeof ents[0], centcmp);
			cap = orig_hwm + 2 * nent + 4;
			used = emalloc(cap * sizeof used[0]);
			active = emalloc(nent * sizeof active[0]);
			new_hwm = 0;
			na = 0;
			for (ei=0; doc && ei<nent; ei++) {
				struct Cent *e;
				int na2;

				e = &ents[ei];
				/* expire intervals that end
				 * strictly before this start;
				 * touching endpoints overlap */
				na2 = 0;
				for (ai=0; ai<na; ai++) {
					struct Cent *a;

					a = &ents[active[ai]];
					if (a->end < e->start) {
						for (w=0; w<a->width; w++)
							used[a->newrel + w] = 0;
					} else
						active[na2++] = active[ai];
				}
				na = na2;
				alloc = -1;
				if (e->width == 1) {
					for (w=0; w<cap; w++)
						if (!used[w]) {
							alloc = w;
							break;
						}
				} else {
					for (w=0; w + 1 < cap; w += 2)
						if (!used[w] && !used[w + 1]) {
							alloc = w;
							break;
						}
				}
				if (alloc < 0) {
					doc = 0;
					cwhy = "no word available";
					break;
				}
				assert(!used[alloc]);
				if (e->width == 2)
					assert(!used[alloc + 1]);
				e->newrel = alloc;
				for (w=0; w<e->width; w++)
					used[alloc + w] = 1;
				if (alloc + e->width > new_hwm)
					new_hwm = alloc + e->width;
				active[na++] = ei;
			}
			if (doc && new_hwm > orig_hwm) {
				doc = 0;
				cwhy = "compaction grew frame";
			}
			if (doc) {
				wmap = emalloc(orig_hwm * sizeof wmap[0]);
				for (w=0; w<orig_hwm; w++)
					wmap[w] = -1;
				for (ei=0; ei<nent; ei++) {
					struct Cent *e;

					e = &ents[ei];
					for (w=0; w<e->width; w++) {
						int ow;

						ow = e->oldrel + w;
						if (ow >= orig_hwm
						|| (wmap[ow] >= 0
						&& wmap[ow] != e->newrel + w)) {
							doc = 0;
							cwhy = "old word map conflict";
							break;
						}
						wmap[ow] = e->newrel + w;
					}
					if (!doc)
						break;
				}
			}
			if (doc && !crefwalk(fn, locs, orig_hwm, wmap, 0)) {
				doc = 0;
				cwhy = "unmappable spill ref";
			}
			if (doc) {
				if (!crefwalk(fn, locs, orig_hwm, wmap, 1))
					die("spill compaction rewalk failed");
				for (ei=0; ei<nent; ei++)
					tmp[ents[ei].t].slot =
						locs + ents[ei].newrel;
				/* same alignment formula as the
				 * original computation below */
				ns = new_hwm;
				ns += ns & 3;
				fn->slot = locs + ns;
				if (debug['S'])
					fprintf(stderr,
						"\tspill compaction: %d temps, words %d -> %d\n",
						nent, orig_hwm, new_hwm);
			}
		}
		if (!doc || nent == 0) {
			/* align the locals to a 16 byte boundary */
			/* specific to NAlign == 3 */
			slot8 += slot8 & 3;
			fn->slot += slot8;
			if (debug['S'])
				fprintf(stderr,
					"\tspill compaction: identity (%s)\n",
					cwhy ? cwhy : "no spill slots");
		}
		free(ents);
		free(used);
		free(active);
		free(wmap);
		free(cst);
		free(cen);
		free(cdn);
		free(cbstart);
		free(cbend);
		free(cid2);
	}

	if (debug['S']) {
		fprintf(stderr, "\n> Block information:\n");
		for (b=fn->start; b; b=b->link) {
			fprintf(stderr, "\t%-10s (% 5d) ", b->name, b->loop);
			dumpts(b->out, fn->tmp, stderr);
		}
		fprintf(stderr, "\n> After spilling:\n");
		printfn(fn, stderr);
	}
}
