#include "all.h"

/* Cproc-Linux patch: i386 cdecl ABI lowering.
 *
 * Calling convention (matches the Cproc-Linux pcc i386 userland
 * convention: every argument occupies a stack slot, the
 * caller pushes/cleans, the callee returns in registers):
 *
 *   - Without -mregparm=3, ALL arguments are passed on the
 *     stack, left to right at increasing addresses: arg0 at
 *     %esp+0 at the call, arg1 right above it, and so on.
 *     The caller allocates the outgoing area (sub %esp, N),
 *     stores the arguments, calls, then releases it
 *     (add %esp, N) -- cdecl.
 *   - Under -mregparm=3 (matching GCC i386), integer-class
 *     arguments are allocated to %eax, %edx, %ecx in 4-byte
 *     word units: w/pointers take one word, l/Kd integers two,
 *     and small aggregates ceil(size/4) words in memory order.
 *     An argument that does not fit, and all later integer
 *     arguments, go on the stack.  Floating-point arguments
 *     always go on the stack and do not consume integer regs.
 *     Variadic calls/callees disable regparm (all stack).
 *   - Slot sizes: w/s (and sub-word, after elimsb) = 4 bytes,
 *     l/d = 8 bytes (low half at the lower address).  Float
 *     values travel as integer bit patterns in these slots;
 *     d returns in %eax:%edx exactly like l, s in %eax.
 *   - Aggregates (Lc): i386 SysV.  Arguments travel by
 *     value on the stack, occupying ceil(size/4) 4-byte
 *     units (the caller copies size bytes into the
 *     outgoing area; padding bytes are uninitialised), or in
 *     regparm words as above.  Without regparm every aggregate
 *     return goes through a hidden result pointer passed as
 *     the FIRST stack argument (one 4-byte unit, pointer stored
 *     as a word); the callee copies size bytes there, returns
 *     the same pointer in %eax, and pops the hidden unit with
 *     `ret $4' (emit.c).  Under -mregparm=3 the hidden pointer
 *     arrives in %eax and is not popped by the callee.
 *     Matches GCC i386 in both directions.
 *   - Results: w in %eax, l in %eax (low) : %edx (high).
 *     The l copies use the Ocopy-to-%eax/%edx convention
 *     documented in isel.c (isel expands each to one half).
 *   - Variadic calls work (all stack anyway).  For callees,
 *     vastart stores a pointer to the first unnamed stack
 *     argument into *ap; vaarg loads from it and advances
 *     by the argument size (4 for w, 8 for l).  This is
 *     QBE-internal: the va_list object is just a pointer.
 *
 * Stack argument slots are addressed with negative SLOT
 * indices (SLOT(-1) = first argument, at 8(%ebp) once the
 * frame pointer is set up; see slot() in emit.c).
 */

typedef struct RAlloc RAlloc;

struct RAlloc {
	Ins i;
	RAlloc *link;
};

static const int regtbl[3] = { REAX, REDX, RECX };

/* The generic QBE type layout aligns 64-bit fields (l/d) to 8 bytes,
 * but the i386 SysV ABI aligns them to 4.  Recompute aggregate size
 * and alignment with i386 rules so raw copies match GCC objects
 * (e.g. struct { long long x; int y; } is 12 bytes, not 16). */
static uint64_t i386_tysize(Typ *);
static uint64_t i386_tyalign(Typ *);

static void
i386_field(Field *f, uint64_t *ps, uint64_t *pa)
{
	uint64_t s, a;

	switch (f->type) {
	case Fb: s = 1; a = 1; break;
	case Fh: s = 2; a = 2; break;
	case Fw: s = 4; a = 4; break;
	case Fs: s = 4; a = 4; break;
	case Fl: s = 8; a = 4; break;
	case Fd: s = 8; a = 4; break;
	case FTyp:
		s = i386_tysize(&typ[f->len]);
		a = i386_tyalign(&typ[f->len]);
		break;
	default:
		die("i386 backend: invalid aggregate field");
	}
	if (a > 4)
		a = 4;
	*ps = s;
	*pa = a;
}

static uint64_t
i386_tyalign(Typ *t)
{
	Field *f;
	uint64_t a, fa, s;
	uint n;

	if (t->isdark)
		return t->align >= 0 ? (uint64_t)1 << t->align : 1;
	a = 1;
	for (n=0; n<t->nunion; n++)
		for (f=t->fields[n]; f->type!=FEnd; f++) {
			if (f->type == FPad)
				continue;
			i386_field(f, &s, &fa);
			if (fa > a)
				a = fa;
		}
	return a;
}

static uint64_t
i386_tysize(Typ *t)
{
	Field *f;
	uint64_t sz, mx, fa, s;
	uint n;

	if (t->isdark)
		return t->size;
	if (t->isunion) {
		mx = 0;
		for (n=0; n<t->nunion; n++)
			for (f=t->fields[n]; f->type!=FEnd; f++) {
				if (f->type == FPad)
					continue;
				i386_field(f, &s, &fa);
				if (s > mx)
					mx = s;
			}
		fa = i386_tyalign(t);
		return (mx + fa - 1) & ~(fa - 1);
	}
	sz = 0;
	for (n=0; n<t->nunion; n++)
		for (f=t->fields[n]; f->type!=FEnd; f++) {
			if (f->type == FPad)
				continue;
			i386_field(f, &s, &fa);
			sz = (sz + fa - 1) & ~(fa - 1);
			sz += s;
		}
	fa = i386_tyalign(t);
	return (sz + fa - 1) & ~(fa - 1);
}

/* number of 4-byte stack units a type occupies;
 * aggregate types are never empty in IL from C */
static int
tyunits(Typ *t)
{
	uint64_t sz;

	sz = i386_tysize(t);
	if (sz == 0)
		die("i386 backend: zero-size aggregate");
	return (int)((sz + 3) / 4);
}

/* copy size bytes from src to dst (both Kl pointers).
 * Emission order is reverse execution order: within
 * each chunk the store is emitted before the loads
 * and address adds that feed it.  Chunks (4-byte
 * words, then a short/byte tail) are independent. */
static void
copyagg(Fn *fn, Ref dst, Ref src, uint64_t size)
{
	uint64_t off;
	Ref sd, ss, t;

	for (off=0; off<size;) {
		uint64_t rem;
		int opok;

		rem = size - off;
		if (rem >= 4) {
			t = newtmp("abi", Kw, fn);
			if (off) {
				sd = newtmp("abi", Kl, fn);
				ss = newtmp("abi", Kl, fn);
			} else {
				sd = dst;
				ss = src;
			}
			emit(Ostorew, Kw, R, t, sd);
			emit(Oload, Kw, t, ss, R);
			if (off) {
				emit(Oadd, Kl, sd, dst, getcon((int64_t)off, fn));
				emit(Oadd, Kl, ss, src, getcon((int64_t)off, fn));
			}
			off += 4;
			continue;
		}
		opok = rem == 2;
		t = newtmp("abi", Kw, fn);
		if (off) {
			sd = newtmp("abi", Kl, fn);
			ss = newtmp("abi", Kl, fn);
		} else {
			sd = dst;
			ss = src;
		}
		if (opok) {
			emit(Ostoreh, Kw, R, t, sd);
			emit(Oloaduh, Kw, t, ss, R);
		} else {
			/* rem is 1 or 3: copy one byte now,
			 * the rest loops around (3 = 1+2) */
			emit(Ostoreb, Kw, R, t, sd);
			emit(Oloadub, Kw, t, ss, R);
			rem = 1;
		}
		if (off) {
			emit(Oadd, Kl, sd, dst, getcon((int64_t)off, fn));
			emit(Oadd, Kl, ss, src, getcon((int64_t)off, fn));
		}
		off += rem;
	}
}

static int
argunits(Ins *i)
{
	switch (i->op) {
	case Oargv:
		return 0;
	case Oarg:
	case Opar:
		if (i->cls == Kw || i->cls == Ks)
			return 1;
		if (i->cls == Kl || i->cls == Kd)
			return 2;
		break;
	case Oargc:
	case Oparc:
		return tyunits(&typ[i->arg[0].val]);
	case Oarge:
	case Opare:
		die("i386 backend: env arguments unsupported yet");
	default:
		die("unreachable");
	}
	die("i386 backend: float unsupported yet");
}

/* Number of integer register words an argument/parameter consumes:
 * >0 integer class (Kw=1, Kl=2, aggregate=words), 0 floating point
 * (always stack, no effect on register allocation), -1 aggregate
 * too large for the three regparm registers. */
static int
regwords(Ins *i)
{
	switch (i->op) {
	case Oarg:
	case Opar:
		if (i->cls == Kw)
			return 1;
		if (i->cls == Kl)
			return 2;
		if (i->cls == Ks || i->cls == Kd)
			return 0;
		return 0;
	case Oargc:
	case Oparc: {
		int u;

		u = tyunits(&typ[i->arg[0].val]);
		return u <= 3 ? u : -1;
	}
	default:
		return 0;
	}
}

/* Define w as the little-endian word of rem (1..4) bytes read from
 * the aggregate at base+off.  Emission order is reverse execution
 * order; the address temporary instructions are emitted after the
 * loads that use them. */
static void
emitaggword(Fn *fn, Ref base, int off, int rem, Ref w)
{
	if (rem >= 4) {
		if (off) {
			Ref a;

			a = newtmp("abi", Kl, fn);
			emit(Oload, Kw, w, a, R);
			emit(Oadd, Kl, a, base, getcon(off, fn));
		} else
			emit(Oload, Kw, w, base, R);
	} else if (rem == 2) {
		if (off) {
			Ref a;

			a = newtmp("abi", Kl, fn);
			emit(Oloaduh, Kw, w, a, R);
			emit(Oadd, Kl, a, base, getcon(off, fn));
		} else
			emit(Oloaduh, Kw, w, base, R);
	} else if (rem == 1) {
		if (off) {
			Ref a;

			a = newtmp("abi", Kl, fn);
			emit(Oloadub, Kw, w, a, R);
			emit(Oadd, Kl, a, base, getcon(off, fn));
		} else
			emit(Oloadub, Kw, w, base, R);
	} else {
		/* rem == 3: uint16 low half | byte2 << 16 */
		Ref a0, a2, lo, b, bs;

		a0 = off ? newtmp("abi", Kl, fn) : base;
		a2 = newtmp("abi", Kl, fn);
		lo = newtmp("abi", Kw, fn);
		b = newtmp("abi", Kw, fn);
		bs = newtmp("abi", Kw, fn);
		emit(Oor, Kw, w, lo, bs);
		emit(Oshl, Kw, bs, b, getcon(16, fn));
		emit(Oloadub, Kw, b, a2, R);
		emit(Oadd, Kl, a2, base, getcon(off + 2, fn));
		emit(Oloaduh, Kw, lo, a0, R);
		if (off)
			emit(Oadd, Kl, a0, base, getcon(off, fn));
	}
}

static void
selret(Blk *b, Fn *fn)
{
	int j, k, cty;

	j = b->jmp.type;
	if (!isret(j) || j == Jret0)
		return;
	(void)fn;

	if (j == Jretc) {
		/* hidden result pointer (fn->retr, set up
		 * by selpar) in %eax; copy the aggregate
		 * there.  The %eax copy is emitted first
		 * so it executes last, after the copy. */
		if (req(fn->retr, R))
			die("i386 backend: aggregate return without hidden pointer");
		emit(Ocopy, Kl, TMP(REAX), fn->retr, R);
		copyagg(fn, fn->retr, b->jmp.arg,
			i386_tysize(&typ[fn->retty]));
		b->jmp.type = Jret0;
		b->jmp.arg = CALL(1);
		return;
	}
	k = j - Jretw;
	if (k == Kl || k == Kd) {
		emit(Ocopy, k, TMP(REAX), b->jmp.arg, R);
		emit(Ocopy, k, TMP(REDX), b->jmp.arg, R);
		cty = 2;
	} else {
		emit(Ocopy, k, TMP(REAX), b->jmp.arg, R);
		cty = 1;
	}
	b->jmp.type = Jret0;
	b->jmp.arg = CALL(cty);
}

static void
selcall(Fn *fn, Ins *i0, Ins *i1, RAlloc **rap)
{
	Ins *i;
	Ref rbase, r1;
	Typ *aret;
	RAlloc *ra;
	int stk, off, cty, clean;
	int narg, *argreg, nreg, hasvararg, j;
	int use_regs, hiddenreg, stopped;
	Ref *hi64, **aggw;

	aret = 0;
	if (!req(i1->arg[1], R))
		aret = &typ[i1->arg[1].val];

	/* GCC disables regparm for variadic calls (all arguments go on
	 * the stack). */
	narg = i1 - i0;
	argreg = NULL;
	hi64 = NULL;
	aggw = NULL;
	nreg = 0;
	hasvararg = 0;
	for (i=i0; i<i1; i++)
		if (i->op == Oargv)
			hasvararg = 1;
	use_regs = i386_regparm3 && !hasvararg;
	hiddenreg = aret && use_regs;
	stopped = 0;
	if (use_regs) {
		argreg = alloc(narg * sizeof argreg[0]);
		for (j=0; j<narg; j++)
			argreg[j] = -1;
		hi64 = alloc(narg * sizeof hi64[0]);
		memset(hi64, 0, narg * sizeof hi64[0]);
		aggw = alloc(narg * sizeof aggw[0]);
		memset(aggw, 0, narg * sizeof aggw[0]);
		if (hiddenreg)
			nreg = 1; /* hidden aggregate result pointer in %eax */
		for (i=i0, j=0; i<i1; i++, j++) {
			int w;

			if (i->op == Oargv)
				continue;
			w = regwords(i);
			if (w == 0)
				continue; /* float: stack, no reg consumed */
			if (w > 0 && !stopped && w <= 3 - nreg) {
				argreg[j] = nreg;
				nreg += w;
			} else {
				stopped = 1;
			}
		}
	}

	/* total outgoing stack bytes (cdecl: caller cleans,
	 * except a hidden result pointer unit passed on the stack,
	 * which the callee pops with ret $4) */
	stk = (aret && !hiddenreg) ? 4 : 0;
	for (i=i0, j=0; i<i1; i++, j++)
		if (!argreg || argreg[j] < 0)
			stk += 4 * argunits(i);
	stk = i386_stackalign(stk);
	clean = stk - ((aret && !hiddenreg) ? 4 : 0);

	/* emission order is reverse execution order:
	 *   exec: sub %esp,stk ; store args (hidden ptr
	 *         first) ; call ; copy results out of
	 *         %eax/%edx ; add %esp,clean
	 */
	if (clean)
		emit(Osalloc, Kw, R, getcon(-clean, fn), R);

	if (aret) {
		/* allocate the return pad; the hidden
		 * pointer passed to the callee is i1->to */
		ra = alloc(sizeof *ra);
		ra->i = (Ins){.op = Oalloc4, .cls = Kl,
			.to = i1->to, .arg = {getcon((int64_t)i386_tysize(aret), fn)}};
		ra->link = *rap;
		*rap = ra;
		/* callee returns the pointer in %eax:
		 * copy it to the result temp (same value
		 * as the pad address, but the copy makes
		 * the call's %eax definition explicit for
		 * spill/rega, exactly as on amd64) */
		emit(Ocopy, Kl, i1->to, TMP(REAX), R);
		cty = 1;
	} else if (i1->cls == Kl || i1->cls == Kd) {
		emit(Ocopy, i1->cls, i1->to, TMP(REAX), R);
		emit(Ocopy, i1->cls, i1->to, TMP(REDX), R);
		cty = 2;
	} else if (KBASE(i1->cls) == 0 || i1->cls == Ks) {
		emit(Ocopy, i1->cls, i1->to, TMP(REAX), R);
		cty = 1;
	} else
		cty = 0;

	emit(Ocall, i1->cls, R, i1->arg[0], CALL(cty | (nreg << 4)));

	if (use_regs) {
		/* emit fixed-register copies first; the definitions of the
		 * temporaries they copy from are emitted afterwards, so in
		 * execution order all computations precede the copies. */
		if (hiddenreg)
			emit(Ocopy, Kw, TMP(REAX), i1->to, R);
		for (i=i0, j=0; i<i1; i++, j++) {
			int r;

			r = argreg[j];
			if (r < 0)
				continue;
			if (i->op == Oarg && i->cls == Kw) {
				emit(Ocopy, Kw, TMP(regtbl[r]), i->arg[0], R);
			} else if (i->op == Oarg && i->cls == Kl) {
				Ref h;

				h = newtmp("abi", Kl, fn);
				hi64[j] = h;
				emit(Ocopy, Kw, TMP(regtbl[r+1]), h, R);
				emit(Ocopy, Kw, TMP(regtbl[r]), i->arg[0], R);
			} else if (i->op == Oargc) {
				int u, k;
				Ref *ws;

				u = tyunits(&typ[i->arg[0].val]);
				ws = alloc(u * sizeof ws[0]);
				aggw[j] = ws;
				for (k=0; k<u; k++) {
					ws[k] = newtmp("abi", Kw, fn);
					emit(Ocopy, Kw, TMP(regtbl[r+k]), ws[k], R);
				}
			}
		}
		for (i=i0, j=0; i<i1; i++, j++) {
			if (argreg[j] < 0)
				continue;
			if (i->op == Oarg && i->cls == Kl) {
				emit(Oshr, Kl, hi64[j], i->arg[0], getcon(32, fn));
			} else if (i->op == Oargc) {
				uint64_t size;
				int u, k;

				u = tyunits(&typ[i->arg[0].val]);
				size = i386_tysize(&typ[i->arg[0].val]);
				for (k=0; k<u; k++) {
					int woff, rem;

					woff = 4 * k;
					rem = (int)(size - (uint64_t)woff);
					if (rem > 4)
						rem = 4;
					emitaggword(fn, i->arg[1], woff, rem,
						aggw[j][k]);
				}
			}
		}
	}

	if (stk) {
		rbase = newtmp("abi", Kl, fn);
		off = 0;
		if (aret && !hiddenreg) {
			/* hidden result pointer: one word
			 * at offset 0 (value is i1->to) */
			r1 = newtmp("abi", Kl, fn);
			emit(Ostorew, Kw, R, i1->to, r1);
			emit(Oadd, Kl, r1, rbase, CON_Z);
			off = 4;
		}
		for (i=i0, j=0; i<i1; i++, j++) {
			int u;

			if (argreg && argreg[j] >= 0)
				continue;
			u = argunits(i);
			if (!u)
				continue;
			if (i->op == Oargc) {
				Ref dst;

				dst = off ? newtmp("abi", Kl, fn) : rbase;
				copyagg(fn, dst, i->arg[1],
					i386_tysize(&typ[i->arg[0].val]));
				if (off)
					emit(Oadd, Kl, dst, rbase,
						getcon(off, fn));
			} else {
				r1 = newtmp("abi", Kl, fn);
				if (i->cls == Kl)
					emit(Ostorel, 0, R, i->arg[0], r1);
				else if (i->cls == Kd)
					emit(Ostored, 0, R, i->arg[0], r1);
				else
					emit(Ostorew, 0, R, i->arg[0], r1);
				emit(Oadd, Kl, r1, rbase, getcon(off, fn));
			}
			off += 4 * u;
		}
		emit(Osalloc, Kl, rbase, getcon(stk, fn), R);
	}
}

/* returns the number of 4-byte units of named arguments
 * (including the hidden result-pointer unit, if any) */
static int
selpar(Fn *fn, Ins *i0, Ins *i1)
{
	Ins *i;
	int s, nreg, use_regs, stopped;

	curi = &insb[NIns];
	use_regs = i386_regparm3 && !fn->vararg;
	nreg = 0;
	s = 0;
	stopped = 0;
	if (fn->retty >= 0) {
		/* hidden result pointer; under regparm it is the first
		 * register word (%eax), otherwise the first stack unit */
		Ref rw;

		fn->retr = newtmp("abi", Kl, fn);
		rw = newtmp("abi", Kw, fn);
		emit(Oextuw, Kl, fn->retr, rw, R);
		if (use_regs) {
			emit(Ocopy, Kw, rw, TMP(regtbl[0]), R);
			nreg = 1;
		} else {
			emit(Oload, Kw, rw, SLOT(-1), R);
			s = 1;
		}
	}
	for (i=i0; i<i1; i++) {
		int u, w;

		u = argunits(i);
		w = use_regs ? regwords(i) : 0;
		if (w != 0) {
			if (w > 0 && !stopped && w <= 3 - nreg) {
				if (i->op == Opar && i->cls == Kw) {
					emit(Ocopy, Kw, i->to,
						TMP(regtbl[nreg]), R);
				} else if (i->op == Opar && i->cls == Kl) {
					Ref lo, hi, lo64, hi64, hs;

					lo = newtmp("abi", Kw, fn);
					hi = newtmp("abi", Kw, fn);
					lo64 = newtmp("abi", Kl, fn);
					hi64 = newtmp("abi", Kl, fn);
					hs = newtmp("abi", Kl, fn);
					emit(Oor, Kl, i->to, lo64, hs);
					emit(Oshl, Kl, hs, hi64, getcon(32, fn));
					emit(Oextuw, Kl, hi64, hi, R);
					emit(Oextuw, Kl, lo64, lo, R);
					emit(Ocopy, Kw, hi,
						TMP(regtbl[nreg+1]), R);
					emit(Ocopy, Kw, lo,
						TMP(regtbl[nreg]), R);
				} else if (i->op == Oparc) {
					Typ *t;
					int k;

					t = &typ[i->arg[0].val];
					for (k=0; k<w; k++) {
						Ref a, v;

						v = newtmp("abi", Kw, fn);
						if (k) {
							a = newtmp("abi", Kl, fn);
							emit(Ostorew, Kw, R, v, a);
							emit(Oadd, Kl, a, i->to,
								getcon(4*k, fn));
						} else {
							emit(Ostorew, Kw, R, v, i->to);
						}
						emit(Ocopy, Kw, v,
							TMP(regtbl[nreg+k]), R);
					}
					emit(Oalloc4, Kl, i->to,
						getcon((int64_t)i386_tysize(t), fn), R);
				} else
					die("i386 backend: bad regparm par");
				nreg += w;
				continue;
			}
			if (w > 0)
				stopped = 1;
		}
		switch (i->op) {
		case Opar:
			emit(Oload, i->cls, i->to, SLOT(-1-s), R);
			break;
		case Oparc: {
			/* local copy of the incoming by-value
			 * aggregate: src is the slot address,
			 * dst is a fresh local allocation;
			 * the alloc executes before the copy
			 * (emitted after it) */
			Ref src;
			Typ *t;

			t = &typ[i->arg[0].val];
			src = newtmp("abi", Kl, fn);
			copyagg(fn, i->to, src, i386_tysize(t));
			emit(Oaddr, Kl, src, SLOT(-1-s), R);
			emit(Oalloc4, Kl, i->to,
				getcon((int64_t)i386_tysize(t), fn), R);
			break;
		}
		default:
			die("unreachable");
		}
		s += u;
	}
	fn->reg = i386_argregs(CALL(nreg << 4), 0);
	return s;
}

static void
selvaarg(Fn *fn, Ins *i)
{
	Ref loc, newloc;
	int sz;

	sz = (i->cls == Kl || i->cls == Kd) ? 8 : 4;
	loc = newtmp("abi", Kw, fn);
	newloc = newtmp("abi", Kw, fn);
	/* exec: loc = *ap; *ap = loc + sz; %to = load %loc */
	emit(Oload, i->cls, i->to, loc, R);
	emit(Ostorew, Kw, R, newloc, i->arg[0]);
	emit(Oadd, Kw, newloc, loc, getcon(sz, fn));
	emit(Oload, Kw, loc, i->arg[0], R);
}

static void
selvastart(Fn *fn, int named, Ref ap)
{
	Ref r;

	r = newtmp("abi", Kl, fn);
	/* *ap = address of first unnamed stack argument */
	emit(Ostorew, Kw, R, r, ap);
	emit(Oaddr, Kl, r, SLOT(-1-named), R);
}

void
i386_abi(Fn *fn)
{
	Blk *b;
	Ins *i, *i0;
	RAlloc *ral;
	int n0, n1, ioff, named;

	for (b=fn->start; b; b=b->link)
		b->visit = 0;

	/* lower parameters */
	for (b=fn->start, i=b->ins; i<&b->ins[b->nins]; i++)
		if (!ispar(i->op))
			break;
	named = selpar(fn, b->ins, i);
	n0 = &insb[NIns] - curi;
	ioff = i - b->ins;
	n1 = b->nins - ioff;
	vgrow(&b->ins, n0+n1);
	icpy(b->ins+n0, b->ins+ioff, n1);
	icpy(b->ins, curi, n0);
	b->nins = n0+n1;

	/* lower calls, returns, and vararg instructions */
	ral = 0;
	b = fn->start;
	do {
		if (!(b = b->link))
			b = fn->start; /* do it last */
		if (b->visit)
			continue;
		curi = &insb[NIns];
		selret(b, fn);
		for (i=&b->ins[b->nins]; i!=b->ins;)
			switch ((--i)->op) {
			default:
				emiti(*i);
				break;
			case Ocall:
				for (i0=i; i0>b->ins; i0--)
					if (!isarg((i0-1)->op))
						break;
				selcall(fn, i0, i, &ral);
				i = i0;
				break;
			case Ovastart:
				selvastart(fn, named, i->arg[0]);
				break;
			case Ovaarg:
				selvaarg(fn, i);
				break;
			case Oarg:
			case Oargc:
				die("unreachable");
			}
		if (b == fn->start)
			for (; ral; ral=ral->link)
				emiti(ral->i);
		idup(b, curi, &insb[NIns]-curi);
	} while (b != fn->start);

	if (debug['A']) {
		fprintf(stderr, "\n> After ABI lowering:\n");
		printfn(fn, stderr);
	}
}
