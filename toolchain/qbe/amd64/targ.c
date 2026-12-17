#include "all.h"

Amd64Op amd64_op[NOp] = {
#define O(op, t, x) [O##op] =
#define X(nm, zf, lf) { nm, zf, lf, },
	#include "../ops.h"
};

static int
amd64_memargs(int op)
{
	return amd64_op[op].nmem;
}

/* Cproc-Linux patch: -no-sse.  When set, amd64_nosse_init() reserves
 * R11 as an emit-time scratch register (via rglob, like the
 * pre-allocated RBP/RSP) and amd64_abi0() lowers all
 * floating-point IL to integer code: s/d values travel as
 * w/l bit patterns (Ks->Kw, Kd->Kl) and float operations
 * become calls to the zeh_* soft-float helpers (libc
 * softfloat.c), so codegen emits zero SSE/xmm instructions
 * (runs on pre-SSE x86-64 / -mno-sse kernels).  The lowering
 * runs pre-abi1 so abi1 classifies the reclassed values on
 * the integer (GPR) path; a post-scan asserts no float class
 * survived. */
int amd64_nosse;

void
amd64_nosse_init(Target *t)
{
	if (strncmp(t->name, "amd64_", 6) != 0)
		die("-no-sse: target '%s' not supported (amd64 only)", t->name);
	if (t->windows)
		die("-no-sse: amd64_win (windows ABI) not supported, target '%s'", t->name);
	t->rglob |= BIT(R11);
	t->nrglob = 3;
}

/* helper symbol constant: plain SGlo CAddr (emitcon adds
 * T.assym on apple); foreign to the function, never quoted. */
static Ref
nosse_sym(Fn *fn, char *name)
{
	Con c;

	memset(&c, 0, sizeof c);
	c.type = CAddr;
	c.sym.type = SGlo;
	c.sym.id = intern(name);
	return newcon(&c, fn);
}

static int
nosse_recls(int k)
{
	return k == Ks ? Kw : k == Kd ? Kl : k;
}

/* backwards-emit a soft-float libcall (the sysv.c idiom):
 * leave args-then-call in the block by emitting the call
 * first, then its Oarg instructions in reverse order. */
static void
nosse_sfcall(Fn *fn, int rcls, Ref to, char *name,
	Ref a0, int a0cls, Ref a1, int a1cls)
{
	emit(Ocall, rcls, to, nosse_sym(fn, name), R);
	if (a1cls != Kx)
		emit(Oarg, a1cls, R, a1, R);
	emit(Oarg, a0cls, R, a0, R);
}

static void
nosse_transform(Fn *fn)
{
	Blk *b;
	Ins *i;
	Phi *p;
	int t, n;

	/* float constants become plain integer bit patterns:
	 * clear the flt tag (amd64/emit.c dies on flt constants
	 * under -no-sse) and canonicalise s_ patterns to signed
	 * 32-bit range so Kw immediates print in int32 range.
	 * c.bits.s was stored zero-extended by the parser. */
	for (n = 1; n < fn->ncon; n++) {
		Con *c = &fn->con[n];

		if (c->type == CBits && c->flt) {
			if (c->flt == 1) {
				int64_t v = c->bits.i & 0xffffffff;

				if (v & 0x80000000)
					v -= 0x100000000LL;
				c->bits.i = v;
			}
			c->flt = 0;
		}
	}

	/* reclass temps and phis: Ks->Kw, Kd->Kl */
	for (t = Tmp0; t < fn->ntmp; t++)
		fn->tmp[t].cls = nosse_recls(fn->tmp[t].cls);

	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link)
			p->cls = nosse_recls(p->cls);

		curi = &insb[NIns];
		for (i = &b->ins[b->nins]; i != b->ins; ) {
			Ins o = *--i;
			int kc, x;
			char buf[32];

			/* float comparisons: zeh_fcmp{s,d} -> int
			 * in eax (-1/0/1 ordered, 2 unordered),
			 * then an integer cmp against 0 (or 2 for
			 * the ordered/unordered tests). */
			if (iscmp(o.op, &kc, &x)
			&& (kc == Ks || kc == Kd)) {
				/* fgt/fge swap the helper operands and
				 * test for <0/<=0: with the unordered
				 * result 2, a direct >0/>=0 test would
				 * wrongly succeed on NaN inputs. */
				static int icmpop[8] = {
					[0] = Oceqw, /* feq: == 0 */
					[1] = Ocslew, /* fge: swapped <= 0 */
					[2] = Ocsltw, /* fgt: swapped < 0 */
					[3] = Ocslew, /* fle: <= 0 */
					[4] = Ocsltw, /* flt: < 0 */
					[5] = Ocnew, /* fne: != 0 */
					[6] = Ocnew, /* fo: != 2 */
					[7] = Oceqw, /* fuo: == 2 */
				};
				Ref r0, r1;
				int swp = x - NCmpI == Cfge
					|| x - NCmpI == Cfgt;

				sprintf(buf, "zeh_fcmp%c",
					kc == Kd ? 'd' : 's');
				/* backwards: int cmp after call */
				emit(icmpop[x - NCmpI], Kw, o.to,
					r0 = newtmp("nosse", Kw, fn),
					getcon(x - NCmpI >= Cfo ? 2 : 0, fn));
				r1 = swp ? o.arg[0] : o.arg[1];
				nosse_sfcall(fn, Kw, r0, buf,
					swp ? o.arg[1] : o.arg[0],
					nosse_recls(kc), r1,
					nosse_recls(kc));
				continue;
			}
			switch (o.op) {
			default:
				break;
			case Oadd:
			case Osub:
			case Omul:
			case Odiv:
				if (o.cls != Ks && o.cls != Kd)
					break;
				sprintf(buf, "zeh_f%s%c",
					optab[o.op].name,
					o.cls == Kd ? 'd' : 's');
				nosse_sfcall(fn, nosse_recls(o.cls), o.to,
					buf, o.arg[0], nosse_recls(o.cls),
					o.arg[1], nosse_recls(o.cls));
				continue;
			case Oneg:
				if (o.cls != Ks && o.cls != Kd)
					break;
				emit(Oxor, nosse_recls(o.cls), o.to,
					o.arg[0],
					getcon(o.cls == Kd
						? (int64_t)0x8000000000000000ULL
						: (int64_t)-2147483648LL, fn));
				continue;
			case Oexts:
				nosse_sfcall(fn, Kl, o.to, "zeh_fexts",
					o.arg[0], Kw, R, Kx);
				continue;
			case Otruncd:
				nosse_sfcall(fn, Kw, o.to, "zeh_ftruncd",
					o.arg[0], Kl, R, Kx);
				continue;
			case Ostosi:
			case Ostoui:
				sprintf(buf, "zeh_s2%s%d",
					o.op == Ostosi ? "si" : "ui",
					o.cls == Kl ? 64 : 32);
				nosse_sfcall(fn, o.cls, o.to, buf,
					o.arg[0], Kw, R, Kx);
				continue;
			case Odtosi:
			case Odtoui:
				sprintf(buf, "zeh_d2%s%d",
					o.op == Odtosi ? "si" : "ui",
					o.cls == Kl ? 64 : 32);
				nosse_sfcall(fn, o.cls, o.to, buf,
					o.arg[0], Kl, R, Kx);
				continue;
			case Oswtof:
			case Ouwtof:
				sprintf(buf, "zeh_%s32to%c",
					o.op == Oswtof ? "si" : "ui",
					o.cls == Kd ? 'd' : 's');
				nosse_sfcall(fn, nosse_recls(o.cls),
					o.to, buf, o.arg[0], Kw, R, Kx);
				continue;
			case Osltof:
			case Oultof:
				sprintf(buf, "zeh_%s64to%c",
					o.op == Osltof ? "si" : "ui",
					o.cls == Kd ? 'd' : 's');
				nosse_sfcall(fn, nosse_recls(o.cls),
					o.to, buf, o.arg[0], Kl, R, Kx);
				continue;
			}
			/* pass through, reclassed, with the float
			 * store/cast spellings renamed to their
			 * integer counterparts (loads, copies, par,
			 * arg, call and vaarg then flow the GPR
			 * paths in abi1 automatically). */
			{
				Ins ni = o;

				ni.cls = nosse_recls(ni.cls);
				if (ni.op == Ostores)
					ni.op = Ostorew;
				else if (ni.op == Ostored)
					ni.op = Ostorel;
				else if (ni.op == Ocast)
					ni.op = Ocopy;
				emiti(ni);
			}
		}
		idup(b, curi, &insb[NIns] - curi);

		if (b->jmp.type == Jrets)
			b->jmp.type = Jretw;
		else if (b->jmp.type == Jretd)
			b->jmp.type = Jretl;
	}
}

/* post-transform assertion: no float class may survive.
 * Aggregates containing Fs/Fd fields are legal (sysv.c
 * classify() treats them as Kl eightbytes under -no-sse),
 * so the v1 aggregate die is gone. */
static void
nosse_scan(Fn *fn)
{
	Blk *b;
	Ins *i;
	Phi *p;
	int t;

	for (t = Tmp0; t < fn->ntmp; t++)
		if (KBASE(fn->tmp[t].cls) == 1)
			die("%s: floating-point temp survived -no-sse lowering",
				fn->name);
	for (b = fn->start; b; b = b->link) {
		for (p = b->phi; p; p = p->link)
			if (KBASE(p->cls) == 1)
				die("%s: floating-point phi survived -no-sse lowering", fn->name);
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (KBASE(i->cls) == 1
			|| KBASE(argcls(i, 0)) == 1
			|| KBASE(argcls(i, 1)) == 1)
				die("%s: floating-point instruction '%s' survived -no-sse lowering",
					fn->name, optab[i->op].name);
		}
		if (b->jmp.type == Jrets || b->jmp.type == Jretd)
			die("%s: floating-point return survived -no-sse lowering", fn->name);
	}
}

static void
amd64_abi0(Fn *fn)
{
	elimsb(fn);
	if (amd64_nosse) {
		nosse_transform(fn);
		nosse_scan(fn);
	}
}

#define AMD64_COMMON \
	.gpr0 = RAX, \
	.ngpr = NGPR, \
	.fpr0 = XMM0, \
	.nfpr = NFPR, \
	.rglob = BIT(RBP) | BIT(RSP), \
	.nrglob = 2, \
	.memargs = amd64_memargs, \
	.abi0 = amd64_abi0, \
	.isel = amd64_isel, \
	.cansel = 1,

Target T_amd64_sysv = {
	.name = "amd64_sysv",
	.emitfin = elf_emitfin,
	.asloc = ".L",
	.abi1 = amd64_sysv_abi,
	.rsave = amd64_sysv_rsave,
	.nrsave = {NGPS_SYSV, NFPS},
	.retregs = amd64_sysv_retregs,
	.argregs = amd64_sysv_argregs,
	.emitfn = amd64_sysv_emitfn,
	AMD64_COMMON
};

Target T_amd64_apple = {
	.name = "amd64_apple",
	.apple = 1,
	.emitfin = macho_emitfin,
	.asloc = "L",
	.assym = "_",
	.abi1 = amd64_sysv_abi,
	.rsave = amd64_sysv_rsave,
	.nrsave = {NGPS_SYSV, NFPS},
	.retregs = amd64_sysv_retregs,
	.argregs = amd64_sysv_argregs,
	.emitfn = amd64_sysv_emitfn,
	AMD64_COMMON
};

Target T_amd64_win = {
	.name = "amd64_win",
	.windows = 1,
	.emitfin = pe_emitfin,
	.asloc = "L",
	.abi1 = amd64_winabi_abi,
	.rsave = amd64_winabi_rsave,
	.nrsave = {NGPS_WIN, NFPS},
	.retregs = amd64_winabi_retregs,
	.argregs = amd64_winabi_argregs,
	.emitfn = amd64_winabi_emitfn,
	AMD64_COMMON
};
