#include "all.h"
#include "../x86asm.h"
#include <limits.h>
#include <string.h>

/* For x86_64, do the following:
 *
 * - check that constants are used only in
 *   places allowed
 * - ensure immediates always fit in 32b
 * - expose machine register contraints
 *   on instructions like division.
 * - implement fast locals (the streak of
 *   constant allocX in the first basic block)
 * - recognize complex addressing modes
 *
 * Invariant: the use counts that are used
 *            in sel() must be sound.  This
 *            is not so trivial, maybe the
 *            dce should be moved out...
 */

static int amatch(Addr *, Num *, Ref, Fn *);

extern int qbe_kernel_cmodel;

static int
noimm(Ref r, Fn *fn)
{
	int64_t val;

	if (rtype(r) != RCon)
		return 0;
	switch (fn->con[r.val].type) {
	case CAddr:
		/* we only support the 'small'
		 * code model of the ABI, this
		 * means that we can always
		 * address data with 32bits
		 */
		return 0;
	case CBits:
		val = fn->con[r.val].bits.i;
		return (val < INT32_MIN || val > INT32_MAX);
	default:
		die("invalid constant");
	}
}

static int
rslot(Ref r, Fn *fn)
{
	if (rtype(r) != RTmp)
		return -1;
	return fn->tmp[r.val].slot;
}

static int
hascon(Ref r, Con **pc, Fn *fn)
{
	switch (rtype(r)) {
	case RCon:
		*pc = &fn->con[r.val];
		return 1;
	case RMem:
		*pc = &fn->mem[r.val].offset;
		return 1;
	default:
		return 0;
	}
}

static void
fixarg(Ref *r, int k, Ins *i, Fn *fn)
{
	char buf[32];
	Addr a, *m;
	Con cc, *c;
	Ref r0, r1, r2, r3;
	int s, n, op;

	r1 = r0 = *r;
	s = rslot(r0, fn);
	op = i ? i->op : Ocopy;
	if (KBASE(k) == 1 && rtype(r0) == RCon) {
		/* Cproc-Linux patch: abi0 soft-float lowering must
		 * have reclassed every float operand; never fall
		 * back to the FP constant pool under -no-sse. */
		if (amd64_nosse)
			die("-no-sse: floating-point constant reached isel fixarg");
		/* load floating points from memory
		 * slots, they can't be used as
		 * immediates
		 */
		r1 = MEM(fn->nmem);
		vgrow(&fn->mem, ++fn->nmem);
		memset(&a, 0, sizeof a);
		a.offset.type = CAddr;
		n = stashbits(fn->con[r0.val].bits.i, KWIDE(k) ? 8 : 4);
		/* quote the name so that we do not
		 * add symbol prefixes on the apple
		 * target variant
		 */
		sprintf(buf, "\"%sfp%d\"", T.asloc, n);
		a.offset.sym.id = intern(buf);
		fn->mem[fn->nmem-1] = a;
	}
	else if (op == Ocall && r == &i->arg[0]
	&& rtype(r0) == RCon && fn->con[r0.val].type != CAddr) {
		/* use a temporary register so that we
		 * produce an indirect call
		 */
		r1 = newtmp("isel", Kl, fn);
		emit(Ocopy, Kl, r1, r0, R);
	}
	else if (op != Ocopy && k == Kl && noimm(r0, fn)) {
		/* load constants that do not fit in
		 * a 32bit signed integer into a
		 * long temporary
		 */
		r1 = newtmp("isel", Kl, fn);
		emit(Ocopy, Kl, r1, r0, R);
	}
	else if (qbe_kernel_cmodel && op != Ocall
	&& rtype(r0) == RCon
	&& fn->con[r0.val].type == CAddr
	&& (fn->con[r0.val].bits.i > 0x40000000LL
	 || fn->con[r0.val].bits.i < -0x40000000LL)) {
		/* Huge folded symbol offsets cannot be encoded in a
		 * PC32 displacement or an absolute 32-bit operand.
		 * Materialize the absolute address with Oaddr, which
		 * emits the 64-bit relocation under the kernel model.
		 * This must also apply to copies of such addresses so
		 * that they are not split into a base + offset add.
		 */
		r1 = newtmp("isel", Kl, fn);
		emit(Oaddr, Kl, r1, r0, R);
	}
	else if (s != -1) {
		/* load fast locals' addresses into
		 * temporaries right before the
		 * instruction
		 */
		r1 = newtmp("isel", Kl, fn);
		emit(Oaddr, Kl, r1, SLOT(s), R);
	}
	else if (op != Ocall && hascon(r0, &c, fn)
	&& c->type == CAddr && ((c->sym.type & SExt)
	 || (T.apple && c->sym.type == SThr))) {
		r1 = newtmp("isel", Kl, fn);
		if (c->bits.i) {
			r2 = newtmp("isel", Kl, fn);
			cc = (Con){.type = CBits};
			cc.bits.i = c->bits.i;
			r3 = newcon(&cc, fn);
			if (noimm(r3, fn)) {
				/* emit() prepends, so emit the add first
				 * and the constant copy after it to keep
				 * the definition before its use. */
				Ref r4 = newtmp("isel", Kl, fn);
				emit(Oadd, Kl, r1, r2, r4);
				emit(Ocopy, Kl, r4, r3, R);
			} else
				emit(Oadd, Kl, r1, r2, r3);
		} else
			r2 = r1;
		if (T.apple && (c->sym.type & SThr)) {
			emit(Ocopy, Kl, r2, TMP(RAX), R);
			r2 = newtmp("isel", Kl, fn);
			r3 = newtmp("isel", Kl, fn);
			emit(Ocall, 0, R, r3, CALL(17));
			emit(Ocopy, Kl, TMP(RDI), r2, R);
			emit(Oload, Kl, r3, r2, R);
		}
		cc = *c;
		cc.bits.i = 0;
		r3 = newcon(&cc, fn);
		emit(Oaddr, Kl, r2, r3, R);
		if (rtype(r0) == RMem) {
			m = &fn->mem[r0.val];
			m->offset.type = CUndef;
			m->base = r1;
			r1 = r0;
		}
	}
	else if (!(isstore(op) && r == &i->arg[1])
	&& !isload(op) && op != Ocall && rtype(r0) == RCon
	&& fn->con[r0.val].type == CAddr) {
		/* turn address operands into
		 * lea/mov instructions
		 */
		r1 = newtmp("isel", Kl, fn);
		emit(Oaddr, Kl, r1, r0, R);
	}
	else if (rtype(r0) == RMem) {
		/* eliminate memory operands of
		 * the form $foo(%rip, ...)
		 */
		m = &fn->mem[r0.val];
		if (req(m->base, R))
		if (m->offset.type == CAddr) {
			r0 = newtmp("isel", Kl, fn);
			emit(Oaddr, Kl, r0, newcon(&m->offset, fn), R);
			m->offset.type = CUndef;
			m->base = r0;
		}
	}
	else if (isxsel(op) && rtype(*r) == RCon) {
		r1 = newtmp("isel", i->cls, fn);
		emit(Ocopy, i->cls, r1, *r, R);
	}
	*r = r1;
}

static Blk *iselblk;
static Ins *iselins;

static int
foldscale(Ref r, Ref *newidx, int *scale, Fn *fn)
{
	Tmp *t;
	Ins *d;
	int m;

	if (rtype(r) != RTmp || r.val < Tmp0 || r.val >= (uint)fn->ntmp)
		return 0;
	t = &fn->tmp[r.val];
	d = t->def;
	if (!d || d->op != Omul || d->cls != Kl)
		return 0;
	/* tmp[].def pointers are only valid during isel for instructions
	 * in the current block that have not been selected yet: earlier
	 * blocks' instruction arrays have already been rewritten in place.
	 * Match leabuild()/selfoldload() and only fold definitions between
	 * iselblk->ins and the current instruction. */
	if (!iselblk || d < iselblk->ins || d >= iselins)
		return 0;
	for (m = 0; m < 2; m++) {
		Ref c = d->arg[m], x = d->arg[1-m];
		if (rtype(c) != RCon || c.val >= (uint)fn->ncon)
			continue;
		if (fn->con[c.val].type != CBits)
			continue;
		if (fn->con[c.val].bits.i != 2
		&& fn->con[c.val].bits.i != 4
		&& fn->con[c.val].bits.i != 8)
			continue;
		if (rtype(x) != RTmp || x.val < Tmp0 || x.val >= (uint)fn->ntmp)
			continue;
		if (fn->tmp[x.val].cls != Kl)
			continue;
		*newidx = x;
		*scale = (int)fn->con[c.val].bits.i;
		return 1;
	}
	return 0;
}

static void
seladdr(Ref *r, Num *tn, Fn *fn)
{
	Addr a;
	Ref r0, ni;
	int sc;

	r0 = *r;
	if (rtype(r0) == RTmp) {
		memset(&a, 0, sizeof a);
		if (!amatch(&a, tn, r0, fn))
			return;
		if (qbe_kernel_cmodel && a.offset.type == CAddr
		&& (a.offset.bits.i > 0x40000000LL
		 || a.offset.bits.i < -0x40000000LL))
			return;
		if (!req(a.base, R))
		if (a.offset.type == CAddr) {
			/* apple as does not support
			 * $foo(%r0, %r1, M); try to
			 * rewrite it or bail out if
			 * impossible
			 */
			if (!req(a.index, R) || rtype(a.base) != RTmp)
				return;
			else {
				a.index = a.base;
				a.scale = 1;
				a.base = R;
			}
		}
		if (a.scale == 1 && foldscale(a.index, &ni, &sc, fn)) {
			chuse(a.index, -1, fn);
			a.index = ni;
			a.scale = sc;
		} else if (a.scale == 1 && !req(a.index, R)
		&& foldscale(a.base, &ni, &sc, fn)) {
			chuse(a.base, -1, fn);
			a.base = a.index;
			a.index = ni;
			a.scale = sc;
		} else if (a.scale == 1 && req(a.index, R)
		&& foldscale(a.base, &ni, &sc, fn)) {
			chuse(a.base, -1, fn);
			a.base = R;
			a.index = ni;
			a.scale = sc;
		}
		chuse(r0, -1, fn);
		vgrow(&fn->mem, ++fn->nmem);
		fn->mem[fn->nmem-1] = a;
		chuse(a.base, +1, fn);
		chuse(a.index, +1, fn);
		*r = MEM(fn->nmem-1);
	}
}

static int
cmpswap(Ref arg[2], int op)
{
	switch (op) {
	case NCmpI+Cflt:
	case NCmpI+Cfle:
		return 1;
	case NCmpI+Cfgt:
	case NCmpI+Cfge:
		return 0;
	}
	return rtype(arg[0]) == RCon;
}

static void
selcmp(Ref arg[2], int k, int swap, Fn *fn)
{
	Ref r;
	Ins *icmp;

	if (swap) {
		r = arg[1];
		arg[1] = arg[0];
		arg[0] = r;
	}
	emit(Oxcmp, k, R, arg[1], arg[0]);
	icmp = curi;
	if (rtype(arg[0]) == RCon) {
		assert(k != Kw);
		icmp->arg[1] = newtmp("isel", k, fn);
		emit(Ocopy, k, icmp->arg[1], arg[0], R);
		fixarg(&curi->arg[0], k, curi, fn);
	}
	fixarg(&icmp->arg[0], k, icmp, fn);
	fixarg(&icmp->arg[1], k, icmp, fn);
}

static int
x86op_uses_input(int64_t sel)
{
	switch (sel) {
	case XU_BSR32: case XU_BSR64:
	case XU_BSF32: case XU_BSF64:
	case XU_TZCNT32: case XU_TZCNT64:
	case XU_POPCNT32: case XU_POPCNT64:
	case XV_WRFSBASE: case XV_WRGSBASE:
		return 1;
	}
	if (sel >= XV_LOADSEGFS && sel <= XV_SIMPLEMEM_LAST)
		return 1;
	if (sel >= XV_WRITECR_BASE && sel < XV_WRITECR_BASE + 16)
		return 1;
	if (sel >= XV_WRITEDB_BASE && sel < XV_WRITEDB_BASE + 8)
		return 1;
	if (sel >= XV_WRITESEG_BASE && sel <= XV_WRITESEG_LAST)
		return 1;
	return 0;
}

static void
selasm(Ins i, Num *tn, Fn *fn)
{
	Ins *i1, *iend;
	Ref orig0, newr, movtmp;
	Ref oldarg[2], newarg[2];
	int slotarg[2], replarg[2];
	int k;

	/* Inline asm operands may be fast-local address temporaries that
	 * still live in a stack slot.  Materialize them with Oaddr before
	 * the lowered instruction sequence, like fixarg() does for normal
	 * instructions. */
	iend = curi;
	for (k = 0; k < 2; k++) {
		oldarg[k] = i.arg[k];
		newarg[k] = R;
		slotarg[k] = -1;
		replarg[k] = 0;
		if (rtype(oldarg[k]) == RTmp &&
		    oldarg[k].val >= Tmp0 &&
		    oldarg[k].val < (uint)fn->ntmp &&
		    fn->tmp[oldarg[k].val].slot != -1) {
			slotarg[k] = fn->tmp[oldarg[k].val].slot;
			newarg[k] = newtmp("asmarg", Kl, fn);
		}
	}

	switch (i.op) {
	case Ocli:
	case Osti:
	case Ohalt:
		i.to = R;
		i.arg[0] = R;
		i.arg[1] = R;
		emiti(i);
		break;
	case Obug:
		i.to = R;
		emiti(i);
		break;
	case Ounop:
	case Ovop1: {
		int64_t sel = 0;
		Ref orig = i.arg[1];

		if (rtype(i.arg[0]) == RCon &&
		    fn->con[i.arg[0].val].type == CBits)
			sel = fn->con[i.arg[0].val].bits.i;
		if (x86op_uses_input(sel) && rtype(orig) == RCon) {
			Ref t = newtmp("asm", Kl, fn);
			i.arg[1] = t;
			emiti(i);
			emit(Ocopy, Kl, t, orig, R);
		} else {
			emiti(i);
		}
		break;
	}
	case Oalt0:
		emiti(i);
		break;
	case Orealign:
		emiti(i);
		break;
	case Ohweight32:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RDI), R);
		emit(Orawhweight32, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		emit(Ocopy, Kl, TMP(RDI), i.arg[0], R);
		break;
	case Ohweight64:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RDI), R);
		emit(Orawhweight64, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		emit(Ocopy, Kl, TMP(RDI), i.arg[0], R);
		break;
	case Orepstos0:
		emit(Ocopy, Kl, TMP(RCX), i.arg[1], R);
		emit(Ocopy, Kl, TMP(RDI), i.arg[0], R);
		break;
	case Orepstosw:
	case Orepstosl:
	case Orepstosq: {
		int rawop = i.op == Orepstosw ? Orawrepstosw :
		            i.op == Orepstosl ? Orawrepstosl : Orawrepstosq;
		emit(Ocopy, Kl, i.to, TMP(RDI), R);
		emit(Ousereg, Kl, R, TMP(RAX), R);
		emit(rawop, 0, R, R, R);
		emit(Ocopy, Kl, TMP(RAX), i.arg[0], R);
		break;
	}
	case Ogetrcx:
		emit(Ocopy, Kl, i.to, TMP(RCX), R);
		break;
	case Ousermovs1:
		emit(Ocopy, Kl, TMP(RSI), i.arg[0], R);
		break;
	case Ousermovs:
		emit(Ocopy, Kl, i.to, TMP(RCX), R);
		emit(Ousereg, Kl, R, TMP(RAX), R);
		emit(Orawusermovs, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		break;
	case Ouserstos:
		emit(Ocopy, Kl, i.to, TMP(RCX), R);
		emit(Ousereg, Kl, R, TMP(RAX), R);
		emit(Orawuserstos, 0, R, R, R);
		emit(Ocopy, Kl, TMP(RAX), i.arg[0], R);
		break;
	case Ogetrdi:
		emit(Ocopy, Kl, i.to, TMP(RDI), R);
		break;
	case Ogetrsi:
		emit(Ocopy, Kl, i.to, TMP(RSI), R);
		break;
	case Oloadseg:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Orawloadseg, 0, R, i.arg[1], R);
		emit(Ocopy, Kl, TMP(RAX), i.arg[0], R);
		break;
	case Olkgs:
		emit(Ocopy, Kl, i.to, TMP(RDI), R);
		emit(Orawlkgs, 0, R, R, R);
		emit(Ocopy, Kl, TMP(RDI), i.arg[0], R);
		break;
	case Ordpmc:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Orawrdpmc, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RDX), R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		emit(Ocopy, Kl, TMP(RCX), i.arg[0], R);
		break;
	case Ordmsrsafe:
		emit(Ocopy, Kl, i.to, TMP(RSI), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Orawsrdmsr, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RSI), R, R);
		emit(Odefreg, Kl, TMP(RDX), R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		emit(Ocopy, Kl, TMP(RCX), i.arg[0], R);
		break;
	case Ordmsrsafelo:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		break;
	case Ordmsrsafehi:
		emit(Ocopy, Kl, i.to, TMP(RDX), R);
		break;
	case Owrmsrsafe:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RDX), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Orawswrmsr, 0, R, R, R);
		emit(Ocopy, Kl, TMP(RDX), i.arg[0], R);
		break;
	case Owrmsrplain:
		emit(Ousereg, Kl, R, TMP(RDX), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Ousereg, Kl, R, TMP(RAX), R);
		emit(Orawwrmsrplain, 0, R, R, R);
		emit(Ocopy, Kl, TMP(RDX), i.arg[0], R);
		break;
	case Ordmsr: {
		Ref msr = i.arg[0];

		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Orawdmsr, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RDX), R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		emit(Ocopy, Kl, TMP(RCX), msr, R);
		break;
	}
	case Ordmsrhi:
		emit(Ocopy, Kl, i.to, TMP(RDX), R);
		break;
	case Owrmsrlo:
		emit(Ocopy, Kl, TMP(RAX), i.arg[1], R);
		emit(Ocopy, Kl, TMP(RCX), i.arg[0], R);
		break;
	case Owrmsrhi:
		emit(Ousereg, Kl, R, TMP(RDX), R);
		emit(Ousereg, Kl, R, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Orawwrmsr, 0, R, R, R);
		emit(Ocopy, Kl, TMP(RDX), i.arg[0], R);
		break;
	case Ocpuid:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Orawcpuid, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RDX), R, R);
		emit(Odefreg, Kl, TMP(RBX), R, R);
		emit(Ocopy, Kl, TMP(RCX), i.arg[1], R);
		emit(Ocopy, Kl, TMP(RAX), i.arg[0], R);
		break;
	case Ocpuidb:
		emit(Ocopy, Kl, i.to, TMP(RBX), R);
		break;
	case Ocpuidc:
		emit(Ocopy, Kl, i.to, TMP(RCX), R);
		break;
	case Ocpuidd:
		emit(Ocopy, Kl, i.to, TMP(RDX), R);
		break;
	case Ordtsc:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Orawrdtsc, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RDX), R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		break;
	case Ordtscordered:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Orawrdtscordered, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RDX), R, R);
		emit(Odefreg, Kl, TMP(RCX), R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		break;
	case Oxgetbv:
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		emit(Ousereg, Kl, R, TMP(RCX), R);
		emit(Orawxgetbv, 0, R, R, R);
		emit(Odefreg, Kl, TMP(RDX), R, R);
		emit(Odefreg, Kl, TMP(RAX), R, R);
		emit(Ocopy, Kl, TMP(RCX), i.arg[0], R);
		break;
	case Obsrinitw:
	case Obsrinitl:
	case Obsfinitw:
	case Obsfinitl: {
		Ref src = i.arg[0], init = i.arg[1];
		int rawop = i.op == Obsrinitw ? Orawbsriw :
		            i.op == Obsrinitl ? Orawbsril :
		            i.op == Obsfinitw ? Orawbsfiw : Orawbsfil;

		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		if (rtype(src) == RCon) {
			Ref t = newtmp("bsr", Kl, fn);
			emit(rawop, 0, R, t, R);
			emit(Ocopy, Kl, t, src, R);
		} else {
			emit(rawop, 0, R, src, R);
		}
		emit(Ocopy, Kl, TMP(RAX), init, R);
		break;
	}
	case Oportinb:
	case Oportinw:
	case Oportinl: {
		Ref port = i.arg[0];
		int imm = -1;

		if (rtype(port) == RCon && fn->con[port.val].type == CBits) {
			int64_t v = fn->con[port.val].bits.i;
			if (v >= 0 && v <= 255)
				imm = (int)v;
		}
		emit(Ocopy, Kl, i.to, TMP(RAX), R);
		if (imm >= 0) {
			emit(i.op, Kl, TMP(RAX), port, R);
		} else {
			emit(Ousereg, Kl, R, TMP(RDX), R);
			emit(i.op, Kl, TMP(RAX), getcon(256, fn), R);
			emit(Ocopy, Kl, TMP(RDX), port, R);
		}
		break;
	}
	case Oportoutb:
	case Oportoutw:
	case Oportoutl: {
		Ref val = i.arg[0], port = i.arg[1];
		int imm = -1;

		if (rtype(port) == RCon && fn->con[port.val].type == CBits) {
			int64_t v = fn->con[port.val].bits.i;
			if (v >= 0 && v <= 255)
				imm = (int)v;
		}
		if (imm >= 0) {
			emit(Ousereg, Kl, R, TMP(RAX), R);
			emit(i.op, 0, R, TMP(RAX), port);
			emit(Ocopy, Kl, TMP(RAX), val, R);
		} else {
			emit(Ousereg, Kl, R, TMP(RDX), R);
			emit(Ousereg, Kl, R, TMP(RAX), R);
			emit(i.op, 0, R, TMP(RAX), TMP(RDX));
			emit(Ocopy, Kl, TMP(RDX), port, R);
			emit(Ocopy, Kl, TMP(RAX), val, R);
		}
		break;
	}
	case Oretaddr:
	case Oframeaddr:
	case Ogetrsp:
	case Oflagsread:
		i.arg[0] = R;
		i.arg[1] = R;
		emiti(i);
		break;
	case Ogetuser1: case Ogetuser2: case Ogetuser4: case Ogetuser8:
	case Ogetusern1: case Ogetusern2: case Ogetusern4: case Ogetusern8: {
		Ref ptr = i.arg[0], err = i.to;
		Ins *i1;
		if (!req(err, R))
			emit(Ocopy, Kl, err, TMP(RAX), R);
		i.to = TMP(RDX);
		i.arg[0] = R;
		i.arg[1] = R;
		emiti(i);
		emit(Ocopy, Kl, TMP(RAX), ptr, R);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		break;
	}
	case Ogetuserval:
		if (!req(i.to, R))
			emit(Ocopy, Kl, i.to, TMP(RDX), R);
		break;
	case Oputuser1: case Oputuser2: case Oputuser4: case Oputuser8:
	case Oputusern1: case Oputusern2: case Oputusern4: case Oputusern8: {
		Ref ptr = i.arg[0], val = i.arg[1], res = i.to;
		Ins *i1;
		if (!req(res, R))
			emit(Ocopy, Kl, res, TMP(RCX), R);
		emit(Ocopy, Kl, R, TMP(RAX), R);
		/* __put_user_* clobbers %rbx.  Pair a use marker after the
		 * call with a fixed-register definition before it so that
		 * the allocator keeps %rbx live across the call and saves it
		 * once per function instead of around every call. */
		emit(Ocopy, Kl, R, TMP(RBX), R);
		i.to = R;
		i.arg[0] = R;
		i.arg[1] = R;
		emiti(i);
		emit(Odefreg, Kl, TMP(RBX), R, R);
		emit(Ocopy, Kl, TMP(RAX), val, R);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		emit(Ocopy, Kl, TMP(RCX), ptr, R);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		break;
	}
	case Osetrax:
		emit(Ocopy, Kl, TMP(RAX), i.arg[0], R);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		break;
	case Oaltdiv:
		/* Set rax/rdx=0 and rcx=1; div 0/1 leaves those values
		 * unchanged.  Use-only copies after the op keep the fixed
		 * registers live across it without emitting extra code. */
		i.to = R;
		i.arg[0] = R;
		i.arg[1] = R;
		emit(Ocopy, Kw, R, TMP(RCX), R);
		emit(Ocopy, Kw, R, TMP(RDX), R);
		emit(Ocopy, Kw, R, TMP(RAX), R);
		emiti(i);
		emit(Ocopy, Kl, TMP(RCX), getcon(1, fn), R);
		emit(Ocopy, Kl, TMP(RDX), CON_Z, R);
		emit(Ocopy, Kl, TMP(RAX), CON_Z, R);
		break;
	case Ocmpxchgb:
	case Ocmpxchgw:
	case Ocmpxchgl:
	case Ocmpxchgq:
		orig0 = i.arg[0];
		newr = orig0;
		movtmp = R;
		if (rtype(newr) == RCon) {
			movtmp = newtmp("asm", Kl, fn);
			newr = movtmp;
		}
		seladdr(&i.arg[1], tn, fn);
		if (!req(i.to, R))
			emit(Ocopy, Kl, i.to, TMP(RAX), R);
		i.to = R;
		i.arg[0] = newr;
		emiti(i);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		fixarg(&i1->arg[1], Kl, i1, fn);
		if (!req(movtmp, R))
			emit(Ocopy, Kl, movtmp, orig0, R);
		break;
	case Oxaddb: case Oxaddw: case Oxaddl: case Oxaddq:
	case Oxchgb: case Oxchgw: case Oxchgl: case Oxchgq: {
		Ref orig0 = i.arg[0];
		Ref tval = newtmp("asm", Kl, fn);
		seladdr(&i.arg[1], tn, fn);
		i.arg[0] = tval;
		emiti(i);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		fixarg(&i1->arg[1], Kl, i1, fn);
		emit(Ocopy, Kl, tval, orig0, R);
		break;
	}
	case Ozeroload:
		seladdr(&i.arg[0], tn, fn);
		emiti(i);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		break;
	case Obtsq: case Obtrq: case Obtcq: case Obtq:
	case Obtsmq: case Obtrmq: case Obtcmq: {
		Ref orig0 = i.arg[0], btmp = R;
		int isres = (i.op == Obtsq || i.op == Obtrq ||
		             i.op == Obtcq || i.op == Obtq);
		if (rtype(orig0) == RCon) {
			Con *c = &fn->con[orig0.val];
			if (c->type != CBits ||
			    c->bits.i < 0 || c->bits.i > 63) {
				btmp = newtmp("asm", Kl, fn);
				i.arg[0] = btmp;
			}
		}
		seladdr(&i.arg[1], tn, fn);
		if (!isres)
			i.to = R;
		emiti(i);
		i1 = curi;
		fixarg(&i1->arg[0], Kl, i1, fn);
		fixarg(&i1->arg[1], Kl, i1, fn);
		if (!req(btmp, R))
			emit(Ocopy, Kl, btmp, orig0, R);
		break;
	}
	default:
		/* memory arithmetic RMW: addmb..xormq */
		seladdr(&i.arg[1], tn, fn);
		i.to = R;
		emiti(i);
		i1 = curi;
		fixarg(&i1->arg[0],
		       (i.op == Oaddmq || i.op == Osubmq || i.op == Oandmq ||
		        i.op == Oormq || i.op == Oxormq) ? Kl : Kw,
		       i1, fn);
		fixarg(&i1->arg[1], Kl, i1, fn);
		break;
	}
	for (k = 0; k < 2; k++) {
		Ins *p;
		if (slotarg[k] == -1)
			continue;
		for (p = curi; p < iend; p++) {
			int a;
			for (a = 0; a < 2; a++)
				if (req(p->arg[a], oldarg[k])) {
					p->arg[a] = newarg[k];
					replarg[k] = 1;
				}
		}
	}
	for (k = 0; k < 2; k++)
		if (replarg[k])
			emit(Oaddr, Kl, newarg[k], SLOT(slotarg[k]), R);
}

static Ins *flagi(Ins *, Ins *);

/* Fold a single-use non-volatile load defined earlier in the same block
 * directly into an ALU operand as an x86 memory operand. */
static int
selfoldload(Ins *ip, Num *tn, Fn *fn)
{
	Ins *l, *j;
	int m, cmpk, cc, iscmpi, argk;

	iscmpi = iscmp(ip->op, &cmpk, &cc);
	if (iscmpi) {
		if (cmpk != Kw && cmpk != Kl)
			return 0;
		argk = cmpk;
	} else {
		if (ip->cls != Kw && ip->cls != Kl)
			return 0;
		switch (ip->op) {
		case Oadd:
		case Osub:
		case Oand:
		case Oor:
		case Oxor:
		case Omul:
		case Oxtest:
			break;
		default:
			return 0;
		}
		argk = ip->cls;
	}
	for (m = 0; m < 2; m++) {
		Ref a = ip->arg[m];
		Tmp *t;

		if (ip->op == Oxtest && m == 0)
			continue;
		if (rtype(a) != RTmp || a.val < Tmp0
		|| a.val >= (uint)fn->ntmp)
			continue;
		t = &fn->tmp[a.val];
		if (t->nuse != 1 || !t->def)
			continue;
		l = t->def;
		if (l->vol)
			continue;
		if (l->cls != argk)
			continue;
		if (l->op != Oload)
		if (!((l->op == Oloadsw || l->op == Oloaduw)
		   && l->cls == Kw && argk == Kw))
			continue;
		if (rtype(l->arg[0]) != RTmp)
			continue;
		if (!iselblk || l < iselblk->ins || l >= iselins)
			continue;
		if (m == 0 && !iscmpi) {
			Ref r;
			if (!optab[ip->op].commutes)
				continue;
			r = ip->arg[0];
			ip->arg[0] = ip->arg[1];
			ip->arg[1] = r;
		}
		for (j = l + 1; j < iselins; j++) {
			if (isstore(j->op) || j->op == Ocall || j->vol
			|| j->op == Obarrier
			|| (pinned(j) && !isload(j->op)))
				break;
		}
		if (j != iselins)
			continue;
		seladdr(&l->arg[0], tn, fn);
		if (rtype(l->arg[0]) != RMem)
			continue;
		if (iscmpi)
			ip->arg[m] = l->arg[0];
		else
			ip->arg[1] = l->arg[0];
		*l = (Ins){.op = Onop};
		return 1;
	}
	return 0;
}

/* Try folding a single-use load operand into a compare instruction whose
 * operands are cr[0..1] and which sits at bound in the current block. */
static void
foldcmpload(Ref cr[2], int op, int cls, Blk *b, Ins *bound, Num *tn, Fn *fn)
{
	Ins ci, *si;
	Blk *sb;

	si = iselins;
	sb = iselblk;
	iselblk = b;
	iselins = bound;
	ci = (Ins){.op = op, .cls = cls, .arg = {cr[0], cr[1]}};
	if (selfoldload(&ci, tn, fn)) {
		cr[0] = ci.arg[0];
		cr[1] = ci.arg[1];
	}
	iselins = si;
	iselblk = sb;
}

/* Return true when the flags produced by *i are consumed by this block's
 * conditional jump (seljmp fused a branch to the flag-setting op). */
static int
iselflags(void)
{
	Blk *b;
	Ins *i;

	b = iselblk;
	i = iselins;
	if (!b || !i)
		return 0;
	if (b->jmp.type < Jjf || b->jmp.type > Jjf1)
		return 0;
	return flagi(b->ins, &b->ins[b->nins]) == i;
}

static int
leaconst(Fn *fn, Ref r, int64_t *v)
{
	Con *c;

	if (rtype(r) != RCon)
		return 0;
	c = &fn->con[r.val];
	if (c->type != CBits)
		return 0;
	if (c->bits.i < INT32_MIN || c->bits.i > INT32_MAX)
		return 0;
	*v = c->bits.i;
	return 1;
}

typedef struct LeaBuild LeaBuild;
struct LeaBuild {
	Ref base, index;
	int scale;
	int64_t off;
	Ins *cons[8];
	int ncons;
};

static int
leabuild(Fn *fn, Ref r, int cls, LeaBuild *lb, int depth)
{
	Ins *d;
	int64_t c, cv;
	int factor, m;
	LeaBuild old;
	Ref x;

	if (rtype(r) == RCon) {
		if (!leaconst(fn, r, &c))
			return 0;
		lb->off += c;
		if (lb->off < INT32_MIN || lb->off > INT32_MAX)
			return 0;
		return 1;
	}
	if (rtype(r) != RTmp)
		return 0;
	if (r.val < Tmp0 || r.val >= (uint)fn->ntmp)
		return 0;
	if (fn->tmp[r.val].slot != -1)
		return 0;
	if (depth < 4 && iselblk && iselins) {
		d = fn->tmp[r.val].def;
		if (d && d >= iselblk->ins && d < iselins
		&& d->cls == cls && !d->vol
		&& fn->tmp[r.val].nuse == 1) {
			if (d->op == Oadd) {
				old = *lb;
				if (leabuild(fn, d->arg[0], cls, lb, depth+1)
				&& leabuild(fn, d->arg[1], cls, lb, depth+1)) {
					if (lb->ncons < 8) {
						lb->cons[lb->ncons++] = d;
						return 1;
					}
				}
				*lb = old;
			} else if (d->op == Oshl || d->op == Omul) {
				if (d->op == Oshl) {
					if (!leaconst(fn, d->arg[1], &c)
					|| c < 1 || c > 3)
						goto leaf;
					x = d->arg[0];
					factor = 1 << c;
				} else {
					factor = 0;
					for (m = 0; m < 2; m++)
						if (leaconst(fn, d->arg[m], &cv)
						&& (cv == 2 || cv == 4 || cv == 8)) {
							factor = (int)cv;
							x = d->arg[1-m];
							break;
						}
					if (!factor)
						goto leaf;
				}
				if (rtype(x) != RTmp || x.val < Tmp0
				|| x.val >= (uint)fn->ntmp
				|| fn->tmp[x.val].slot != -1)
					goto leaf;
				if (req(lb->index, R)) {
					lb->index = x;
					lb->scale = factor;
					if (lb->ncons < 8) {
						lb->cons[lb->ncons++] = d;
						return 1;
					}
					lb->index = R;
					lb->scale = 1;
				}
			}
		}
	}
leaf:
	if (req(lb->base, R)) {
		lb->base = r;
	} else if (req(lb->index, R)) {
		lb->index = r;
		lb->scale = 1;
	} else {
		return 0;
	}
	return 1;
}

/* Try to select a 3-address amd64 LEA for i (Oadd, Osub, constant Oshl).
 * Returns 1 if the instruction was emitted. */
static int
sellea(Ins i, Fn *fn)
{
	Addr a;
	Ref base, index, r0, r1;
	int64_t c0, c1, off;
	int scale, haveoff;

	if (i.cls != Kw && i.cls != Kl)
		return 0;
	if (rtype(i.to) != RTmp)
		return 0;
	if (iselflags())
		return 0;
	if (i.op == Oadd) {
		LeaBuild lb;
		int k;

		memset(&lb, 0, sizeof lb);
		lb.base = lb.index = R;
		lb.scale = 1;
		if (leabuild(fn, i.arg[0], i.cls, &lb, 0)
		&& leabuild(fn, i.arg[1], i.cls, &lb, 0)
		&& lb.ncons > 0
		&& !(req(lb.base, R) && req(lb.index, R))) {
			Addr a;
			for (k = 0; k < lb.ncons; k++)
				*lb.cons[k] = (Ins){.op = Onop};
			memset(&a, 0, sizeof a);
			a.offset.type = CBits;
			a.offset.bits.i = lb.off;
			a.base = lb.base;
			a.index = lb.index;
			a.scale = lb.scale;
			vgrow(&fn->mem, ++fn->nmem);
			fn->mem[fn->nmem-1] = a;
			emit(Oaddr, i.cls, i.to, MEM(fn->nmem-1), R);
			return 1;
		}
	}
	r0 = i.arg[0];
	r1 = i.arg[1];
	base = index = R;
	scale = 1;
	off = 0;
	haveoff = 0;
	switch (i.op) {
	case Oadd:
		if (leaconst(fn, r0, &c0)) {
			if (leaconst(fn, r1, &c1))
				return 0;
			base = r1;
			off = c0;
			haveoff = 1;
		} else if (leaconst(fn, r1, &c1)) {
			base = r0;
			off = c1;
			haveoff = 1;
		} else {
			if (rtype(r0) != RTmp || rtype(r1) != RTmp)
				return 0;
			/* 2-address add is already one instruction */
			if (req(i.to, r0) || req(i.to, r1))
				return 0;
			base = r0;
			index = r1;
		}
		if (haveoff && req(i.to, base))
			return 0;
		break;
	case Osub:
		if (!leaconst(fn, r1, &c1))
			return 0;
		if (rtype(r0) != RTmp)
			return 0;
		if (req(i.to, r0))
			return 0;
		base = r0;
		off = -c1;
		if (off < INT32_MIN || off > INT32_MAX)
			return 0;
		haveoff = 1;
		break;
	case Oshl:
		if (!leaconst(fn, r1, &c1))
			return 0;
		if (c1 < 1 || c1 > 3)
			return 0;
		if (rtype(r0) != RTmp)
			return 0;
		if (req(i.to, r0))
			return 0;
		index = r0;
		scale = 1 << c1;
		break;
	default:
		return 0;
	}
	/* slot handling mirrors amatch()/seladdr() */
	if (rtype(base) == RTmp && fn->tmp[base.val].slot != -1)
		base = SLOT(fn->tmp[base.val].slot);
	if (rtype(index) == RTmp && fn->tmp[index.val].slot != -1) {
		if (scale == 1 && rtype(base) == RTmp) {
			Ref t = base;
			base = index;
			index = t;
			if (rtype(base) == RTmp && fn->tmp[base.val].slot != -1)
				base = SLOT(fn->tmp[base.val].slot);
		} else
			return 0;
	}
	if (rtype(base) == RTmp && fn->tmp[base.val].slot != -1)
		return 0; /* unreachable */
	if (rtype(base) != RTmp && rtype(base) != RSlot && !req(base, R))
		return 0;
	if (!req(index, R) && rtype(index) != RTmp)
		return 0;
	if (!req(base, R) && !req(index, R)) {
		/* allowed: base + index*scale */
	}
	if (req(base, R) && req(index, R))
		return 0;
	if (rtype(base) == RSlot && !req(index, R))
		return 0;
	memset(&a, 0, sizeof a);
	a.offset.type = CUndef;
	if (haveoff) {
		memset(&a.offset, 0, sizeof a.offset);
		a.offset.type = CBits;
		a.offset.bits.i = off;
	}
	a.base = base;
	a.index = index;
	a.scale = scale;
	vgrow(&fn->mem, ++fn->nmem);
	fn->mem[fn->nmem-1] = a;
	emit(Oaddr, i.cls, i.to, MEM(fn->nmem-1), R);
	return 1;
}

static void
sel(Ins i, Num *tn, Fn *fn)
{
	Ref r0, r1, tmp[7];
	int x, j, k, kc, sh, swap;
	Ins *i0, *i1;

	/* Cproc-Linux patch: never drop a volatile access here,
	 * even with an unused result. */
	if (!i.vol && !iscprocasm(i.op) && rtype(i.to) == RTmp)
	if (!isreg(i.to) && !isreg(i.arg[0]) && !isreg(i.arg[1]))
	if (fn->tmp[i.to.val].nuse == 0) {
		chuse(i.arg[0], -1, fn);
		chuse(i.arg[1], -1, fn);
		return;
	}
	i0 = curi;
	k = i.cls;
	(void)selfoldload(&i, tn, fn);
	if (iscprocasm(i.op) || i.op == Oretaddr || i.op == Oframeaddr ||
	    i.op == Ogetrsp) {
		selasm(i, tn, fn);
		return;
	}
	/* Cproc-Linux patch: -no-sse lowering in abi0 must leave no
	 * float-classed instruction for isel. */
	if (amd64_nosse && KBASE(k) == 1)
		die("-no-sse: floating-point instruction '%s' reached isel",
			optab[i.op].name);
	switch (i.op) {
	case Odiv:
	case Orem:
	case Oudiv:
	case Ourem:
		if (KBASE(k) == 1)
			goto Emit;
		if (i.op == Odiv || i.op == Oudiv)
			r0 = TMP(RAX), r1 = TMP(RDX);
		else
			r0 = TMP(RDX), r1 = TMP(RAX);
		emit(Ocopy, k, i.to, r0, R);
		emit(Ocopy, k, R, r1, R);
		if (rtype(i.arg[1]) == RCon) {
			/* immediates not allowed for
			 * divisions in x86
			 */
			r0 = newtmp("isel", k, fn);
		} else
			r0 = i.arg[1];
		if (fn->tmp[r0.val].slot != -1)
			err("unlikely argument %%%s in %s",
				fn->tmp[r0.val].name, optab[i.op].name);
		if (i.op == Odiv || i.op == Orem) {
			emit(Oxidiv, k, R, r0, R);
			emit(Osign, k, TMP(RDX), TMP(RAX), R);
		} else {
			emit(Oxdiv, k, R, r0, R);
			emit(Ocopy, k, TMP(RDX), CON_Z, R);
		}
		emit(Ocopy, k, TMP(RAX), i.arg[0], R);
		fixarg(&curi->arg[0], k, curi, fn);
		if (rtype(i.arg[1]) == RCon)
			emit(Ocopy, k, r0, i.arg[1], R);
		break;
	case Osar:
	case Oshr:
	case Oshl:
		if (i.op == Oshl && sellea(i, fn))
			break;
		r0 = i.arg[1];
		if (rtype(r0) == RCon)
			goto Emit;
		if (fn->tmp[r0.val].slot != -1)
			err("unlikely argument %%%s in %s",
				fn->tmp[r0.val].name, optab[i.op].name);
		i.arg[1] = TMP(RCX);
		emit(Ocopy, Kw, R, TMP(RCX), R);
		emiti(i);
		i1 = curi;
		emit(Ocopy, Kw, TMP(RCX), r0, R);
		fixarg(&i1->arg[0], argcls(&i, 0), i1, fn);
		break;
	case Ouwtof:
		if (amd64_nosse)
			die("-no-sse: uwtof reached isel (abi0 must lower it to a zeh_* call)");
		r0 = newtmp("utof", Kl, fn);
		emit(Osltof, k, i.to, r0, R);
		emit(Oextuw, Kl, r0, i.arg[0], R);
		fixarg(&curi->arg[0], k, curi, fn);
		break;
	case Oultof:
		if (amd64_nosse)
			die("-no-sse: ultof reached isel (abi0 must lower it to a zeh_* call)");
		/* %mask =l and %arg.0, 1
		 * %isbig =l shr %arg.0, 63
		 * %divided =l shr %arg.0, %isbig
		 * %or =l or %mask, %divided
		 * %float =d sltof %or
		 * %cast =l cast %float
		 * %addend =l shl %isbig, 52
		 * %sum =l add %cast, %addend
		 * %result =d cast %sum
		 */
		r0 = newtmp("utof", k, fn);
		if (k == Ks)
			kc = Kw, sh = 23;
		else
			kc = Kl, sh = 52;
		for (j=0; j<4; j++)
			tmp[j] = newtmp("utof", Kl, fn);
		for (; j<7; j++)
			tmp[j] = newtmp("utof", kc, fn);
		emit(Ocast, k, i.to, tmp[6], R);
		emit(Oadd, kc, tmp[6], tmp[4], tmp[5]);
		emit(Oshl, kc, tmp[5], tmp[1], getcon(sh, fn));
		emit(Ocast, kc, tmp[4], r0, R);
		emit(Osltof, k, r0, tmp[3], R);
		emit(Oor, Kl, tmp[3], tmp[0], tmp[2]);
		emit(Oshr, Kl, tmp[2], i.arg[0], tmp[1]);
		sel(*curi++, 0, fn);
		emit(Oshr, Kl, tmp[1], i.arg[0], getcon(63, fn));
		fixarg(&curi->arg[0], Kl, curi, fn);
		emit(Oand, Kl, tmp[0], i.arg[0], getcon(1, fn));
		fixarg(&curi->arg[0], Kl, curi, fn);
		break;
	case Ostoui:
		if (amd64_nosse)
			die("-no-sse: stoui reached isel (abi0 must lower it to a zeh_* call)");
		i.op = Ostosi;
		kc = Ks;
		tmp[4] = getcon(0xdf000000, fn);
		goto Oftoui;
	case Odtoui:
		if (amd64_nosse)
			die("-no-sse: dtoui reached isel (abi0 must lower it to a zeh_* call)");
		i.op = Odtosi;
		kc = Kd;
		tmp[4] = getcon(0xc3e0000000000000, fn);
	Oftoui:
		if (k == Kw) {
			r0 = newtmp("ftou", Kl, fn);
			emit(Ocopy, Kw, i.to, r0, R);
			i.cls = Kl;
			i.to = r0;
			goto Emit;
		}
		/* %try0 =l {s,d}tosi %fp
		 * %mask =l sar %try0, 63
		 *
		 *    mask is all ones if the first
		 *    try was oob, all zeroes o.w.
		 *
		 * %fps ={s,d} sub %fp, (1<<63)
		 * %try1 =l {s,d}tosi %fps
		 *
		 * %tmp =l and %mask, %try1
		 * %res =l or %tmp, %try0
		 */
		r0 = newtmp("ftou", kc, fn);
		for (j=0; j<4; j++)
			tmp[j] = newtmp("ftou", Kl, fn);
		emit(Oor, Kl, i.to, tmp[0], tmp[3]);
		emit(Oand, Kl, tmp[3], tmp[2], tmp[1]);
		emit(i.op, Kl, tmp[2], r0, R);
		emit(Oadd, kc, r0, tmp[4], i.arg[0]);
		i1 = curi; /* fixarg() can change curi */
		fixarg(&i1->arg[0], kc, i1, fn);
		fixarg(&i1->arg[1], kc, i1, fn);
		emit(Osar, Kl, tmp[1], tmp[0], getcon(63, fn));
		emit(i.op, Kl, tmp[0], i.arg[0], R);
		fixarg(&curi->arg[0], Kl, curi, fn);
		break;
	case Onop:
	case Obarrier:
		break;
	case Ostored:
	case Ostores:
	case Ostorel:
	case Ostorew:
	case Ostoreh:
	case Ostoreb:
		if (rtype(i.arg[0]) == RCon) {
			if (i.op == Ostored)
				i.op = Ostorel;
			if (i.op == Ostores)
				i.op = Ostorew;
		}
		seladdr(&i.arg[1], tn, fn);
		goto Emit;
	case_Oload:
		seladdr(&i.arg[0], tn, fn);
		goto Emit;
	case Odbgloc:
	case Ocall:
	case Osalloc:
	case Ocopy:
	case Oadd:
	case Osub:
		if (sellea(i, fn))
			break;
		goto Emit;
	case Oneg:
	case Omul:
	case Oand:
	case Oor:
	case Orol:
	case Oror:
	case Oxor:
	case Oxtest:
	case Ostosi:
	case Odtosi:
	case Oswtof:
	case Osltof:
	case Oexts:
	case Otruncd:
	case Ocast:
	case Ouwcopy:
	case Onospecmask:
	case_Oxsel:
	case_Oext:
Emit:
		emiti(i);
		i1 = curi; /* fixarg() can change curi */
		fixarg(&i1->arg[0], argcls(&i, 0), i1, fn);
		fixarg(&i1->arg[1], argcls(&i, 1), i1, fn);
		break;
	case Oalloc4:
	case Oalloc8:
	case Oalloc16:
		salloc(i.to, i.arg[0], fn);
		break;
	default:
		if (isext(i.op))
			goto case_Oext;
		if (isxsel(i.op))
			goto case_Oxsel;
		if (isload(i.op))
			goto case_Oload;
		if (iscmp(i.op, &kc, &x)) {
			switch (x) {
			case NCmpI+Cfeq:
				/* zf is set when operands are
				 * unordered, so we may have to
				 * check pf
				 */
				r0 = newtmp("isel", Kw, fn);
				r1 = newtmp("isel", Kw, fn);
				emit(Oand, Kw, i.to, r0, r1);
				emit(Oflagfo, k, r1, R, R);
				i.to = r0;
				break;
			case NCmpI+Cfne:
				r0 = newtmp("isel", Kw, fn);
				r1 = newtmp("isel", Kw, fn);
				emit(Oor, Kw, i.to, r0, r1);
				emit(Oflagfuo, k, r1, R, R);
				i.to = r0;
				break;
			}
			swap = cmpswap(i.arg, x);
			if (swap)
				x = cmpop(x);
			emit(Oflag+x, k, i.to, R, R);
			selcmp(i.arg, kc, swap, fn);
			break;
		}
		die("unknown instruction %s", optab[i.op].name);
	}

	while (i0>curi && --i0) {
		assert(rslot(i0->arg[0], fn) == -1);
		assert(rslot(i0->arg[1], fn) == -1);
	}
}

static Ins *
flagi(Ins *i0, Ins *i)
{
	while (i>i0) {
		i--;
		if (amd64_op[i->op].zflag)
			return i;
		if (amd64_op[i->op].lflag)
			continue;
		return 0;
	}
	return 0;
}

/* x86 shifts leave flags unchanged when the masked count is zero, so
 * shift ZF may only be consumed when the count is a nonzero immediate. */
static int
shiftsetszf(Ins *i, Fn *fn)
{
	int shbits;

	if (i->op != Osar && i->op != Oshr && i->op != Oshl)
		return 1;
	shbits = i->cls == Kl ? 63 : 31;
	return rtype(i->arg[1]) == RCon
		&& i->arg[1].val < (uint)fn->ncon
		&& fn->con[i->arg[1].val].type == CBits
		&& (fn->con[i->arg[1].val].bits.i & shbits) != 0;
}

static Ins*
selsel(Fn *fn, Blk *b, Ins *i, Num *tn)
{
	Ref r, cr[2];
	int c, k, swap, gencmp, gencpy;
	Ins *isel0, *isel1, *fi;
	Tmp *t;

	assert(i->op == Osel1);
	for (isel0=i; b->ins<isel0; isel0--) {
		if (isel0->op == Osel0)
			break;
		assert(isel0->op == Osel1);
	}
	assert(isel0->op == Osel0);
	r = isel0->arg[0];
	assert(rtype(r) == RTmp);
	t = &fn->tmp[r.val];
	fi = flagi(b->ins, isel0);
	cr[0] = cr[1] = R;
	gencmp = gencpy = swap = 0;
	k = Kw;
	c = Cine;
	if (!fi || !req(fi->to, r)
	|| ((fi->op == Osar || fi->op == Oshr || fi->op == Oshl)
	    && !shiftsetszf(fi, fn))) {
		gencmp = 1;
		cr[0] = r;
		cr[1] = CON_Z;
	}
	else if (iscmp(fi->op, &k, &c)) {
		if (c == NCmpI+Cfeq
		|| c == NCmpI+Cfne) {
			/* these are selected as 'and'
			 * or 'or', so we check their
			 * result with Cine
			 */
			c = Cine;
			goto Other;
		}
		swap = cmpswap(fi->arg, c);
		if (swap)
			c = cmpop(c);
		if (t->nuse == 1) {
			gencmp = 1;
			cr[0] = fi->arg[0];
			cr[1] = fi->arg[1];
			foldcmpload(cr, fi->op, fi->cls, b, fi, tn, fn);
			*fi = (Ins){.op = Onop};
		}
	}
	else if (fi->op == Oand && t->nuse == 1
	     && (rtype(fi->arg[0]) == RTmp ||
	         rtype(fi->arg[1]) == RTmp)) {
		fi->op = Oxtest;
		fi->to = R;
		if (rtype(fi->arg[1]) == RCon) {
			r = fi->arg[1];
			fi->arg[1] = fi->arg[0];
			fi->arg[0] = r;
		}
	}
	else {
	Other:
		/* since flags are not tracked in liveness,
		 * the result of the flag-setting instruction
		 * has to be marked as live
		 */
		if (t->nuse == 1)
			gencpy = 1;
	}
	/* generate conditional moves */
	for (isel1=i; isel0<isel1; --isel1) {
		isel1->op = Oxsel+c;
		sel(*isel1, tn, fn);
	}
	assert(!gencmp || !gencpy);
	if (gencmp)
		selcmp(cr, k, swap, fn);
	if (gencpy)
		emit(Ocopy, Kw, R, r, R);
	*isel0 = (Ins){.op = Onop};
	return isel0;
}

static void
seljmp(Blk *b, Num *tn, Fn *fn)
{
	Ref r;
	int c, k, swap;
	Ins *fi;
	Tmp *t;

	if (b->jmp.type == Jret0
	|| b->jmp.type == Jjmp
	|| b->jmp.type == Jhlt)
		return;
	assert(b->jmp.type == Jjnz);
	r = b->jmp.arg;
	t = &fn->tmp[r.val];
	b->jmp.arg = R;
	assert(rtype(r) == RTmp);
	if (b->s1 == b->s2) {
		chuse(r, -1, fn);
		b->jmp.type = Jjmp;
		b->s2 = 0;
		return;
	}
	/* If the condition is defined by a comparison in this block, select a
	 * fresh flag-setting compare for the branch.  This does not depend on
	 * the compare being the last flag-setting instruction in the block, and
	 * lets the value-producing compare be dropped when this was its only
	 * use. */
	{
		Ins *def = t->def;
		if (def && def >= b->ins && def < &b->ins[b->nins]
		&& iscmp(def->op, &k, &c)
		&& c != NCmpI+Cfeq && c != NCmpI+Cfne) {
			/* (x & mask) tested against zero: emit test mask, x
			 * instead of materializing the AND then comparing. */
			if (t->nuse == 1
			&& rtype(def->arg[0]) == RTmp
			&& rtype(def->arg[1]) == RCon
			&& def->arg[1].val < (uint)fn->ncon
			&& fn->con[def->arg[1].val].type == CBits
			&& fn->con[def->arg[1].val].bits.i == 0) {
				Tmp *at = &fn->tmp[def->arg[0].val];
				Ins *ad = at->def;
				int immok = 1;
				if (ad && ad->op == Oand) {
					for (int ai = 0; ai < 2; ai++) {
						Ref ar = ad->arg[ai];
						if (rtype(ar) == RCon) {
							Con *ac = &fn->con[ar.val];
							if (ac->type != CBits ||
							    (k == Kl && ac->bits.i != (int64_t)(int32_t)ac->bits.i))
								immok = 0;
						}
					}
				}
				if (immok && ad && ad >= b->ins && ad < def
				&& ad->op == Oand && at->nuse == 1
				&& (rtype(ad->arg[0]) == RTmp ||
				    rtype(ad->arg[1]) == RTmp)) {
					Ins tx;
					tx = (Ins){.op = Oxtest, .cls = k, .to = R};
					tx.arg[0] = ad->arg[0];
					tx.arg[1] = ad->arg[1];
					if (rtype(tx.arg[1]) == RCon) {
						Ref rr = tx.arg[1];
						tx.arg[1] = tx.arg[0];
						tx.arg[0] = rr;
					}
					*def = (Ins){.op = Onop};
					*ad = (Ins){.op = Onop};
					{
						Blk *sb = iselblk;
						Ins *si = iselins;

						iselblk = b;
						iselins = def;
						selfoldload(&tx, tn, fn);
						iselblk = sb;
						iselins = si;
					}
					emiti(tx);
					b->jmp.type = Jjf + c;
					return;
				}
			}
			/* compare of a flag-setting result against zero:
			 * the branch can consume ZF directly from the defining
			 * arithmetic instruction, avoiding a test/cmp. */
			if (t->nuse == 1) {
				Ref xarg = R, zarg = R;
				int cc = c, nc = -1;
				if (rtype(def->arg[0]) == RTmp
				&& rtype(def->arg[1]) == RCon
				&& def->arg[1].val < (uint)fn->ncon
				&& fn->con[def->arg[1].val].type == CBits
				&& fn->con[def->arg[1].val].bits.i == 0) {
					xarg = def->arg[0];
					zarg = def->arg[1];
					cc = c;
				} else if (rtype(def->arg[1]) == RTmp
				&& rtype(def->arg[0]) == RCon
				&& def->arg[0].val < (uint)fn->ncon
				&& fn->con[def->arg[0].val].type == CBits
				&& fn->con[def->arg[0].val].bits.i == 0) {
					zarg = def->arg[0];
					xarg = def->arg[1];
					cc = cmpop(c);
				}
				if (!req(xarg, R) && !req(zarg, R)) {
					if (cc == Cieq || cc == Ciule)
						nc = Cieq;
					else if (cc == Cine || cc == Ciugt)
						nc = Cine;
				}
				if (nc >= 0) {
					Tmp *xt = &fn->tmp[xarg.val];
					Ins *xd = xt->def;
					int ok = xd && xd >= b->ins && xd < def
						&& req(xd->to, xarg)
						&& (xd->op == Oadd || xd->op == Osub
						    || xd->op == Oneg || xd->op == Oand
						    || xd->op == Oor || xd->op == Oxor
						    || xd->op == Osar || xd->op == Oshr
						    || xd->op == Oshl);
					if (ok && !shiftsetszf(xd, fn))
						ok = 0;
					if (ok) {
						for (Ins *j = xd + 1;
						     j < &b->ins[b->nins]; j++) {
							if (j == def)
								continue;
							if (amd64_op[j->op].zflag
							|| !amd64_op[j->op].lflag) {
								ok = 0;
								break;
							}
						}
					}
					if (ok) {
						/* Flags are not tracked in liveness: keep
						 * the flag-setting result live. */
						if (xt->nuse == 1)
							emit(Ocopy, k, R, xarg, R);
						*def = (Ins){.op = Onop};
						b->jmp.type = Jjf + nc;
						return;
					}
				}
			}
			swap = cmpswap(def->arg, c);
			if (swap)
				c = cmpop(c);
			{
				Ref cr[2];
				cr[0] = def->arg[0];
				cr[1] = def->arg[1];
				foldcmpload(cr, def->op, def->cls, b, def, tn, fn);
				selcmp(cr, k, swap, fn);
			}
			if (t->nuse == 1)
				*def = (Ins){.op = Onop};
			else
				chuse(r, -1, fn);
			b->jmp.type = Jjf + c;
			return;
		}
	}
	fi = flagi(b->ins, &b->ins[b->nins]);
	if (!fi || !req(fi->to, r)) {
		selcmp((Ref[2]){r, CON_Z}, Kw, 0, fn);
		b->jmp.type = Jjf + Cine;
	}
	else if (iscmp(fi->op, &k, &c)
	     && c != NCmpI+Cfeq /* see sel(), selsel() */
	     && c != NCmpI+Cfne) {
		swap = cmpswap(fi->arg, c);
		if (swap)
			c = cmpop(c);
		if (t->nuse == 1) {
			Ref cr[2];
			cr[0] = fi->arg[0];
			cr[1] = fi->arg[1];
			foldcmpload(cr, fi->op, fi->cls, b, fi, tn, fn);
			selcmp(cr, k, swap, fn);
			*fi = (Ins){.op = Onop};
		}
		b->jmp.type = Jjf + c;
	}
	else if (fi->op == Oand && t->nuse == 1
	     && (rtype(fi->arg[0]) == RTmp ||
	         rtype(fi->arg[1]) == RTmp)
	     && !((rtype(fi->arg[0]) == RCon
	           && (fn->con[fi->arg[0].val].type != CBits
	               || (fi->cls == Kl && fn->con[fi->arg[0].val].bits.i !=
	                   (int64_t)(int32_t)fn->con[fi->arg[0].val].bits.i)))
	          || (rtype(fi->arg[1]) == RCon
	              && (fn->con[fi->arg[1].val].type != CBits
	                  || (fi->cls == Kl && fn->con[fi->arg[1].val].bits.i !=
	                      (int64_t)(int32_t)fn->con[fi->arg[1].val].bits.i))))) {
		fi->op = Oxtest;
		fi->to = R;
		b->jmp.type = Jjf + Cine;
		if (rtype(fi->arg[1]) == RCon) {
			r = fi->arg[1];
			fi->arg[1] = fi->arg[0];
			fi->arg[0] = r;
		}
	}
	else {
		/* A variable (or zero) count shift does not define ZF. */
		if (!shiftsetszf(fi, fn)) {
			selcmp((Ref[2]){r, CON_Z}, Kw, 0, fn);
			b->jmp.type = Jjf + Cine;
			return;
		}
		/* since flags are not tracked in liveness,
		 * the result of the flag-setting instruction
		 * has to be marked as live
		 */
		if (t->nuse == 1)
			emit(Ocopy, Kw, R, r, R);
		b->jmp.type = Jjf + Cine;
	}
}

enum {
	Pob,
	Pbis,
	Pois,
	Pobis,
	Pbi1,
	Pobi1,
};

/* mgen generated code
 *
 * (with-vars (o b i s)
 *   (patterns
 *     (ob   (add (con o) (tmp b)))
 *     (bis  (add (tmp b) (mul (tmp i) (con s 1 2 4 8))))
 *     (ois  (add (con o) (mul (tmp i) (con s 1 2 4 8))))
 *     (obis (add (con o) (tmp b) (mul (tmp i) (con s 1 2 4 8))))
 *     (bi1  (add (tmp b) (tmp i)))
 *     (obi1 (add (con o) (tmp b) (tmp i)))
 * ))
 */

static int
opn(int op, int l, int r)
{
	static uchar Oaddtbl[91] = {
		2,
		2,2,
		4,4,5,
		6,6,8,8,
		4,4,9,10,9,
		7,7,5,8,9,5,
		4,4,12,10,12,12,12,
		4,4,9,10,9,9,12,9,
		11,11,5,8,9,5,12,9,5,
		7,7,5,8,9,5,12,9,5,5,
		11,11,5,8,9,5,12,9,5,5,5,
		4,4,9,10,9,9,12,9,9,9,9,9,
		7,7,5,8,9,5,12,9,5,5,5,9,5,
	};
	int t;

	if (l < r)
		t = l, l = r, r = t;
	switch (op) {
	case Omul:
		if (2 <= l)
		if (r == 0) {
			return 3;
		}
		return 2;
	case Oadd:
		return Oaddtbl[(l + l*l)/2 + r];
	default:
		return 2;
	}
}

static int
refn(Ref r, Num *tn, Con *con)
{
	int64_t n;

	switch (rtype(r)) {
	case RTmp:
		if (!tn[r.val].n)
			tn[r.val].n = 2;
		return tn[r.val].n;
	case RCon:
		if (con[r.val].type != CBits)
			return 1;
		n = con[r.val].bits.i;
		if (n == 8 || n == 4 || n == 2 || n == 1)
			return 0;
		return 1;
	default:
		return INT_MIN;
	}
}

static bits match[13] = {
	[4] = BIT(Pob),
	[5] = BIT(Pbi1),
	[6] = BIT(Pob) | BIT(Pois),
	[7] = BIT(Pob) | BIT(Pobi1),
	[8] = BIT(Pbi1) | BIT(Pbis),
	[9] = BIT(Pbi1) | BIT(Pobi1),
	[10] = BIT(Pbi1) | BIT(Pbis) | BIT(Pobi1) | BIT(Pobis),
	[11] = BIT(Pob) | BIT(Pobi1) | BIT(Pobis),
	[12] = BIT(Pbi1) | BIT(Pobi1) | BIT(Pobis),
};

static uchar *matcher[] = {
	[Pbi1] = (uchar[]){
		1,3,1,3,2,0
	},
	[Pbis] = (uchar[]){
		5,1,8,5,27,1,5,1,2,5,13,3,1,1,3,3,3,2,0,1,
		3,3,3,2,3,1,0,1,29
	},
	[Pob] = (uchar[]){
		1,3,0,3,1,0
	},
	[Pobi1] = (uchar[]){
		5,3,9,9,10,33,12,35,45,1,5,3,11,9,7,9,4,9,
		17,1,3,0,3,1,3,2,0,3,1,1,3,0,34,1,37,1,5,2,
		5,7,2,7,8,37,29,1,3,0,1,32
	},
	[Pobis] = (uchar[]){
		5,2,10,7,11,19,49,1,1,3,3,3,2,1,3,0,3,1,0,
		1,3,0,5,1,8,5,25,1,5,1,2,5,13,3,1,1,3,3,3,
		2,0,1,3,3,3,2,26,1,51,1,5,1,6,5,9,1,3,0,51,
		3,1,1,3,0,45
	},
	[Pois] = (uchar[]){
		1,3,0,1,3,3,3,2,0
	},
};

/* end of generated code */

static void
anumber(Num *tn, Blk *b, Con *con)
{
	Ins *i;
	Num *n;

	for (i=b->ins; i<&b->ins[b->nins]; i++) {
		if (rtype(i->to) != RTmp)
			continue;
		n = &tn[i->to.val];
		n->l = i->arg[0];
		n->r = i->arg[1];
		n->nl = refn(n->l, tn, con);
		n->nr = refn(n->r, tn, con);
		n->n = opn(i->op, n->nl, n->nr);
	}
}

static Ref
adisp(Con *c, Num *tn, Ref r, Fn *fn, int s)
{
	Ref v[2];
	int n;

	while (!req(r, R)) {
		assert(rtype(r) == RTmp);
		n = refn(r, tn, fn->con);
		if (!(match[n] & BIT(Pob)))
			break;
		runmatch(matcher[Pob], tn, r, v);
		assert(rtype(v[0]) == RCon);
		addcon(c, &fn->con[v[0].val], s);
		r = v[1];
	}
	return r;
}

static int
conok(Con *c)
{
	if (c->type != CBits)
		return 1;
	return c->bits.i >= INT32_MIN && c->bits.i <= INT32_MAX;
}

static int
amatch(Addr *a, Num *tn, Ref r, Fn *fn)
{
	static int pat[] = {Pobis, Pobi1, Pbis, Pois, Pbi1, -1};
	Ref ro, rb, ri, rs, v[4];
	Con *c, co;
	int s, n, *p;

	if (rtype(r) != RTmp)
		return 0;

	n = refn(r, tn, fn->con);
	memset(v, 0, sizeof v);
	for (p=pat; *p>=0; p++)
		if (match[n] & BIT(*p)) {
			runmatch(matcher[*p], tn, r, v);
			break;
		}
	if (*p < 0)
		v[1] = r;

	memset(&co, 0, sizeof co);
	ro = v[0];
	rb = adisp(&co, tn, v[1], fn, 1);
	ri = v[2];
	rs = v[3];
	s = 1;

	if (*p < 0 && co.type != CUndef)
	if (amatch(a, tn, rb, fn)) {
		if (!addcon(&a->offset, &co, 1) || !conok(&a->offset))
			return 0;
		return 1;
	}
	if (!req(ro, R)) {
		assert(rtype(ro) == RCon);
		c = &fn->con[ro.val];
		if (!addcon(&co, c, 1))
			return 0;
	}
	if (!req(rs, R)) {
		assert(rtype(rs) == RCon);
		c = &fn->con[rs.val];
		assert(c->type == CBits);
		s = c->bits.i;
	}
	ri = adisp(&co, tn, ri, fn, s);
	if (!conok(&co))
		return 0;
	*a = (Addr){co, rb, ri, s};

	if (rtype(ri) == RTmp)
	if (fn->tmp[ri.val].slot != -1) {
		if (a->scale != 1
		|| fn->tmp[rb.val].slot != -1)
			return 0;
		a->base = ri;
		a->index = rb;
	}
	if (!req(a->base, R)) {
		assert(rtype(a->base) == RTmp);
		s = fn->tmp[a->base.val].slot;
		if (s != -1)
			a->base = SLOT(s);
	}
	return 1;
}

static void
rotopt(Fn *fn, Blk *b)
{
	Ins *i, *d0, *d1;
	Ins *end;
	Con *c0, *c1;
	int64_t v0, v1, width;
	Ref x;
	uint t0, t1;

	end = &b->ins[b->nins];
	for (i = b->ins; i < end; i++) {
		if (i->op != Oor || (i->cls != Kw && i->cls != Kl))
			continue;
		if (rtype(i->arg[0]) != RTmp || rtype(i->arg[1]) != RTmp)
			continue;
		t0 = i->arg[0].val;
		t1 = i->arg[1].val;
		if (t0 < Tmp0 || t0 >= (uint)fn->ntmp ||
		    t1 < Tmp0 || t1 >= (uint)fn->ntmp)
			continue;
		if (fn->tmp[t0].nuse != 1 || fn->tmp[t1].nuse != 1)
			continue;
		d0 = fn->tmp[t0].def;
		d1 = fn->tmp[t1].def;
		if (!d0 || !d1 || d0 < b->ins || d0 >= end ||
		    d1 < b->ins || d1 >= end)
			continue;
		if (d0->op == Oshr && d1->op == Oshl) {
			Ins *tmp = d0; d0 = d1; d1 = tmp;
		}
		if (d0->op != Oshl || d1->op != Oshr)
			continue;
		if (d0->cls != i->cls || d1->cls != i->cls)
			continue;
		if (!req(d0->arg[0], d1->arg[0]))
			continue;
		if (rtype(d0->arg[1]) != RCon || rtype(d1->arg[1]) != RCon)
			continue;
		c0 = &fn->con[d0->arg[1].val];
		c1 = &fn->con[d1->arg[1].val];
		if (c0->type != CBits || c1->type != CBits)
			continue;
		v0 = c0->bits.i;
		v1 = c1->bits.i;
		width = i->cls == Kw ? 32 : 64;
		if (v0 <= 0 || v1 <= 0 || v0 >= width || v1 >= width ||
		    v0 + v1 != width)
			continue;
		x = d0->arg[0];
		i->op = Orol;
		i->arg[0] = x;
		i->arg[1] = d0->arg[1];
		d0->op = Onop;
		d1->op = Onop;
	}
}

/* instruction selection
 * requires use counts (as given by parsing)
 */
void
amd64_isel(Fn *fn)
{
	Blk *b, **sb;
	Ins *i;
	Phi *p;
	uint a;
	int n, al;
	int64_t sz;
	Num *num;

	/* assign slots to fast allocs */
	b = fn->start;
	/* specific to NAlign == 3 */ /* or change n=4 and sz /= 4 below */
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
				*i = (Ins){.op = Onop};
			}

	for (b=fn->start; b; b=b->link)
		rotopt(fn, b);

	/* process basic blocks */
	n = fn->ntmp;
	num = emalloc(n * sizeof num[0]);
	for (b=fn->start; b; b=b->link) {
		curi = &insb[NIns];
		for (sb=(Blk*[3]){b->s1, b->s2, 0}; *sb; sb++)
			for (p=(*sb)->phi; p; p=p->link) {
				for (a=0; p->blk[a] != b; a++)
					assert(a+1 < p->narg);
				fixarg(&p->arg[a], p->cls, 0, fn);
			}
		memset(num, 0, n * sizeof num[0]);
		anumber(num, b, fn->con);
		seljmp(b, num, fn);
		for (i=&b->ins[b->nins]; i!=b->ins;) {
			--i;
			assert(i->op != Osel0);
			iselblk = b;
			iselins = i;
			if (i->op == Osel1)
				i = selsel(fn, b, i, num);
			else
				sel(*i, num, fn);
		}
		idup(b, curi, &insb[NIns]-curi);
	}
	free(num);

	{
		int needfp = fn->dynalloc || fn->vararg;
		if (!needfp)
			for (b=fn->start; b && !needfp; b=b->link)
				for (i=b->ins; i!=&b->ins[b->nins]; i++)
					if (i->op == Oretaddr || i->op == Oframeaddr ||
					    i->op == Ogetrsp || i->op == Osalloc) {
						needfp = 1;
						break;
					}
		fn->use_fp = needfp;
		if (!needfp && !T.windows) {
			fn->rglob &= ~BIT(RBP);
			fn->nrglob--;
		}
	}

	if (debug['I']) {
		fprintf(stderr, "\n> After instruction selection:\n");
		printfn(fn, stderr);
	}
}

/* cproc-linux: collapse dense switch comparison trees after register
 * allocation.  The frontend emits a binary search tree whose internal
 * blocks branch on equality and unsigned-less-than comparisons against
 * one switch index; leaves jump to case bodies or the default block.
 * Dense trees are replaced by a range check and a relative jump table in
 * .rodata.  R11 must be reserved as an emit scratch register (kernel
 * builds use -no-sse, which reserves it). */
typedef struct SwPair SwPair;
struct SwPair {
	uint64_t key;
	Blk *tgt;
};
typedef struct SwCtx SwCtx;
struct SwCtx {
	Fn *fn;
	Blk *root;
	Ref idx;
	int cls;
	uint *mark;
	uint m;
	Blk **nodes;
	uint nn, capn;
	SwPair *pairs;
	uint np, cap;
	Blk *def;
	Ins *rootcmp;
	int fail;
	int why;
};

static int
swprefix(Blk *b, const char *p)
{
	size_t n = strlen(p);
	return b && b->name && strncmp(b->name, p, n) == 0;
}

static int
swdefblk(Blk *b)
{
	return swprefix(b, "switch_default") || swprefix(b, "switch_join");
}

static void
swaddpair(SwCtx *c, uint64_t key, Blk *tgt)
{
	if (c->np >= c->cap) {
		c->cap = c->cap ? c->cap * 2 : 32;
		c->pairs = realloc(c->pairs, c->cap * sizeof c->pairs[0]);
		if (!c->pairs)
			die("out of memory");
	}
	c->pairs[c->np++] = (SwPair){key, tgt};
}

static void
swmark(SwCtx *c, Blk *b)
{
	if (!b || c->fail)
		return;
	if (c->mark[b->id] == c->m) {
		c->fail = 1;
		c->why = 13;
		return;
	}
	c->mark[b->id] = c->m;
	if (c->nn >= c->capn) {
		c->capn = c->capn ? c->capn * 2 : 16;
		c->nodes = realloc(c->nodes, c->capn * sizeof c->nodes[0]);
		if (!c->nodes)
			die("out of memory");
	}
	c->nodes[c->nn++] = b;
}

static int
swcheckdef(SwCtx *c, Blk *b)
{
	if (!c->def)
		c->def = b;
	else if (c->def != b) {
		c->fail = 1;
		c->why = 14;
		return 0;
	}
	return 1;
}

/* Find the block's compare instruction.  Internal child blocks contain
 * only the compare; a root block may have earlier instructions computing
 * the switch index, but the compare must still be last. */
static int
swcmpof(Fn *fn, Blk *b, int allowextra, Ref *pidx, int *pcls,
        uint64_t *pkey, Ins **pcmp)
{
	Ins *i, *ci = 0, *last = 0;
	uint k, n = 0, ncmp = 0;
	int cls;
	uint64_t key;
	Ref a[2], con, reg;
	Con *c;

	for (k = 0; k < b->nins; k++) {
		i = &b->ins[k];
		if (i->op == Onop)
			continue;
		last = i;
		n++;
		if (i->op == Oxcmp) {
			ci = i;
			ncmp++;
		}
	}
	if (!allowextra && n != 1)
		return 0;
	if (!ci || ncmp != 1 || last != ci)
		return 0;
	cls = ci->cls;
	if (cls != Kw && cls != Kl)
		return 0;
	a[0] = ci->arg[0];
	a[1] = ci->arg[1];
	if (rtype(a[0]) == RCon && rtype(a[1]) == RTmp && isreg(a[1])) {
		con = a[0];
		reg = a[1];
	} else if (rtype(a[1]) == RCon && rtype(a[0]) == RTmp && isreg(a[0])) {
		con = a[1];
		reg = a[0];
	} else
		return 0;
	if (con.val >= (uint)fn->ncon)
		return 0;
	c = &fn->con[con.val];
	if (c->type != CBits)
		return 0;
	key = cls == Kw ? (uint32_t)c->bits.i : (uint64_t)c->bits.i;
	if (req(*pidx, R)) {
		*pidx = reg;
		*pcls = cls;
	} else if (!req(*pidx, reg) || *pcls != cls)
		return 0;
	*pkey = key;
	if (pcmp)
		*pcmp = ci;
	return 1;
}

static void swparse(SwCtx *c, Blk *b, uint64_t lo, uint64_t hi, int isroot);

static void
swsub(SwCtx *c, Blk *b, int empty, uint64_t lo, uint64_t hi)
{
	if (c->fail)
		return;
	if (!b) {
		c->fail = 1;
		c->why = 10;
		return;
	}
	if (empty) {
		swcheckdef(c, b);
		return;
	}
	if (swprefix(b, "switch_lt") || swprefix(b, "switch_gt")) {
		swparse(c, b, lo, hi, 0);
		return;
	}
	/* A direct child body is only valid for a one-value range. */
	if (lo != hi) {
		c->fail = 1;
		c->why = 12;
		return;
	}
	swaddpair(c, lo, b);
}

static void
swparse(SwCtx *c, Blk *b, uint64_t lo, uint64_t hi, int isroot)
{
	Ref pidx = c->idx;
	int pcls = c->cls;
	uint64_t key, ukey;
	Blk *f, *l, *r;
	Ins *cmp;
	int ucls;

	if (c->fail || !b || c->mark[b->id] == c->m) {
		c->fail = 1;
		c->why = 1;
		return;
	}
	if (b->jmp.type != (short)(Jjf + Cieq)) {
		c->fail = 1;
		c->why = 2;
		return;
	}
	if (!swcmpof(c->fn, b, isroot, &pidx, &pcls, &key, &cmp)) {
		c->fail = 1;
		c->why = 3;
		return;
	}
	if (req(c->idx, R)) {
		c->idx = pidx;
		c->cls = pcls;
	}
	if (isroot && cmp)
		c->rootcmp = cmp;
	if (key < lo || key > hi) {
		c->fail = 1;
		c->why = 4;
		return;
	}
	swmark(c, b);
	if (!b->s1) {
		c->fail = 1;
		c->why = 5;
		return;
	}
	swaddpair(c, key, b->s1);
	f = b->s2;
	if (!f) {
		c->fail = 1;
		c->why = 6;
		return;
	}
	if (!swprefix(f, "switch_ne")) {
		/* Both remaining subtrees were the same default target. */
		/* A single-key node has only the default target here; the
		 * default may be an arbitrary user label block, not just
		 * the frontend's switch_default/switch_join naming. */
		swcheckdef(c, f);
		return;
	}
	pidx = c->idx;
	pcls = c->cls;
	if (f->jmp.type != (short)(Jjf + Ciult)
	|| !swcmpof(c->fn, f, 0, &pidx, &pcls, &ukey, 0)
	|| ukey != key || !req(pidx, c->idx) || pcls != c->cls) {
		c->fail = 1;
		return;
	}
	swmark(c, f);
	(void)ucls;
	l = f->s1;
	r = f->s2;
	if (!l || !r) {
		c->fail = 1;
		return;
	}
	swsub(c, l, lo == key, lo, key - 1);
	swsub(c, r, key == hi, key + 1, hi);
}

static int
swregused(Fn *fn, int reg)
{
	Blk *b;
	Ins *i;
	Phi *p;
	uint k, a;
	Ref r;

	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link) {
			if (rtype(p->to) == RTmp && p->to.val == (uint)reg)
				return 1;
			for (a = 0; a < p->narg; a++)
				if (rtype(p->arg[a]) == RTmp
				&& p->arg[a].val == (uint)reg)
					return 1;
		}
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (i->op == Onop)
				continue;
			Ref r0[3] = {i->to, i->arg[0], i->arg[1]};
			for (k = 0; k < 3; k++) {
				r = r0[k];
				if (rtype(r) == RTmp && r.val == (uint)reg)
					return 1;
				if (rtype(r) == RMem) {
					Mem *m = &fn->mem[r.val];
					if (rtype(m->base) == RTmp
					&& m->base.val == (uint)reg)
						return 1;
					if (rtype(m->index) == RTmp
					&& m->index.val == (uint)reg)
						return 1;
				}
			}
		}
		r = b->jmp.arg;
		if (rtype(r) == RTmp && r.val == (uint)reg)
			return 1;
	}
	return 0;
}

static int
swcmpkey(const void *a, const void *b)
{
	const SwPair *x = a, *y = b;
	if (x->key != y->key)
		return x->key < y->key ? -1 : 1;
	return 0;
}

void
amd64_swtab(Fn *fn)
{
	Blk *b, *root, **roots, **pp;
	uchar *dead;
	uint *mark;
	uint m = 0;
	uint nr = 0, capr = 0, ri;
	int needslot = 0;
	int oldslot = fn->slot;

	if (strncmp(T.name, "amd64_", 6) != 0)
		return;
	if (!(T.rglob & BIT(R11)))
		return;
	mark = emalloc(fn->nblk * sizeof mark[0]);
	memset(mark, 0, fn->nblk * sizeof mark[0]);
	dead = emalloc(fn->nblk);
	memset(dead, 0, fn->nblk);
	capr = 16;
	roots = emalloc(capr * sizeof roots[0]);
	for (b = fn->start; b; b = b->link) {
		if (b->jmp.type != (short)(Jjf + Cieq))
			continue;
		if (!b->s2 || !swprefix(b->s2, "switch_ne"))
			continue;
		if (swprefix(b, "switch_lt") || swprefix(b, "switch_gt")
		|| swprefix(b, "switch_ne"))
			continue;
		if (nr >= capr) {
			capr *= 2;
			roots = realloc(roots, capr * sizeof roots[0]);
			if (!roots)
				die("out of memory");
		}
		roots[nr++] = b;
	}
	if (!nr) {
		free(roots);
		free(mark);
		free(dead);
		return;
	}
	for (ri = 0; ri < nr; ri++) {
		SwCtx c;
		uint64_t lo, hi, min, max, span, k;
		uint ncase, j;
		Blk **tgt;
		Jtab *jt;
		int convert = 1;

		root = roots[ri];
		if (!root || dead[root->id])
			continue;
		memset(&c, 0, sizeof c);
		c.fn = fn;
		c.root = root;
		c.idx = R;
		c.mark = mark;
		c.m = ++m;
		lo = 0;
		/* The frontend classifies switch keys as w or l; w values
		 * are compared as unsigned 32-bit quantities. */
		hi = ~0ULL;
		swparse(&c, root, lo, hi, 1);
		if (c.fail || c.np == 0 || !c.def) {
			convert = 0;
			if (!c.fail) c.why = 20;
		}
		if (convert) {
			qsort(c.pairs, c.np, sizeof c.pairs[0], swcmpkey);
			min = c.pairs[0].key;
			max = c.pairs[c.np-1].key;
			if (max < min || max - min > 1000000ULL) {
				convert = 0; c.why = 21;
			}
			else {
				span = max - min + 1;
				ncase = c.np;
				for (j = 1; j < c.np; j++)
					if (c.pairs[j].key == c.pairs[j-1].key) {
						convert = 0; c.why = 23;
					}
				if (span < 2 || span > 4096
				|| span > 4ULL * ncase + 8
				|| max > 0x7fffffffULL) {
					convert = 0; c.why = 22;
				}
			}
		}
		if (!convert) {
			free(c.nodes);
			free(c.pairs);
			continue;
		}
		span = max - min + 1;
		tgt = emalloc(span * sizeof tgt[0]);
		for (k = 0; k < span; k++)
			tgt[k] = c.def;
		for (j = 0; j < c.np; j++)
			tgt[c.pairs[j].key - min] = c.pairs[j].tgt;
		/* Remove the comparison tree blocks except its root. */
		for (pp = &fn->start; (b = *pp); ) {
			if (b != root && mark[b->id] == c.m) {
				dead[b->id] = 1;
				*pp = b->link;
			} else
				pp = &b->link;
		}
		/* Keep any non-tree instructions that were merged into root. */
		if (c.rootcmp)
			c.rootcmp->op = Onop;
		root->jmp.type = Jjtab;
		root->jmp.arg = R;
		root->s1 = root->s2 = 0;
		jt = emalloc(sizeof *jt);
		memset(jt, 0, sizeof *jt);
		jt->idx = c.idx;
		jt->cls = c.cls;
		jt->min = min;
		jt->span = span;
		jt->def = c.def;
		jt->tgt = tgt;
		jt->slot = -1;
		jt->needstack = swregused(fn, jt->idx.val);
		if (jt->needstack) {
			needslot = 1;
			jt->slot = oldslot;
		}
		root->jtab = jt;
		/* Targets are referenced by the jump table even if their
		 * CFG predecessor counts drop after tree removal. */
		if (jt->def->npred < 2)
			jt->def->npred = 2;
		for (k = 0; k < span; k++)
			if (jt->tgt[k]->npred < 2)
				jt->tgt[k]->npred = 2;
		free(c.nodes);
		free(c.pairs);
		(void)root;
	}
	if (needslot)
		fn->slot += 2;
	free(roots);
	free(mark);
	free(dead);
}

/* cproc-linux: reuse flags across a fallthrough branch pair.
 * Switch lowering compares the index against a key, branches on equality,
 * and the fallthrough block compares the same operands again for the
 * less-than branch.  When the two blocks are laid out consecutively and the
 * second block has only the first as predecessor, one cmp/test suffices:
 * the conditional branch does not modify flags. */
static Ins *
amd64_flagsetter(Blk *b)
{
	Ins *i;

	for (i = &b->ins[b->nins]; i != b->ins; ) {
		i--;
		if (i->op == Onop)
			continue;
		if (!amd64_op[i->op].lflag || amd64_op[i->op].zflag)
			return i;
	}
	return 0;
}

void
amd64_jccfuse(Fn *fn)
{
	Blk *b, *nb;
	Ins *bi, *ni;

	if (strncmp(T.name, "amd64_", 6) != 0)
		return;
	for (b = fn->start; b; b = b->link) {
		if (b->jmp.type < Jjf || b->jmp.type > Jjf1)
			continue;
		nb = b->link;
		if (!nb || (nb != b->s1 && nb != b->s2))
			continue;
		if (nb->npred != 1 || nb->jmp.type < Jjf
		|| nb->jmp.type > Jjf1)
			continue;
		bi = amd64_flagsetter(b);
		ni = amd64_flagsetter(nb);
		if (!bi || !ni || bi->op != Oxcmp || ni->op != Oxcmp)
			continue;
		if (bi->cls != ni->cls
		|| !req(bi->arg[0], ni->arg[0])
		|| !req(bi->arg[1], ni->arg[1]))
			continue;
		{
			Ins *j;
			int ok = 1;

			/* bi must be the last real instruction in b: post-regalloc
			 * operand refs are physical registers, so a later instruction
			 * (or one in nb before ni) writing an operand register means
			 * ni compares a changed value, not b's compare input. */
			for (j = bi + 1; j < &b->ins[b->nins]; j++)
				if (j->op != Onop) {
					ok = 0;
					break;
				}
			if (!ok)
				continue;

			/* nb must not clobber flags or the compared registers before
			 * reaching ni, otherwise the fused branch cannot reuse b's
			 * cmp result/flags. */
			for (j = nb->ins; j < ni; j++) {
				if (j->op == Onop)
					continue;
				if (!amd64_op[j->op].lflag || amd64_op[j->op].zflag) {
					ok = 0;
					break;
				}
				if (rtype(j->to) == RTmp &&
				    (req(j->to, ni->arg[0]) || req(j->to, ni->arg[1]))) {
					ok = 0;
					break;
				}
			}
			if (!ok)
				continue;
		}
		*ni = (Ins){.op = Onop};
	}
}
