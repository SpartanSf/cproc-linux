#include "all.h"
#include <limits.h>

/* Cproc-Linux patch: i386 instruction selection.
 *
 * Design (v1):
 *
 * - w: native 32-bit instructions.  Register constraints
 *   for div (edx:eax) and variable shifts (%cl) are
 *   exposed exactly like amd64/isel.c does.
 *
 * - l: every Kl temporary is represented by a pair of Kw
 *   temporaries (lo, hi), allocated up front for every Kl
 *   temp in the function (including Kl phis, which become
 *   pairs of Kw phis).  Kl operations are expanded here
 *   into w sequences:
 *     add/sub/and/or/xor   -- inline pair sequences
 *     neg                  -- inline
 *     shl/shr/sar by imm   -- inline (by register: error)
 *     mul                  -- call to the backend-emitted
 *                             helper .Lqbe_muldi3 (%eax:%edx
 *                             result via mull; see selpairmul.
 *                             Kw mul uses the generic
 *                             2-address imull)
 *     div/rem/udiv/urem    -- abs-value fixups + a call to
 *                             the backend-emitted unsigned
 *                             helpers .Lqbe_udivdi3 /
 *                             .Lqbe_umoddi3 (%eax:%edx
 *                             result), never a libc call
 *     comparisons          -- hi-word compare, lo-word
 *                             unsigned tie-break
 *     load/store/copy/addr -- half-word sequences
 *   Because the pair temporaries are ordinary w temps,
 *   the generic spiller/register allocator keeps them in
 *   registers or 4-byte stack slots as it sees fit; a Kl
 *   value therefore "lives in stack slots" whenever it
 *   is not in a register pair, and is always materialized
 *   as two w halves.  The abi.c Ocopy-to-%eax/%edx
 *   convention (one copy ins per half) is expanded here.
 *
 * - s/d: soft-float.  Kd temps reuse the Kl pair machinery;
 *   Ks temps are reclassed to Kw in a pre-pass (wasks[]
 *   remembers them so s arith still goes to libcalls);
 *   arith/conversions/compare lower to zeh_* libcalls in
 *   libc.a (softfloat.c); neg/casts are inline bit ops.
 *
 * - Addressing: load/store address temporaries are matched
 *   against add/mul-by-const/shl-by-const chains (the
 *   original, pre-abi defs are re-indexed at entry) and
 *   folded into a Mem operand: base + index*scale + disp,
 *   absolute symbol included.  No RIP-relative anything.
 *
 * Emission model (as in amd64/isel.c): blocks are processed
 * bottom-up and emit() prepends, so a sequence must be
 * emitted in reverse execution order.  ew() emits one w
 * instruction and fixes its operands; helpers that emit a
 * whole sequence (e.g. pairbin) follow the same rule.
 */

static Fn *curf;
static Ref *pairlo, *pairhi; /* per original temp, Kl only */
static char *hineed; /* per original Kl temp: hi half may be read */
static char *wasks; /* per original temp: was Ks before reclass to Kw */
/* per original temp snapshot of its defining ins at isel
 * entry (struct copies, NOT pointers into block ins arrays:
 * idup() replaces each block's ins array as the block is
 * rewritten, freeing the old array, so a pointer into it
 * dangles and later matchrec() reads reused heap -- stale
 * defs folded addresses to garbage constants like [0]) */
static Ins *defins;
static char *defhas;         /* per original temp: defins valid */
static int norig;            /* temps present at entry */

static Ref
ntmpw(void)
{
	return newtmp("isel", Kw, curf);
}

static int
memarg(Ref *r, int op, Ins *i)
{
	if (isload(op) || op == Ocall)
		return r == &i->arg[0];
	if (isstore(op))
		return r == &i->arg[1];
	return 0;
}

/* fix a Kw-class operand in the just-emitted ins *i:
 * Kl temps become their lo half; fast-local (slot) temps
 * become SLOT mem operands or lea copies; call targets
 * that are integer constants become copies. */
static void
fixw(Ref *r, Ins *i)
{
	Ref r0, r1;
	int op, s;
	Tmp *t;

	r0 = r1 = *r;
	op = i ? i->op : Ocopy;
	if (rtype(r0) == RTmp && r0.val >= Tmp0) {
		t = &curf->tmp[r0.val];
		if (t->cls == Kl || t->cls == Kd) {
			*r = pairlo[r0.val];
			return;
		}
		s = t->slot;
		if (s != -1) {
			if (i && memarg(r, op, i))
				*r = SLOT(s);
			else {
				r1 = ntmpw();
				emit(Oaddr, Kw, r1, SLOT(s), R);
				*r = r1;
			}
			return;
		}
		return;
	}
	if (op == Ocall && i && r == &i->arg[0]
	&& rtype(r0) == RCon
	&& curf->con[r0.val].type != CAddr) {
		r1 = ntmpw();
		emit(Ocopy, Kw, r1, r0, R);
		*r = r1;
	}
}

/* mark an original Kl temp's hi half as needed; return
 * nonzero if this call newly marked it (fixpoint driver) */
static int
hneedmark(Ref r)
{
	if (rtype(r) == RTmp && r.val >= Tmp0 && r.val < norig
	&& curf->tmp[r.val].cls == Kl && !hineed[r.val]) {
		hineed[r.val] = 1;
		return 1;
	}
	return 0;
}

/* nonzero when the hi half of original temp tv is provably
 * dead: every use is as a load/store address (lo half only,
 * via getaddress folding) or feeds only Kl add/sub/and/or/
 * xor/copy/phi chains whose results are likewise dead-hi.
 * pairbin then skips the carry temp and hi adds; without
 * this, an unrolled byte copy (512 chained l pointer adds)
 * materializes ~1024 carry temps that spill to ~1024
 * distinct slots (spill.c never reuses slots), bloating
 * the frame by ~4 KiB and overflowing the kernel stack
 * on deep call chains (zf2_jhdr_csum via zf2_jcommit). */
static int
hidead(Ref tv)
{
	/* Cproc-Linux patch: Kl guard is load-bearing for Kd --
	 * hineed never marks Kd temps, so without it hidead(Kd)
	 * would always read true and pairbin-shaped paths would
	 * silently drop the hi half.  Kd must never take a
	 * skiphi path. */
	return rtype(tv) == RTmp && tv.val >= Tmp0
		&& tv.val < norig && curf->tmp[tv.val].cls == Kl
		&& !hineed[tv.val];
}

/* emit one w ins and fix its two operands; returns the
 * emitted ins (for volatile marking) */
static Ins *
ew(int op, Ref to, Ref a0, Ref a1)
{
	Ins *ii;

	emit(op, Kw, to, a0, a1);
	ii = curi;
	fixw(&ii->arg[0], ii);
	fixw(&ii->arg[1], ii);
	return ii;
}

/* w comparison via Oxcmp + Oflag (2-address cmp) */
static void
ewcmp(int cmpop, Ref to, Ref a0, Ref a1)
{
	int cc;

	assert(Ocmpw <= cmpop && cmpop <= Ocmpw1);
	cc = cmpop - Ocmpw;
	emit(Oflag+cc, Kw, to, R, R);
	if (rtype(a0) == RCon) {
		Ref t;

		t = ntmpw();
		ew(Oxcmp, R, t, a1);
		ew(Ocopy, t, a0, R);
	} else
		ew(Oxcmp, R, a0, a1);
}

/* value pair of a Kl-class ref (no emission) */
static void
getpair(Ref r, Ref *lo, Ref *hi)
{
	Con *c;

	switch (rtype(r)) {
	case RTmp:
		if (r.val >= Tmp0 && curf->tmp[r.val].cls == Kw) {
			/* ILP32 pointer/value used in an l-class op:
			 * zero-extend into the pair. */
			*lo = r;
			*hi = CON_Z;
			return;
		}
		assert(r.val >= Tmp0 && r.val < norig);
		assert(curf->tmp[r.val].cls == Kl || curf->tmp[r.val].cls == Kd);
		*lo = pairlo[r.val];
		*hi = pairhi[r.val];
		return;
	case RSlot: {
		int s;

		s = rsval(r);
		*lo = r;
		*hi = SLOT(s < 0 ? s - 1 : s + 1);
		return;
	}
	case RCon:
		c = &curf->con[r.val];
		if (c->type == CAddr) {
			*lo = r;
			*hi = CON_Z;
			return;
		}
		assert(c->type == CBits);
		*lo = getcon((int32_t)c->bits.i, curf);
		*hi = getcon((int32_t)(c->bits.i >> 32), curf);
		return;
	default:
		die("i386 backend: bad l operand");
	}
}

/* address refs for the lo/hi halves of a load/store of
 * width 8 whose address operand is r.  For a plain temp
 * address the hi address is a fresh temp that the caller
 * must define (add %4) at the right point in the emitted
 * sequence -- see loadpair/storepair; *needadd is set. */
static void
addrpair(Ref r, Ref *alo, Ref *ahi, int *needadd)
{
	Con *c;
	Mem *m;

	*needadd = 0;
	switch (rtype(r)) {
	case RTmp:
		if (r.val >= Tmp0 && (curf->tmp[r.val].cls == Kl || curf->tmp[r.val].cls == Kd))
			*alo = pairlo[r.val];
		else
			*alo = r;
		*ahi = ntmpw();
		*needadd = 1;
		return;
	case RSlot: {
		int s;

		s = rsval(r);
		*alo = r;
		*ahi = SLOT(s < 0 ? s - 1 : s + 1);
		return;
	}
	case RCon:
		c = &curf->con[r.val];
		*alo = r;
		if (c->type == CAddr) {
			Con c2;

			c2 = *c;
			c2.bits.i += 4;
			*ahi = newcon(&c2, curf);
		} else
			*ahi = getcon(c->bits.i + 4, curf);
		return;
	case RMem:
		*alo = r;
		m = &curf->mem[r.val];
		if (m->offset.type == CBits) {
			vgrow(&curf->mem, ++curf->nmem);
			curf->mem[curf->nmem-1] = *m;
			curf->mem[curf->nmem-1].offset.bits.i += 4;
			*ahi = MEM(curf->nmem-1);
			return;
		}
		*ahi = ntmpw();
		*needadd = 1;
		return;
	default:
		die("i386 backend: bad address operand");
	}
}

/* pair binary ops; emission is in reverse execution order.
 * skiphi: result hi half is provably dead (see hidead);
 * emit only the lo half, no carry temp */
static void
pairbin(int op, Ref dlo, Ref dhi, Ref alo, Ref ahi, Ref blo, Ref bhi,
	int skiphi)
{
	Ref t;

	switch (op) {
	case Oand:
	case Oor:
	case Oxor:
		if (!skiphi)
			ew(op, dhi, ahi, bhi);
		ew(op, dlo, alo, blo);
		break;
	case Oadd:
		if (skiphi) {
			ew(Oadd, dlo, alo, blo);
			break;
		}
		t = ntmpw();
		ew(Oadd, dhi, dhi, t);
		ew(Oadd, dhi, ahi, bhi);
		ewcmp(Ocultw, t, dlo, alo);
		ew(Oadd, dlo, alo, blo);
		break;
	case Osub:
		if (skiphi) {
			ew(Osub, dlo, alo, blo);
			break;
		}
		t = ntmpw();
		ew(Osub, dhi, dhi, t);
		ew(Osub, dhi, ahi, bhi);
		ewcmp(Ocultw, t, alo, blo);
		ew(Osub, dlo, alo, blo);
		break;
	default:
		die("i386 backend: bad pair op");
	}
}

/* (slo,shi) := negate((slo,shi)) controlled by mask
 * (0 or -1), in place: value = (x ^ mask) - mask, using
 * mask as both halves of the subtrahend pair. */
static void
pairnegif(Ref slo, Ref shi, Ref mask)
{
	Ref tlo, thi, bor;

	tlo = ntmpw();
	thi = ntmpw();
	bor = ntmpw();
	/* exec: tlo=slo^mask; thi=shi^mask; dlo=tlo-mask;
	 *       bor = (tlo<mask)u; dhi1=thi-mask; dhi=dhi1-bor
	 * in-place is safe: slo/shi are read before written. */
	ew(Osub, shi, shi, bor);
	ew(Osub, shi, thi, mask);
	ewcmp(Ocultw, bor, tlo, mask);
	ew(Osub, slo, tlo, mask);
	ew(Oxor, thi, shi, mask);
	ew(Oxor, tlo, slo, mask);
}

/* ---- l comparisons (result is a w temp) ---- */

static void
pairlt(int issigned, Ref res, Ref alo, Ref ahi, Ref blo, Ref bhi)
{
	Ref th, te, tl, ta;

	th = ntmpw();
	te = ntmpw();
	tl = ntmpw();
	ta = ntmpw();
	/* emission is reverse execution order:
	 * exec: th = cmp ahi,bhi; te = ahi==bhi;
	 *       tl = (unsigned) alo<blo; ta = te&tl; res = th|ta */
	ew(Oor, res, th, ta);
	ew(Oand, ta, te, tl);
	ewcmp(Ocultw, tl, alo, blo);
	ewcmp(Oceqw, te, ahi, bhi);
	ewcmp(issigned ? Ocsltw : Ocultw, th, ahi, bhi);
}

static void
selpaircmp(Ins i, int cc)
{
	Ref alo, ahi, blo, bhi, res, t1, t2;

	getpair(i.arg[0], &alo, &ahi);
	getpair(i.arg[1], &blo, &bhi);
	res = ntmpw();
	/* the final copy/xor into i.to must be emitted
	 * BEFORE the producing sequence (it executes last) */
	switch (cc) {
	case Cieq:
		t1 = ntmpw();
		t2 = ntmpw();
		ew(Ocopy, i.to, res, R);
		ew(Oand, res, t1, t2);
		ewcmp(Oceqw, t2, ahi, bhi);
		ewcmp(Oceqw, t1, alo, blo);
		return;
	case Cine:
		t1 = ntmpw();
		t2 = ntmpw();
		ew(Ocopy, i.to, res, R);
		ew(Oor, res, t1, t2);
		ewcmp(Ocnew, t2, ahi, bhi);
		ewcmp(Ocnew, t1, alo, blo);
		return;
	default:
		break;
	}
	switch (cc) {
	case Ciult:
		ew(Ocopy, i.to, res, R);
		pairlt(0, res, alo, ahi, blo, bhi);
		break;
	case Ciuge:
		/* Cproc-Linux patch: a>=b is !(a<b): pairlt must
		 * NOT swap operands here (swapped+xor gives
		 * a<=b -- miscompiled every Kl uge/sge check:
		 * summarize_mmap len>=1024 and mark_range_free
		 * addr>=KMAP_MAX both inverted) */
		ew(Oxor, i.to, res, getcon(1, curf));
		pairlt(0, res, alo, ahi, blo, bhi);
		break;
	case Ciugt:
		ew(Ocopy, i.to, res, R);
		pairlt(0, res, blo, bhi, alo, ahi);
		break;
	case Ciule:
		ew(Oxor, i.to, res, getcon(1, curf));
		pairlt(0, res, blo, bhi, alo, ahi);
		break;
	case Cislt:
		ew(Ocopy, i.to, res, R);
		pairlt(1, res, alo, ahi, blo, bhi);
		break;
	case Cisge:
		/* Cproc-Linux patch: see Ciuge above (a>=b signed
		 * is !(a<b); swapped+xor gave a<=b) */
		ew(Oxor, i.to, res, getcon(1, curf));
		pairlt(1, res, alo, ahi, blo, bhi);
		break;
	case Cisgt:
		ew(Ocopy, i.to, res, R);
		pairlt(1, res, blo, bhi, alo, ahi);
		break;
	case Cisle:
		ew(Oxor, i.to, res, getcon(1, curf));
		pairlt(1, res, blo, bhi, alo, ahi);
		break;
	default:
		die("i386 backend: bad l comparison");
	}
}

/* ---- l div/rem via backend helpers ---- */

static Ref
helpercon(const char *name)
{
	char buf[64];
	Con c;

	sprintf(buf, "\"%s\"", name);
	memset(&c, 0, sizeof c);
	c.type = CAddr;
	c.sym.id = intern(buf);
	return newcon(&c, curf);
}

/* external (libc) helper symbol: unquoted name, sym.type=0
 * (SGlo) so emit.c prints a plain direct call with no @plt;
 * Cproc-Linux guest binaries link libc.a statically */
static Ref
extcon(const char *name)
{
	Con c;

	memset(&c, 0, sizeof c);
	c.type = CAddr;
	c.sym.id = intern((char *)name);
	return newcon(&c, curf);
}

/* nonzero when r is an original Ks temp (before the isel-entry
 * reclass to Kw): distinguishes float-s arith (libcall) from
 * integer-w arith (native) after reclassing */
static int
wsks(Ref r)
{
	return rtype(r) == RTmp && r.val >= Tmp0 && r.val < norig
		&& wasks && wasks[r.val];
}

/* ---- zeh_* soft-float libcalls ----
 *
 * Generalizes selpairmul: operand words are stored lo-first
 * to a stack staging area (arg0 at the lowest address, the
 * cdecl layout a uint64/uint32 C callee expects), the helper
 * is called, and the result is copied out of %eax (and %edx
 * for 64-bit results) immediately after the call.  Emission
 * is in reverse execution order; the salloc cleanup is
 * emitted first so it executes last, keeping the result
 * copies adjacent to the call for spill.c. */
static void
selfloatcall(const char *sym, Ref *words, int nwords, int is64res,
	Ref dlo, Ref dhi)
{
	Ref base, at;
	int n, sz, asz;

	sz = 4 * nwords;
	asz = i386_stackalign(sz);
	base = ntmpw();
	ew(Osalloc, R, getcon(-asz, curf), R);
	if (is64res)
		ew(Ocopy, dhi, TMP(REDX), R);
	ew(Ocopy, dlo, TMP(REAX), R);
	emit(Ocall, Kw, R, extcon(sym), CALL(is64res ? 2 : 1));
	for (n=0; n<nwords; n++) {
		at = ntmpw();
		ew(Ostorew, R, words[n], at);
		ew(Oadd, at, base, getcon(4*n, curf));
	}
	ew(Osalloc, base, getcon(asz, curf), R);
}

/* float comparison: stage operands to zeh_fcmp{s,d}
 * (-1/0/1 ordered, 2 unordered), then one integer ewcmp.
 * The compare is emitted before the call in reverse emission
 * order so that it executes after the helper returns. */
static void
selfloatcmp(Ins i, int kc, int cc)
{
	Ref w[4], res;
	int nw;

	if (kc == Ks) {
		w[0] = i.arg[0];
		w[1] = i.arg[1];
		nw = 2;
	} else {
		getpair(i.arg[0], &w[0], &w[1]);
		getpair(i.arg[1], &w[2], &w[3]);
		nw = 4;
	}
	res = ntmpw();
	switch (cc - NCmpI) {
	case Cfeq: ewcmp(Oceqw, i.to, res, CON_Z); break;
	case Cfne: ewcmp(Ocnew, i.to, res, CON_Z); break;
	case Cflt: ewcmp(Ocsltw, i.to, res, CON_Z); break;
	case Cfle: ewcmp(Ocslew, i.to, res, CON_Z); break;
	case Cfgt: ewcmp(Oceqw, i.to, res, getcon(1, curf)); break;
	case Cfge: ewcmp(Ocultw, i.to, res, getcon(2, curf)); break;
	case Cfo: ewcmp(Ocnew, i.to, res, getcon(2, curf)); break;
	case Cfuo: ewcmp(Oceqw, i.to, res, getcon(2, curf)); break;
	default: die("i386 backend: bad float comparison");
	}
	selfloatcall(kc == Ks ? "zeh_fcmps" : "zeh_fcmpd",
		w, nw, 0, res, R);
}

/* ---- l mul via backend helper ----
 *
 * IL mul on integers is the low 64 bits of the product
 * (identical for signed and unsigned operands), so no
 * sign fixup is needed.  Mirrors selpairdivmod's unsigned
 * path: the four operand halves are stored to a 16-byte
 * stack area, .Lqbe_muldi3 is called (cdecl, %eax:%edx
 * result lo:hi), and the halves are copied back.  Because
 * the operands are on the stack before the call and the
 * result is copied out of %eax:%edx immediately after it,
 * the allocator can never place a still-live operand in
 * %eax/%edx across the helper's mull sequence (the call
 * already clobbers all caller-saved registers, exactly as
 * for the div/rem helpers).  Inside the helper, hand asm
 * uses "mull" (%edx:%eax = %eax * operand) for the three
 * contributing partial products; ahi*bhi contributes only
 * bits >= 64 and is dropped.  The helper is printed once
 * by i386_emitfin() when i386_usemul is set.  Emission is
 * in reverse execution order (emit() prepends). */
extern int i386_usemul; /* defined in emit.c */
static void
selpairmul(Ins i)
{
	Ref alo, ahi, blo, bhi, base, at;
	int n;

	i386_usemul = 1;
	getpair(i.arg[0], &alo, &ahi);
	getpair(i.arg[1], &blo, &bhi);
	base = ntmpw();
	/* cleanup (executes last) */
	ew(Osalloc, R, getcon(-16, curf), R);
	ew(Ocopy, pairhi[i.to.val], TMP(REDX), R);
	ew(Ocopy, pairlo[i.to.val], TMP(REAX), R);
	emit(Ocall, Kw, R, helpercon(".Lqbe_muldi3"), CALL(2));
	for (n=0; n<4; n++) {
		Ref val;

		switch (n) {
		case 0: val = alo; break;
		case 1: val = ahi; break;
		case 2: val = blo; break;
		default: val = bhi; break;
		}
		at = ntmpw();
		ew(Ostorew, R, val, at);
		ew(Oadd, at, base, getcon(4*n, curf));
	}
	ew(Osalloc, base, getcon(16, curf), R);
}

static void
selpairdivmod(Ins i, int isrem, int issigned)
{
	Ref alo, ahi, blo, bhi, dlo, dhi;
	Ref nlo, nhi, vlo, vhi, maskn, maskd, base, at, m;
	const char *hname;
	int n;

	i386_usediv = 1;
	getpair(i.arg[0], &alo, &ahi);
	getpair(i.arg[1], &blo, &bhi);
	dlo = pairlo[i.to.val];
	dhi = pairhi[i.to.val];
	hname = isrem ? ".Lqbe_umoddi3" : ".Lqbe_udivdi3";
	base = ntmpw();
	/* Cproc-Linux patch: the dividend and divisor sign
	 * masks must be distinct temporaries -- sharing
	 * one made xor(maskn,maskd) always zero, so
	 * signed div/rem never applied the sign fixup
	 * (and rem used the divisor's sign even for
	 * the div case). */
	maskn = ntmpw();
	maskd = ntmpw();
	if (issigned) {
		nlo = ntmpw(); nhi = ntmpw();
		vlo = ntmpw(); vhi = ntmpw();
	} else {
		nlo = alo; nhi = ahi;
		vlo = blo; vhi = bhi;
	}

	/* Emission order is reverse execution order.  Exec:
	 *   [signed abs of dividend -> (nlo,nhi), of divisor
	 *    -> (vlo,vhi)]; sub %esp,16; store 4 args; call
	 *   helper; add %esp,16; (dlo,dhi)=%eax:%edx;
	 *   [signed sign fixup of (dlo,dhi)]. */
	/* cleanup emitted first (executes last, after the
	 * result copies, so spill's call-copy grouping sees
	 * the copies immediately following the call) */
	ew(Osalloc, R, getcon(-16, curf), R);
	if (issigned) {
		m = ntmpw();
		pairnegif(dlo, dhi, isrem ? maskn : m);
		if (!isrem)
			ew(Oxor, m, maskn, maskd);
	}
	ew(Ocopy, dhi, TMP(REDX), R);
	ew(Ocopy, dlo, TMP(REAX), R);
	emit(Ocall, Kw, R, helpercon(hname), CALL(2));
	/* the emitted call ins is at curi now; fixw not
	 * needed (target is a symbol constant, no args) */
	for (n=0; n<4; n++) {
		Ref val;

		switch (n) {
		case 0: val = nlo; break;
		case 1: val = nhi; break;
		case 2: val = vlo; break;
		default: val = vhi; break;
		}
		at = ntmpw();
		ew(Ostorew, R, val, at);
		ew(Oadd, at, base, getcon(4*n, curf));
	}
	ew(Osalloc, base, getcon(16, curf), R);
	if (issigned) {
		/* abs divisor (executes second) */
		pairnegif(vlo, vhi, maskd);
		ew(Ocopy, vhi, bhi, R);
		ew(Ocopy, vlo, blo, R);
		ew(Osar, maskd, bhi, getcon(31, curf));
		/* abs dividend (executes first) */
		pairnegif(nlo, nhi, maskn);
		ew(Ocopy, nhi, ahi, R);
		ew(Ocopy, nlo, alo, R);
		ew(Osar, maskn, ahi, getcon(31, curf));
	}
}

/* ---- addressing-mode matcher ---- */

static Ref
unwraplo(Ref r)
{
	if (rtype(r) == RTmp && r.val >= Tmp0 && r.val < norig
	&& (curf->tmp[r.val].cls == Kl || curf->tmp[r.val].cls == Kd))
		return pairlo[r.val];
	return r;
}

static int
matchrec(Ref r, Addr *a, int depth)
{
	Ins *d;
	Con *c;
	int64_t v;

	if (depth > 32)
		return 0;
	switch (rtype(r)) {
	case RCon:
		c = &curf->con[r.val];
		if (c->type == CBits) {
			if (a->offset.type == CBits
			&& (c->bits.i < INT32_MIN || c->bits.i > INT32_MAX))
				return 0;
			if (!addcon(&a->offset, c, 1))
				return 0;
			if (a->offset.type == CBits
			&& (a->offset.bits.i < INT32_MIN
			 || a->offset.bits.i > INT32_MAX)) {
				a->offset.type = CUndef;
				return 0;
			}
			return 1;
		}
		if (c->type == CAddr)
			return addcon(&a->offset, c, 1);
		return 0;
	case RSlot:
		if (!req(a->base, R))
			return 0;
		a->base = r;
		return 1;
	case RTmp:
		if (r.val < Tmp0 || r.val >= norig)
			goto Base;
		if (!defhas[r.val])
			goto Base;
		d = &defins[r.val];
		switch (d->op) {
		case Oadd:
			return matchrec(d->arg[0], a, depth+1)
			&& matchrec(d->arg[1], a, depth+1);
		case Ocopy:
			/* Cproc-Linux patch: never fold an address
			 * through a copy from a register.  ABI
			 * lowering defines Kl temps by copies
			 * from %eax/%edx (call results); folding
			 * base=%eax would make the register --
			 * not the temp -- live across blocks,
			 * which spill/rega do not model (the
			 * call that defined it is in another
			 * block and clobbers registers).  Keep
			 * the temp itself as the base. */
			if (rtype(d->arg[0]) == RTmp
			&& d->arg[0].val < Tmp0)
				goto Base;
			return matchrec(d->arg[0], a, depth+1);
		case Omul: {
			Ref idx, cr;
			int64_t s;

			if (rtype(d->arg[1]) == RCon
			&& curf->con[d->arg[1].val].type == CBits) {
				cr = d->arg[1];
				idx = d->arg[0];
			} else if (rtype(d->arg[0]) == RCon
			&& curf->con[d->arg[0].val].type == CBits) {
				cr = d->arg[0];
				idx = d->arg[1];
			} else
				goto Base;
			s = curf->con[cr.val].bits.i;
			if (s != 1 && s != 2 && s != 4 && s != 8)
				goto Base;
			if (!req(a->index, R))
				return 0;
			a->index = unwraplo(idx);
			a->scale = (int)s;
			return 1;
		}
		case Oshl:
			if (d->cls == Kw || d->cls == Kl) {
				if (rtype(d->arg[1]) != RCon)
					goto Base;
				c = &curf->con[d->arg[1].val];
				if (c->type != CBits
				|| c->bits.i < 0 || c->bits.i > 3)
					goto Base;
				if (!req(a->index, R))
					return 0;
				a->index = unwraplo(d->arg[0]);
				a->scale = 1 << (int)c->bits.i;
				return 1;
			}
			goto Base;
		default:
			goto Base;
		}
	Base:
		if (!req(a->base, R))
			return 0;
		a->base = unwraplo(r);
		return 1;
	default:
		return 0;
	}
	(void)v;
}

/* try to fold an address temp into a Mem operand */
static Ref
matchaddr(Ref r)
{
	Addr a;

	if (rtype(r) != RTmp)
		return r;
	memset(&a, 0, sizeof a);
	a.offset.type = CUndef;
	a.base = R;
	a.index = R;
	a.scale = 1;
	if (!matchrec(r, &a, 0))
		return r;
	if (req(a.base, R) && req(a.index, R)
	&& a.offset.type == CUndef)
		return r;
	/* a lone base identical to r is already fine as-is,
	 * but a folded form is equivalent; keep it simple
	 * and only fold when something was gained */
	if (req(a.base, r) && req(a.index, R)
	&& a.offset.type == CUndef)
		return r;
	vgrow(&curf->mem, ++curf->nmem);
	if (!a.scale)
		a.scale = 1;
	curf->mem[curf->nmem-1] = a;
	return MEM(curf->nmem-1);
}

/* ---- l shifts by register (backend helper) ----
 *
 * Mirrors selpairmul: operand halves and the low half
 * of the count are stored to a 16-byte stack area,
 * .Lqbe_shiftldi3 is called (cdecl; args lo, hi,
 * count, kind 0=shl/1=shr/2=sar; result %eax:%edx),
 * halves copied back.  The helper masks the count
 * to 6 bits (shifts by >=64 yield 0 resp. the sign,
 * per IL semantics) and is printed by emit.c when
 * i386_useshift is set.  Emission is in reverse
 * execution order. */
extern int i386_useshift; /* defined in emit.c */
static void
selpairshiftreg(Ins i, int op)
{
	Ref alo, ahi, cnt, cnthi, base, at;
	int n, kind;

	i386_useshift = 1;
	getpair(i.arg[0], &alo, &ahi);
	if (rtype(i.arg[1]) == RTmp && i.arg[1].val >= Tmp0
	&& curf->tmp[i.arg[1].val].cls == Kl) {
		cnt = pairlo[i.arg[1].val];
		cnthi = pairhi[i.arg[1].val];
	} else if (rtype(i.arg[1]) == RTmp) {
		cnt = i.arg[1];
		cnthi = CON_Z;
	} else
		die("i386 backend: bad l shift count");
	kind = op == Oshl ? 0 : op == Oshr ? 1 : 2;
	base = ntmpw();
	ew(Osalloc, R, getcon(-i386_stackalign(20), curf), R);
	ew(Ocopy, pairhi[i.to.val], TMP(REDX), R);
	ew(Ocopy, pairlo[i.to.val], TMP(REAX), R);
	emit(Ocall, Kw, R, helpercon(".Lqbe_shiftldi3"), CALL(2));
	for (n=0; n<5; n++) {
		Ref val;

		switch (n) {
		case 0: val = alo; break;
		case 1: val = ahi; break;
		case 2: val = cnt; break;
		case 3: val = cnthi; break;
		default: val = getcon(kind, curf); break;
		}
		at = ntmpw();
		ew(Ostorew, R, val, at);
		ew(Oadd, at, base, getcon(4*n, curf));
	}
	ew(Osalloc, base, getcon(i386_stackalign(20), curf), R);
}

/* ---- l shifts by immediate ---- */

static void
selpairshift(Ins i, int op)
{
	Ref alo, ahi, dlo, dhi, t;
	int64_t n;
	Con *c;

	if (rtype(i.arg[1]) != RCon
	|| curf->con[i.arg[1].val].type != CBits) {
		selpairshiftreg(i, op);
		return;
	}
	getpair(i.arg[0], &alo, &ahi);
	dlo = pairlo[i.to.val];
	dhi = pairhi[i.to.val];
	c = &curf->con[i.arg[1].val];
	n = c->bits.i;
	if (n == 0) {
		ew(Ocopy, dhi, ahi, R);
		ew(Ocopy, dlo, alo, R);
		return;
	}
	if (n < 0 || n >= 64) {
		if (op == Osar) {
			/* emission is reverse execution order: the
			 * sar must be emitted last so it runs first,
			 * before either copy reads t */
			t = ntmpw();
			ew(Ocopy, dlo, t, R);
			ew(Ocopy, dhi, t, R);
			ew(Osar, t, ahi, getcon(31, curf));
		} else {
			ew(Ocopy, dhi, CON_Z, R);
			ew(Ocopy, dlo, CON_Z, R);
		}
		return;
	}
	if (n < 32) {
		switch (op) {
		case Oshl:
			t = ntmpw();
			ew(Oor, dhi, dhi, t);
			ew(Oshr, t, alo, getcon(32-n, curf));
			ew(Oshl, dhi, ahi, getcon(n, curf));
			ew(Oshl, dlo, alo, getcon(n, curf));
			break;
		case Oshr:
			t = ntmpw();
			ew(Oor, dlo, dlo, t);
			ew(Oshl, t, ahi, getcon(32-n, curf));
			ew(Oshr, dlo, alo, getcon(n, curf));
			ew(Oshr, dhi, ahi, getcon(n, curf));
			break;
		case Osar:
			t = ntmpw();
			ew(Oor, dlo, dlo, t);
			ew(Oshl, t, ahi, getcon(32-n, curf));
			ew(Oshr, dlo, alo, getcon(n, curf));
			ew(Osar, dhi, ahi, getcon(n, curf));
			break;
		}
		return;
	}
	/* 32 <= n < 64: the result crosses the half-word
	 * boundary -- shl takes alo into dhi, shr/sar take
	 * ahi into dlo (sar sign-fills dhi).  Emission is in
	 * reverse execution order, so each shift is emitted
	 * after the copy that must run after it. */
	switch (op) {
	case Oshl:
		ew(Ocopy, dlo, CON_Z, R);
		ew(Oshl, dhi, alo, getcon(n-32, curf));
		break;
	case Oshr:
		ew(Ocopy, dhi, CON_Z, R);
		ew(Oshr, dlo, ahi, getcon(n-32, curf));
		break;
	case Osar:
		t = ntmpw();
		ew(Ocopy, dhi, t, R);
		ew(Osar, t, ahi, getcon(31, curf));
		ew(Osar, dlo, ahi, getcon(n-32, curf));
		break;
	}
}

/* ---- l load/store pairs ---- */

/* fresh copy of a Mem object: rega rewrites base/index
 * in place per instruction, so a Mem must never be
 * shared between two instructions */
static Ref
memcopy(Ref r)
{
	vgrow(&curf->mem, ++curf->nmem);
	curf->mem[curf->nmem-1] = curf->mem[r.val];
	return MEM(curf->nmem-1);
}

static void
selpairload(Ins i)
{
	Ref alo, ahi, dlo, dhi;
	int needadd;
	Ins *ii;

	dlo = pairlo[i.to.val];
	dhi = pairhi[i.to.val];
	addrpair(matchaddr(i.arg[0]), &alo, &ahi, &needadd);
	/* exec: [add ahi,alo,4]; dhi = load [ahi]; dlo = load [alo]
	 * for Oload; sub-word loads fill lo, hi from sign/zero. */
	if (i.op == Oload) {
		ii = ew(Oload, dhi, ahi, R);
		ii->vol = i.vol;
		if (needadd) {
			/* Cproc-Linux patch: never use one Mem
			 * object in two instructions (the lo
			 * load and this add): rega rewrites
			 * Mem base/index in place, so the
			 * second use would see the first use's
			 * registers and trip its allocation
			 * asserts.  Materialise the address
			 * with a lea temp for the add. */
			Ref atmp;

			atmp = rtype(alo) == RMem ? ntmpw() : alo;
			ew(Oadd, ahi, atmp, getcon(4, curf));
			if (!req(atmp, alo))
				ew(Oaddr, atmp, memcopy(alo), R);
		}
		ii = ew(Oload, dlo, alo, R);
		ii->vol = i.vol;
		return;
	}
	ii = ew(i.op, dlo, alo, R);
	ii->vol = i.vol;
	switch (i.op) {
	case Oloadsb:
	case Oloadsh:
	case Oloadsw:
		ew(Osar, dhi, dlo, getcon(31, curf));
		break;
	default: /* ub, uh, uw */
		ew(Ocopy, dhi, CON_Z, R);
		break;
	}
}

static void
selpairstore(Ins i)
{
	Ref vlo, vhi, alo, ahi;
	int needadd;
	Ins *ii;

	/* Cproc-Linux patch: storel ins carry cls Kw from the
	 * parser, and copy propagation can substitute a
	 * Kw temp (e.g. a compare result, zero-extended
	 * in its register) for the original Kl temp.
	 * Store it zero-extended instead of asserting
	 * in getpair; amd64 tolerates this because its
	 * Kw results are already zero-extended. */
	if (rtype(i.arg[0]) == RTmp && i.arg[0].val >= Tmp0
	&& curf->tmp[i.arg[0].val].cls == Kw) {
		vlo = i.arg[0];
		vhi = CON_Z;
	} else
		getpair(i.arg[0], &vlo, &vhi);
	addrpair(matchaddr(i.arg[1]), &alo, &ahi, &needadd);
	ii = ew(Ostorew, R, vhi, ahi);
	ii->vol = i.vol;
	if (needadd) {
		/* see selpairload: no shared Mem objects */
		Ref atmp;

		atmp = rtype(alo) == RMem ? ntmpw() : alo;
		ew(Oadd, ahi, atmp, getcon(4, curf));
		if (!req(atmp, alo))
			ew(Oaddr, atmp, memcopy(alo), R);
	}
	ii = ew(Ostorew, R, vlo, alo);
	ii->vol = i.vol;
	/* volatile: both halves are emitted; there is no
	 * special encoding (optimizer-level property) */
}

/* ---- main selection ---- */

static void
selwdiv(Ins i)
{
	Ref r0, res, oth;
	int dvop;

	if (i.op == Odiv || i.op == Oudiv) {
		res = TMP(REAX);
		oth = TMP(REDX);
	} else {
		res = TMP(REDX);
		oth = TMP(REAX);
	}
	dvop = (i.op == Odiv || i.op == Orem) ? Oxidiv : Oxdiv;
	/* exec: [copy divisor if const]; eax=arg0;
	 * [cltd | edx=0]; idiv/div divisor; dummy copy
	 * from the unused result register; copy result.
	 * Emission is the exact reverse.
	 *
	 * Cproc-Linux patch (mirrors amd64/isel.c): the dummy
	 * copy from the unused result register and the
	 * explicit Osign to=%edx,arg=%eax model the
	 * implicit %eax/%edx definitions of idiv/cltd
	 * for spill.c/rega.c.  Without them the defining
	 * copy to %edx (unsigned) trips spill's "dead
	 * reg" assert, %edx stays spuriously live before
	 * cltd, and rega sees unmapped register uses. */
	ew(Ocopy, i.to, res, R);
	ew(Ocopy, R, oth, R);
	if (rtype(i.arg[1]) == RCon) {
		r0 = ntmpw();
		ew(dvop, R, r0, R);
	} else
		ew(dvop, R, i.arg[1], R);
	if (i.op == Odiv || i.op == Orem)
		emit(Osign, Kw, TMP(REDX), TMP(REAX), R);
	else
		ew(Ocopy, TMP(REDX), CON_Z, R);
	ew(Ocopy, TMP(REAX), i.arg[0], R);
	if (rtype(i.arg[1]) == RCon)
		ew(Ocopy, r0, i.arg[1], R);
}

static void
sel(Ins i, Fn *fn)
{
	Ins *ii;
	int kc, cc;

	(void)fn;
	if (i.op == Onop || i.op == Obarrier)
		return;
	if (i.op == Oblit0 || i.op == Oblit1
	|| i.op == Ovastart || i.op == Ovaarg
	|| ispar(i.op) || isarg(i.op))
		die("i386 backend: internal op %s reached isel",
			optab[i.op].name);
	/* float select/flag ops are unreachable (cansel=0); die
	 * loudly rather than falling through to a wrong generic
	 * lowering */
	if (isxsel(i.op) || i.op == Oafcmp
	|| INRANGE(i.op, Oflagfeq, Oflagfuo))
		die("i386 backend: unsupported float-select op %s",
			optab[i.op].name);

	/* bitcast pairs: d<-l and l<-d are pair copies; s<->w
	 * casts fall through to the generic Kw copy below */
	if (i.op == Ocast && i.cls == Kd) {
		Ref alo, ahi;

		getpair(i.arg[0], &alo, &ahi);
		ew(Ocopy, pairhi[i.to.val], ahi, R);
		ew(Ocopy, pairlo[i.to.val], alo, R);
		return;
	}
	if (i.op == Ocast && i.cls == Kl && rtype(i.arg[0]) == RTmp
	&& i.arg[0].val >= Tmp0 && i.arg[0].val < norig
	&& curf->tmp[i.arg[0].val].cls == Kd) {
		Ref alo, ahi;

		getpair(i.arg[0], &alo, &ahi);
		ew(Ocopy, pairhi[i.to.val], ahi, R);
		ew(Ocopy, pairlo[i.to.val], alo, R);
		return;
	}
	if (i.op == Ocast && i.cls == Kl && rtype(i.arg[0]) == RCon
	&& curf->con[i.arg[0].val].type == CBits
	&& curf->con[i.arg[0].val].flt == 2) {
		Ref alo, ahi;

		getpair(i.arg[0], &alo, &ahi);
		ew(Ocopy, pairhi[i.to.val], ahi, R);
		ew(Ocopy, pairlo[i.to.val], alo, R);
		return;
	}

	/* float<->int conversions and exts/truncd, by op: the
	 * 32- and 64-bit result forms use different helpers
	 * (saturation is width-specific, see softfloat.h) */
	if (i.op == Oexts || i.op == Otruncd
	|| i.op == Ostosi || i.op == Ostoui
	|| i.op == Odtosi || i.op == Odtoui
	|| i.op == Oswtof || i.op == Ouwtof
	|| i.op == Osltof || i.op == Oultof) {
		Ref w[2], dlo, dhi;
		const char *sym;
		int nw, is64;

		dlo = i.to;
		dhi = R;
		is64 = 0;
		switch (i.op) {
		case Oexts:
			w[0] = i.arg[0];
			nw = 1;
			sym = "zeh_fexts";
			is64 = 1;
			dlo = pairlo[i.to.val];
			dhi = pairhi[i.to.val];
			break;
		case Otruncd:
			getpair(i.arg[0], &w[0], &w[1]);
			nw = 2;
			sym = "zeh_ftruncd";
			break;
		case Ostosi:
			w[0] = i.arg[0];
			nw = 1;
			if (i.cls == Kl) {
				sym = "zeh_s2si64";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_s2si32";
			break;
		case Ostoui:
			w[0] = i.arg[0];
			nw = 1;
			if (i.cls == Kl) {
				sym = "zeh_s2ui64";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_s2ui32";
			break;
		case Odtosi:
			getpair(i.arg[0], &w[0], &w[1]);
			nw = 2;
			if (i.cls == Kl) {
				sym = "zeh_d2si64";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_d2si32";
			break;
		case Odtoui:
			getpair(i.arg[0], &w[0], &w[1]);
			nw = 2;
			if (i.cls == Kl) {
				sym = "zeh_d2ui64";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_d2ui32";
			break;
		case Oswtof:
			w[0] = i.arg[0];
			nw = 1;
			if (i.cls == Kd) {
				sym = "zeh_si32tod";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_si32tos";
			break;
		case Ouwtof:
			w[0] = i.arg[0];
			nw = 1;
			if (i.cls == Kd) {
				sym = "zeh_ui32tod";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_ui32tos";
			break;
		case Osltof:
			getpair(i.arg[0], &w[0], &w[1]);
			nw = 2;
			if (i.cls == Kd) {
				sym = "zeh_si64tod";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_si64tos";
			break;
		default: /* Oultof */
			getpair(i.arg[0], &w[0], &w[1]);
			nw = 2;
			if (i.cls == Kd) {
				sym = "zeh_ui64tod";
				is64 = 1;
				dlo = pairlo[i.to.val];
				dhi = pairhi[i.to.val];
			} else
				sym = "zeh_ui64tos";
			break;
		}
		selfloatcall(sym, w, nw, is64, dlo, dhi);
		return;
	}

	/* fast/slow stack allocation */
	if (INRANGE(i.op, Oalloc, Oalloc1)) {
		Ref dlo;
		int64_t sz;

		if (rtype(i.to) == RTmp && i.to.val < norig
		&& curf->tmp[i.to.val].slot != -1) {
			int s;

			s = curf->tmp[i.to.val].slot;
			if (i.cls == Kl) {
				ew(Ocopy, pairhi[i.to.val], CON_Z, R);
				ew(Oaddr, pairlo[i.to.val], SLOT(s), R);
			} else
				ew(Oaddr, i.to, SLOT(s), R);
			return;
		}
		curf->dynalloc = 1;
		dlo = i.cls == Kl ? pairlo[i.to.val] : i.to;
		if (i.cls == Kl)
			ew(Ocopy, pairhi[i.to.val], CON_Z, R);
		if (rtype(i.arg[0]) == RCon
		&& curf->con[i.arg[0].val].type == CBits) {
			sz = curf->con[i.arg[0].val].bits.i;
			if (sz < 0 || sz >= INT_MAX-15)
				err("invalid alloc size %"PRId64, sz);
			sz = (sz + 15) & -16;
			ew(Osalloc, dlo, getcon(sz, curf), R);
			return;
		}
		{
			Ref t1, t2, src;

			t1 = ntmpw();
			t2 = ntmpw();
			src = i.arg[0];
			/* exec: t1=src+15 (w); t2=t1&-16;
			 * salloc dlo,t2 (+ hi=0 copy above) */
			ew(Osalloc, dlo, t2, R);
			ew(Oand, t2, t1, getcon(-16, curf));
			ew(Oadd, t1, src, getcon(15, curf));
		}
		return;
	}

	/* Kl comparisons produce a Kw result, so they are
	 * dispatched before the i.cls==Kl switch below */
	if (iscmp(i.op, &kc, &cc)) {
		if (kc == Kl) {
			selpaircmp(i, cc);
			return;
		}
		if (kc == Ks || kc == Kd) {
			selfloatcmp(i, kc, cc);
			return;
		}
		/* Kw comparisons fall through to Generic */
	} else if (i.cls == Kl || i.cls == Kd) {
		Ref alo, ahi, blo, bhi, dlo, dhi;

		/* Kd arith/neg are libcalls/inline xor (pairbin
		 * is integer-only and must never see a Kd op);
		 * every other Kd op (copy/load/store/swap/call)
		 * shares the Kl machinery below -- hidead() now
		 * guards on Kl, so Kd copies always emit both
		 * halves */
		if (i.cls == Kd && (i.op == Oadd || i.op == Osub
		|| i.op == Omul || i.op == Odiv)) {
			Ref w[4];
			const char *sym;

			getpair(i.arg[0], &w[0], &w[1]);
			getpair(i.arg[1], &w[2], &w[3]);
			sym = i.op == Oadd ? "zeh_faddd"
				: i.op == Osub ? "zeh_fsubd"
				: i.op == Omul ? "zeh_fmuld"
				: "zeh_fdivd";
			selfloatcall(sym, w, 4, 1,
				pairlo[i.to.val], pairhi[i.to.val]);
			return;
		}
		if (i.cls == Kd && i.op == Oneg) {
			getpair(i.arg[0], &alo, &ahi);
			ew(Oxor, pairhi[i.to.val], ahi,
				getcon(-2147483648LL, curf));
			ew(Ocopy, pairlo[i.to.val], alo, R);
			return;
		}

		switch (i.op) {
		case Oadd:
		case Osub:
		case Oand:
		case Oor:
		case Oxor:
			getpair(i.arg[0], &alo, &ahi);
			getpair(i.arg[1], &blo, &bhi);
			pairbin(i.op, pairlo[i.to.val], pairhi[i.to.val],
				alo, ahi, blo, bhi, hidead(i.to));
			return;
		case Oneg: {
			Ref t, tb;

			getpair(i.arg[0], &alo, &ahi);
			dlo = pairlo[i.to.val];
			if (hidead(i.to)) {
				ew(Oneg, dlo, alo, R);
				return;
			}
			dhi = pairhi[i.to.val];
			t = ntmpw();
			tb = ntmpw();
			/* exec: dlo=neg alo; tb=(alo!=0);
			 * t=0-ahi; dhi=t-tb */
			ew(Osub, dhi, t, tb);
			ew(Osub, t, CON_Z, ahi);
			ewcmp(Ocnew, tb, alo, CON_Z);
			ew(Oneg, dlo, alo, R);
			return;
		}
		case Oshl:
		case Oshr:
		case Osar:
			selpairshift(i, i.op);
			return;
		case Odiv:
			selpairdivmod(i, 0, 1);
			return;
		case Orem:
			selpairdivmod(i, 1, 1);
			return;
		case Oudiv:
			selpairdivmod(i, 0, 0);
			return;
		case Ourem:
			selpairdivmod(i, 1, 0);
			return;
		case Omul:
			selpairmul(i);
			return;
		case Ocopy:
			/* Ocopy-to-%eax/%edx halves (abi.c) emit
			 * only the corresponding half */
			if (isreg(i.to) && isreg(i.arg[0]))
				die("i386 backend: bad l copy");
			if (isreg(i.to)) {
				Ref half;

				getpair(i.arg[0], &alo, &ahi);
				half = i.to.val == REAX ? alo
					: i.to.val == REDX ? ahi : R;
				if (req(half, R))
					die("i386 backend: bad l copy dest");
				ew(Ocopy, i.to, half, R);
				return;
			}
			if (isreg(i.arg[0]) && rtype(i.to) == RTmp) {
				Ref half;

				half = i.arg[0].val == REAX
					? pairlo[i.to.val]
					: i.arg[0].val == REDX
					? pairhi[i.to.val] : R;
				if (req(half, R))
					die("i386 backend: bad l copy src");
				ew(Ocopy, half, i.arg[0], R);
				return;
			}
			if (rtype(i.to) == RSlot) {
				Ref lo2, hi2;
				int s;

				s = rsval(i.to);
				lo2 = i.to;
				hi2 = SLOT(s < 0 ? s - 1 : s + 1);
				getpair(i.arg[0], &alo, &ahi);
				ew(Ocopy, hi2, ahi, R);
				ew(Ocopy, lo2, alo, R);
				return;
			}
			getpair(i.arg[0], &alo, &ahi);
			if (!hidead(i.to))
				ew(Ocopy, pairhi[i.to.val], ahi, R);
			ew(Ocopy, pairlo[i.to.val], alo, R);
			return;
		case Oaddr:
			ew(Ocopy, pairhi[i.to.val], CON_Z, R);
			emit(Oaddr, Kw, pairlo[i.to.val], i.arg[0], R);
			ii = curi;
			fixw(&ii->arg[0], ii);
			return;
		case Osalloc:
			/* only from abi.c helpers */
			ew(Ocopy, pairhi[i.to.val], CON_Z, R);
			ew(Osalloc, pairlo[i.to.val], i.arg[0], R);
			return;
		case Oload:
			selpairload(i);
			return;
		case Ostorel:
		case Ostored:
			selpairstore(i);
			return;
		case Oextsw:
			dhi = pairhi[i.to.val];
			dlo = pairlo[i.to.val];
			ew(Osar, dhi, dlo, getcon(31, curf));
			ew(Ocopy, dlo, i.arg[0], R);
			return;
		case Oextuw:
		case Ouwcopy:
			dhi = pairhi[i.to.val];
			dlo = pairlo[i.to.val];
			ew(Ocopy, dhi, CON_Z, R);
			ew(Ocopy, dlo, i.arg[0], R);
			return;
		case Oextsb:
		case Oextub:
		case Oextsh:
		case Oextuh:
			dhi = pairhi[i.to.val];
			dlo = pairlo[i.to.val];
			if (i.op == Oextsb || i.op == Oextsh)
				ew(Osar, dhi, dlo, getcon(31, curf));
			else
				ew(Ocopy, dhi, CON_Z, R);
			ew(i.op, dlo, i.arg[0], R);
			return;
		case Ocast:
			die("i386 backend: int cast to l unsupported yet");
		case Oswap:
			getpair(i.arg[0], &alo, &ahi);
			getpair(i.arg[1], &blo, &bhi);
			ew(Oswap, R, alo, blo);
			/* note: hi swap emitted second executes
			 * first; halves are independent */
			ew(Oswap, R, ahi, bhi);
			return;
		case Ocall:
		case Odbgloc:
			goto Generic;
		default:
			if (isload(i.op)) {
				selpairload(i);
				return;
			}
			if (iscmp(i.op, &kc, &cc)) {
				if (kc != Kl)
					die("i386 backend: unexpected comparison class");
				selpaircmp(i, cc);
				return;
			}
			die("i386 backend: unsupported l op %s",
				optab[i.op].name);
		}
	}

Generic:
	/* w operations (and internal ops generated by abi.c);
	 * Ks temps were reclassed to Kw, so float-s arith/neg
	 * are recognized via wasks[] and go to libcalls/inline
	 * xor instead of native integer ops */
	if ((i.op == Oadd || i.op == Osub || i.op == Omul
	|| i.op == Odiv) && wsks(i.to)) {
		Ref w[2];
		const char *sym;

		w[0] = i.arg[0];
		w[1] = i.arg[1];
		sym = i.op == Oadd ? "zeh_fadds"
			: i.op == Osub ? "zeh_fsubs"
			: i.op == Omul ? "zeh_fmuls" : "zeh_fdivs";
		selfloatcall(sym, w, 2, 0, i.to, R);
		return;
	}
	if (i.op == Oneg && wsks(i.to)) {
		ew(Oxor, i.to, i.arg[0],
			getcon(-2147483648LL, curf));
		return;
	}
	if (iscmp(i.op, &kc, &cc)) {
		Ref a0, a1;
		int c;

		if (kc != Kw)
			die("i386 backend: unexpected comparison class");
		a0 = i.arg[0];
		a1 = i.arg[1];
		c = cc;
		emit(Oflag+c, Kw, i.to, R, R);
		if (rtype(a0) == RCon) {
			Ref t;

			t = ntmpw();
			ew(Oxcmp, R, t, a1);
			ew(Ocopy, t, a0, R);
		} else
			ew(Oxcmp, R, a0, a1);
		return;
	}
	switch (i.op) {
	case Odiv:
	case Orem:
	case Oudiv:
	case Ourem:
		selwdiv(i);
		return;
	case Osar:
	case Oshr:
	case Oshl:
		if (rtype(i.arg[1]) == RCon) {
			ii = ew(i.op, i.to, i.arg[0], i.arg[1]);
			(void)ii;
			return;
		}
		{
			Ref cnt, dest;

			cnt = i.arg[1];
			dest = i.to;
			/* exec: ecx=cnt; dest = arg0 shift
			 * count; dummy copy from %ecx.
			 * Cproc-Linux patch (mirrors amd64): the
			 * dummy Ocopy to=R,arg=%ecx, executed
			 * after the shift, makes rega map %ecx
			 * before it allocates the shift's %ecx
			 * operand walking backwards. */
			emit(Ocopy, Kw, R, TMP(RECX), R);
			emit(i.op, Kw, dest, i.arg[0], TMP(RECX));
			ii = curi;
			fixw(&ii->arg[0], ii);
			ew(Ocopy, TMP(RECX), cnt, R);
		}
		return;
	case Oloadsw:
	case Oloaduw:
		/* Kw forms are plain 32-bit loads */
		ii = ew(Oload, i.to, matchaddr(i.arg[0]), R);
		ii->vol = i.vol;
		return;
	default:
		break;
	}
	if (isload(i.op)) {
		ii = ew(i.op, i.to, matchaddr(i.arg[0]), R);
		ii->vol = i.vol;
		/* volatile w loads emit the plain mov (see
		 * emit.c); marking is only for the passes */
		return;
	}
	if (i.op == Ostorel) {
		/* storel ins carry cls Kw from the parser */
		selpairstore(i);
		return;
	}
	if (i.op == Ostores) {
		/* value temp was reclassed Ks->Kw: one word */
		ii = ew(Ostorew, R, i.arg[0], matchaddr(i.arg[1]));
		ii->vol = i.vol;
		return;
	}
	if (i.op == Ostored) {
		selpairstore(i);
		return;
	}
	if (isstore(i.op)) {
		ii = ew(i.op, R, i.arg[0], matchaddr(i.arg[1]));
		ii->vol = i.vol;
		return;
	}
	if (i.op == Ocall) {
		emit(i.op, i.cls, R, i.arg[0], i.arg[1]);
		ii = curi;
		fixw(&ii->arg[0], ii);
		return;
	}
	if (i.op == Oextsw || i.op == Oextuw || i.op == Ouwcopy) {
		ew(Ocopy, i.to, i.arg[0], R);
		return;
	}
	if (i.op == Ocast) {
		/* Kw cast (int<->float already rejected):
		 * a plain copy of the low word */
		ew(Ocopy, i.to, i.arg[0], R);
		return;
	}
	/* generic w op: emit then fix operands */
	emiti(i);
	ii = curi;
	fixw(&ii->arg[0], ii);
	fixw(&ii->arg[1], ii);
}

static void
seljmp(Blk *b, Fn *fn)
{
	Ref a, t;
	Ins *ii;

	(void)fn;
	/* belt-and-braces: float jf-jumps cannot occur with
	 * cansel=0 (no if-conversion), but a hand-written .ssa
	 * could carry one; the jump arg is the w-class cmp
	 * result temp from selfloatcmp, so rewrite to an
	 * integer cc against 0 (or 2 for o/uo) */
	if (Jjffeq <= b->jmp.type && b->jmp.type <= Jjffuo) {
		int icc;
		Ref thr;

		a = b->jmp.arg;
		if (rtype(a) == RCon) {
			t = ntmpw();
			ew(Ocopy, t, a, R);
			a = t;
		}
		switch (b->jmp.type - Jjffeq) {
		case Cfeq: icc = Cieq; thr = CON_Z; break;
		case Cfne: icc = Cine; thr = CON_Z; break;
		case Cflt: icc = Cislt; thr = CON_Z; break;
		case Cfle: icc = Cisle; thr = CON_Z; break;
		case Cfgt: icc = Cieq; thr = getcon(1, curf); break;
		case Cfge: icc = Ciult; thr = getcon(2, curf); break;
		case Cfo: icc = Cine; thr = getcon(2, curf); break;
		case Cfuo: icc = Cieq; thr = getcon(2, curf); break;
		default: die("i386 backend: bad float jump");
		}
		emit(Oxcmp, Kw, R, a, thr);
		ii = curi;
		fixw(&ii->arg[0], ii);
		fixw(&ii->arg[1], ii);
		b->jmp.arg = a;
		b->jmp.type = Jjf + icc;
		return;
	}
	if (b->jmp.type != Jjnz)
		return;
	a = b->jmp.arg;
	if (rtype(a) == RTmp && a.val >= Tmp0) {
		Ins *fi, *fj;
		int kc, cc;

		/* Fuse a comparison whose result is used only by this
		 * branch into a direct condition-code jump.  Other SSA
		 * instructions may sit between the compare and the branch;
		 * the compare is moved after them (emitted now, before the
		 * sel loop prepends the rest of the block). */
		fi = 0;
		for (fj = b->ins; fj < &b->ins[b->nins]; fj++)
			if (fj->op != Onop && req(fj->to, a)) {
				fi = fj;
				break;
			}
		if (fi && fn->tmp[a.val].nuse == 1
		&& iscmp(fi->op, &kc, &cc) && kc == Kw) {
			Ref a0, a1;

			a0 = fi->arg[0];
			a1 = fi->arg[1];
			*fi = (Ins){.op = Onop};
			if (rtype(a0) == RCon) {
				Ref tv;

				tv = ntmpw();
				ew(Oxcmp, R, tv, a1);
				ew(Ocopy, tv, a0, R);
			} else
				ew(Oxcmp, R, a0, a1);
			b->jmp.arg = R;
			b->jmp.type = Jjf + cc;
			return;
		}
	}
	if (rtype(a) == RTmp && a.val >= Tmp0 && a.val < norig
	&& curf->tmp[a.val].cls == Kl) {
		t = ntmpw();
		ew(Oor, t, pairlo[a.val], pairhi[a.val]);
		a = t;
	} else if (rtype(a) != RTmp || a.val >= Tmp0) {
		if (rtype(a) == RCon) {
			t = ntmpw();
			ew(Ocopy, t, a, R);
			a = t;
		}
	}
	emit(Oxcmp, Kw, R, a, CON_Z);
	ii = curi;
	fixw(&ii->arg[0], ii);
	b->jmp.arg = a;
	b->jmp.type = Jjf + Cine;
}

void
i386_isel(Fn *fn)
{
	Blk *b, **sb;
	Ins *i;
	Phi *p;
	uint n;
	int al, changed;
	int64_t sz;

	curf = fn;
	norig = fn->ntmp;
	pairlo = emalloc(norig * sizeof pairlo[0]);
	pairhi = emalloc(norig * sizeof pairhi[0]);
	defins = emalloc(norig * sizeof defins[0]);
	defhas = emalloc(norig * sizeof defhas[0]);
	memset(pairlo, 0, norig * sizeof pairlo[0]);
	memset(pairhi, 0, norig * sizeof pairhi[0]);
	memset(defins, 0, norig * sizeof defins[0]);
	memset(defhas, 0, norig * sizeof defhas[0]);

	/* snapshot current (post-abi) definitions: copy the
	 * Ins structs (see defins declaration -- pointers into
	 * block ins arrays dangle once idup() rewrites a block) */
	for (b=fn->start; b; b=b->link)
		for (i=b->ins; i<&b->ins[b->nins]; i++)
			if (rtype(i->to) == RTmp && i->to.val >= Tmp0
			&& i->to.val < norig) {
				defins[i->to.val] = *i;
				defhas[i->to.val] = 1;
			}

	/* Ks -> Kw reclass (snapshot above keeps original
	 * classes for matchrec): with NFPR=0 a surviving Ks
	 * temp would land in live/spill's empty FPR file.
	 * wasks[] remembers the original Ks temps so sel()
	 * can still route s arith/neg to libcalls.  This must
	 * run before pair creation and phi splitting. */
	wasks = emalloc(norig * sizeof wasks[0]);
	memset(wasks, 0, norig * sizeof wasks[0]);
	for (n=Tmp0; n<(uint)norig; n++)
		if (fn->tmp[n].cls == Ks) {
			wasks[n] = 1;
			fn->tmp[n].cls = Kw;
		}
	for (b=fn->start; b; b=b->link) {
		for (p=b->phi; p; p=p->link)
			if (p->cls == Ks)
				p->cls = Kw;
		for (i=b->ins; i<&b->ins[b->nins]; i++)
			if (i->cls == Ks)
				i->cls = Kw;
	}

	/* hi-half liveness for Kl temps (see hidead): an
	 * original temp needs its hi half unless every use is
	 * a load/store address (RMem operands are not marked)
	 * or a Kl add/sub/and/or/xor/copy/phi whose own result
	 * needs its hi half.  Everything else marks. */
	hineed = emalloc(norig * sizeof hineed[0]);
	memset(hineed, 0, norig * sizeof hineed[0]);
	for (changed=1; changed;) {
		changed = 0;
		for (b=fn->start; b; b=b->link) {
			for (p=b->phi; p; p=p->link)
				if (p->cls == Kl && rtype(p->to) == RTmp
				&& p->to.val >= Tmp0 && p->to.val < norig
				&& hineed[p->to.val])
					for (n=0; n<p->narg; n++)
						changed |= hneedmark(p->arg[n]);
			for (i=b->ins; i<&b->ins[b->nins]; i++) {
				if (i->cls == Kl
				&& (i->op == Oadd || i->op == Osub
				|| i->op == Oand || i->op == Oor
				|| i->op == Oxor || i->op == Ocopy)
				&& rtype(i->to) == RTmp
				&& i->to.val >= Tmp0 && i->to.val < norig) {
					/* propagatable: args needed
					 * only if this result is */
					if (hineed[i->to.val]) {
						changed |= hneedmark(i->arg[0]);
						changed |= hneedmark(i->arg[1]);
					}
				} else if (isload(i->op)) {
					/* arg[0] is the address:
					 * lo half only (getaddress
					 * folds it; direct temps, not
					 * yet RMem, at this stage) */
				} else if (isstore(i->op)) {
					/* arg[0] is the value; arg[1]
					 * is the address (lo only) */
					changed |= hneedmark(i->arg[0]);
				} else {
					changed |= hneedmark(i->arg[0]);
					changed |= hneedmark(i->arg[1]);
				}
			}
			if (rtype(b->jmp.arg) == RTmp)
				changed |= hneedmark(b->jmp.arg);
		}
	}

	/* lo/hi pair temps for every pre-existing Kl/Kd temp */
	for (n=Tmp0; n<(uint)norig; n++)
		if (fn->tmp[n].cls == Kl || fn->tmp[n].cls == Kd) {
			pairlo[n] = newtmp("isel", Kw, fn);
			pairhi[n] = newtmp("isel", Kw, fn);
		}

	/* split Kl phis into lo/hi Kw phi pairs */
	for (b=fn->start; b; b=b->link) {
		Phi **pp, *np;

		np = 0;
		for (pp=&b->phi; *pp; ) {
			Phi *p0, *plo, *ph;

			p0 = *pp;
			if (p0->cls != Kl && p0->cls != Kd) {
				pp = &p0->link;
				continue;
			}
			*pp = p0->link;
			assert(rtype(p0->to) == RTmp);
			plo = alloc(sizeof *plo);
			ph = alloc(sizeof *ph);
			*plo = (Phi){
				.cls = Kw,
				.to = pairlo[p0->to.val],
				.narg = p0->narg,
				.blk = p0->blk,
				.arg = vnew(p0->narg, sizeof(Ref), PFn),
			};
			*ph = (Phi){
				.cls = Kw,
				.to = pairhi[p0->to.val],
				.narg = p0->narg,
				.blk = p0->blk,
				.arg = vnew(p0->narg, sizeof(Ref), PFn),
			};
			for (n=0; n<p0->narg; n++) {
				Ref lo, hi;

				getpair(p0->arg[n], &lo, &hi);
				plo->arg[n] = lo;
				ph->arg[n] = hi;
			}
			plo->link = np;
			np = plo;
			ph->link = np;
			np = ph;
			/* link the pair at the head; the loop
			 * continues with the rest of the list */
			plo->link = *pp;
			ph->link = plo;
			*pp = ph;
			pp = &plo->link;
			(void)np;
		}
	}

	/* assign slots to fast allocs */
	b = fn->start;
	for (al=Oalloc, n=4; al<=Oalloc1; al++, n*=2)
		for (i=b->ins; i<&b->ins[b->nins]; i++)
			if (i->op == al) {
				if (rtype(i->arg[0]) != RCon)
					break;
				sz = fn->con[i->arg[0].val].bits.i;
				if (sz < 0 || sz >= INT_MAX-15)
					err("invalid alloc size %"PRId64, sz);
				sz = (sz + n-1) & -n;
				sz /= 4;
				if (sz > INT_MAX - fn->slot)
					die("alloc too large");
				fn->tmp[i->to.val].slot = fn->slot;
				fn->slot += sz;
				fn->salign = 2 + al - Oalloc;
			}

	for (b=fn->start; b; b=b->link) {
		curi = &insb[NIns];
		for (sb=(Blk*[3]){b->s1, b->s2, 0}; *sb; sb++)
			for (p=(*sb)->phi; p; p=p->link) {
				uint a2;

				for (a2=0; p->blk[a2] != b; a2++)
					assert(a2+1 < p->narg);
				/* pair-phi args are already w
				 * refs; plain Kw phis go through
				 * fixw (slot temps -> lea) */
				fixw(&p->arg[a2], 0);
			}
		seljmp(b, fn);
		for (i=&b->ins[b->nins]; i!=b->ins;)
			sel(*--i, fn);
		idup(b, curi, &insb[NIns]-curi);
	}

	free(pairlo);
	free(pairhi);
	free(hineed);
	hineed = 0;
	free(wasks);
	wasks = 0;
	free(defins);
	free(defhas);
	pairlo = pairhi = 0;
	defins = 0;
	defhas = 0;

	if (debug['I']) {
		fprintf(stderr, "\n> After instruction selection:\n");
		printfn(fn, stderr);
	}
}



