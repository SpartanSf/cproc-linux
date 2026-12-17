#include "all.h"
#include "../x86asm.h"


typedef struct E E;

struct E {
	FILE *f;
	Fn *fn;
	int fp;
	uint64_t fsz;
	int nclob;
	int flagslive;
};

#define CMP(X) \
	X(Ciule,      "be", "a") \
	X(Ciult,      "b", "ae") \
	X(Cisle,      "le", "g") \
	X(Cislt,      "l", "ge") \
	X(Cisgt,      "g", "le") \
	X(Cisge,      "ge", "l") \
	X(Ciugt,      "a", "be") \
	X(Ciuge,      "ae", "b") \
	X(Cieq,       "z", "nz") \
	X(Cine,       "nz", "z") \
	X(NCmpI+Cfle, "?" , "?") \
	X(NCmpI+Cflt, "?",  "?") \
	X(NCmpI+Cfgt, "a", "be") \
	X(NCmpI+Cfge, "ae", "b") \
	X(NCmpI+Cfo,  "np", "p") \
	X(NCmpI+Cfuo, "p", "np")

enum {
	SLong = 0,
	SWord = 1,
	SShort = 2,
	SByte = 3,

	Ki = -1, /* matches Kw and Kl */
	Ka = -2, /* matches all classes */
};

/* Instruction format strings:
 *
 * if the format string starts with -, the instruction
 * is assumed to be 3-address and is put in 2-address
 * mode using an extra mov if necessary
 *
 * if the format string starts with +, the same as the
 * above applies, but commutativity is also assumed
 *
 * %k  is used to set the class of the instruction,
 *     it'll expand to "l", "q", "ss", "sd", depending
 *     on the instruction class
 * %0  designates the first argument
 * %1  designates the second argument
 * %=  designates the result
 *
 * if %k is not used, a prefix to 0, 1, or = must be
 * added, it can be:
 *   M - memory reference
 *   L - long  (64 bits)
 *   W - word  (32 bits)
 *   H - short (16 bits)
 *   B - byte  (8 bits)
 *   S - single precision float
 *   D - double precision float
 */
static struct {
	short op;
	short cls;
	char *fmt;
} omap[] = {
	{ Oadd,     Ka, "+add%k %1, %=" },
	{ Osub,     Ka, "-sub%k %1, %=" },
	{ Oand,     Ki, "+and%k %1, %=" },
	{ Oor,      Ki, "+or%k %1, %=" },
	{ Orol,     Ki, "-rol%k %B1, %=" },
	{ Oror,     Ki, "-ror%k %B1, %=" },
	{ Oxor,     Ki, "+xor%k %1, %=" },
	{ Osar,     Ki, "-sar%k %B1, %=" },
	{ Oshr,     Ki, "-shr%k %B1, %=" },
	{ Oshl,     Ki, "-shl%k %B1, %=" },
	{ Omul,     Ki, "+imul%k %1, %=" },
	{ Omul,     Ks, "+mulss %1, %=" },
	{ Omul,     Kd, "+mulsd %1, %=" },
	{ Odiv,     Ka, "-div%k %1, %=" },
	/* Cproc-Linux patch: volatile is optimizer-level only;
	 * volatile loads/stores emit the plain mov below. */
	{ Ostorel,  Ka, "movq %L0, %M1" },
	{ Ostorew,  Ka, "movl %W0, %M1" },
	{ Ostoreh,  Ka, "movw %H0, %M1" },
	{ Ostoreb,  Ka, "movb %B0, %M1" },
	{ Ostores,  Ka, "movss %S0, %M1" },
	{ Ostored,  Ka, "movsd %D0, %M1" },
	{ Oload,    Ka, "mov%k %M0, %=" },
	{ Oloadsw,  Kl, "movslq %M0, %L=" },
	{ Oloadsw,  Kw, "movl %M0, %W=" },
	{ Oloaduw,  Ki, "movl %M0, %W=" },
	{ Oloadsh,  Ki, "movsw%k %M0, %=" },
	{ Oloaduh,  Ki, "movzw%k %M0, %=" },
	{ Oloadsb,  Ki, "movsb%k %M0, %=" },
	{ Oloadub,  Ki, "movzb%k %M0, %=" },
	{ Oextsw,   Kl, "movslq %W0, %L=" },
	{ Oextuw,   Kl, "movl %W0, %W=" },
	{ Oextsh,   Ki, "movsw%k %H0, %=" },
	{ Oextuh,   Ki, "movzw%k %H0, %=" },
	{ Oextsb,   Ki, "movsb%k %B0, %=" },
	{ Oextub,   Ki, "movzb%k %B0, %=" },

	{ Oexts,    Kd, "cvtss2sd %0, %=" },
	{ Otruncd,  Ks, "cvtsd2ss %0, %=" },
	{ Ostosi,   Ki, "cvttss2si%k %0, %=" },
	{ Odtosi,   Ki, "cvttsd2si%k %0, %=" },
	{ Oswtof,   Ka, "cvtsi2%k %W0, %=" },
	{ Osltof,   Ka, "cvtsi2%k %L0, %=" },
	{ Ocast,    Ki, "movq %D0, %L=" },
	{ Ocast,    Ka, "movq %L0, %D=" },

	{ Oaddr,    Ki, "lea%k %M0, %=" },
	{ Oswap,    Ki, "xchg%k %0, %1" },
	{ Osign,    Kl, "cqto" },
	{ Osign,    Kw, "cltd" },
	{ Oxdiv,    Ki, "div%k %0" },
	{ Oxidiv,   Ki, "idiv%k %0" },
	{ Oxcmp,    Ks, "ucomiss %S0, %S1" },
	{ Oxcmp,    Kd, "ucomisd %D0, %D1" },
	{ Oxcmp,    Ki, "cmp%k %0, %1" },
	{ Oxtest,   Ki, "test%k %0, %1" },
#define X(c, s, _) \
	{ Oflag+c,  Ki, "set" s " %B=\n\tmovzb%k %B=, %=" },
	CMP(X)
#undef X
	{ Oflagfeq, Ki, "setz %B=\n\tmovzb%k %B=, %=" },
	{ Oflagfne, Ki, "setnz %B=\n\tmovzb%k %B=, %=" },
	/* cproc-linux native inline-asm ops */
	{ Oaddmb,   Ka, "addb %B0, %M1" },
	{ Oaddmw,   Ka, "addw %H0, %M1" },
	{ Oaddml,   Ka, "addl %W0, %M1" },
	{ Oaddmq,   Ka, "addq %L0, %M1" },
	{ Osubmb,   Ka, "subb %B0, %M1" },
	{ Osubmw,   Ka, "subw %H0, %M1" },
	{ Osubml,   Ka, "subl %W0, %M1" },
	{ Osubmq,   Ka, "subq %L0, %M1" },
	{ Oandmb,   Ka, "andb %B0, %M1" },
	{ Oandmw,   Ka, "andw %H0, %M1" },
	{ Oandml,   Ka, "andl %W0, %M1" },
	{ Oandmq,   Ka, "andq %L0, %M1" },
	{ Oormb,    Ka, "orb %B0, %M1" },
	{ Oormw,    Ka, "orw %H0, %M1" },
	{ Oorml,    Ka, "orl %W0, %M1" },
	{ Oormq,    Ka, "orq %L0, %M1" },
	{ Oxormb,   Ka, "xorb %B0, %M1" },
	{ Oxormw,   Ka, "xorw %H0, %M1" },
	{ Oxorml,   Ka, "xorl %W0, %M1" },
	{ Oxormq,   Ka, "xorq %L0, %M1" },
	{ Obtsmq,   Ka, "btsq %L0, %M1" },
	{ Obtrmq,   Ka, "btrq %L0, %M1" },
	{ Obtcmq,   Ka, "btcq %L0, %M1" },
	{ Ocli,     Ka, "cli" },
	{ Osti,     Ka, "sti" },
	{ Ohalt,    Ka, "hlt" },
	{ Oxaddb,   Ka, "xaddb %B0, %M1\n\tmovb %B0, %B=" },
	{ Oxaddw,   Ka, "xaddw %H0, %M1\n\tmovw %H0, %H=" },
	{ Oxaddl,   Ka, "xaddl %W0, %M1\n\tmovl %W0, %W=" },
	{ Oxaddq,   Ka, "xaddq %L0, %M1\n\tmovq %L0, %=" },
	{ Oxchgb,   Ka, "xchgb %B0, %M1\n\tmovb %B0, %B=" },
	{ Oxchgw,   Ka, "xchgw %H0, %M1\n\tmovw %H0, %H=" },
	{ Oxchgl,   Ka, "xchgl %W0, %M1\n\tmovl %W0, %W=" },
	{ Oxchgq,   Ka, "xchgq %L0, %M1\n\tmovq %L0, %=" },
	{ Ocmpxchgb,Ka, "cmpxchgb %B0, %M1" },
	{ Ocmpxchgw,Ka, "cmpxchgw %H0, %M1" },
	{ Ocmpxchgl,Ka, "cmpxchgl %W0, %M1" },
	{ Ocmpxchgq,Ka, "cmpxchgq %L0, %M1" },
	{ Obtsq,    Ka, "btsq %L0, %M1\n\tsetc %B=\n\tmovzbl %B=, %W=" },
	{ Obtrq,    Ka, "btrq %L0, %M1\n\tsetc %B=\n\tmovzbl %B=, %W=" },
	{ Obtcq,    Ka, "btcq %L0, %M1\n\tsetc %B=\n\tmovzbl %B=, %W=" },
	{ Obtq,     Ka, "btq %L0, %M1\n\tsetc %B=\n\tmovzbl %B=, %W=" },
	{ Onospecmask, Ki, "cmp%k %1, %0\n\tsbb%k %=, %=" },
	{ Oretaddr,  Ka, "movq 8(%%rbp), %L=" },
	{ Oframeaddr,Ka, "movq %%rbp, %L=" },
	{ Ogetrsp,   Ka, "movq %%rsp, %L=" },
	{ Oflagsread,Ka, "pushfq\n\tpopq %L=" },
	{ NOp, 0, 0 }
};

static char cmov[][2][16] = {
#define X(c, s0, s1) \
	[c] = { \
		"cmov" s0 " %0, %=", \
		"cmov" s1 " %1, %=", \
	},
	CMP(X)
#undef X
};

static char *rname[][4] = {
	[RAX] = {"rax", "eax", "ax", "al"},
	[RBX] = {"rbx", "ebx", "bx", "bl"},
	[RCX] = {"rcx", "ecx", "cx", "cl"},
	[RDX] = {"rdx", "edx", "dx", "dl"},
	[RSI] = {"rsi", "esi", "si", "sil"},
	[RDI] = {"rdi", "edi", "di", "dil"},
	[RBP] = {"rbp", "ebp", "bp", "bpl"},
	[RSP] = {"rsp", "esp", "sp", "spl"},
	[R8 ] = {"r8" , "r8d", "r8w", "r8b"},
	[R9 ] = {"r9" , "r9d", "r9w", "r9b"},
	[R10] = {"r10", "r10d", "r10w", "r10b"},
	[R11] = {"r11", "r11d", "r11w", "r11b"},
	[R12] = {"r12", "r12d", "r12w", "r12b"},
	[R13] = {"r13", "r13d", "r13w", "r13b"},
	[R14] = {"r14", "r14d", "r14w", "r14b"},
	[R15] = {"r15", "r15d", "r15w", "r15b"},
};


static int
slot(Ref r, E *e)
{
	int s;

	s = rsval(r);
	assert(s <= e->fn->slot);
	/* specific to NAlign == 3 */
	if (s < 0) {
		if (e->fp == RSP)
			return 4*-s - 8 + e->fsz + e->nclob*8;
		else
			return 4*-s;
	}
	else if (e->fp == RSP)
		return 4*s + e->nclob*8;
	else if (e->fn->vararg) {
		if (T.windows)
			return -4 * (e->fn->slot - s);
		else
			return -176 + -4 * (e->fn->slot - s);
	} else
		return -4 * (e->fn->slot - s);
}

extern int qbe_kernel_cmodel;
static char *regtoa(int reg, int sz);

static void
emit_kernel_addr(Con *con, int toreg, E *e)
{
	char *l, *p;

	l = str(con->sym.id);
	p = l[0] == '"' ? "" : T.assym;
	/* Use a RIP-relative lea for ordinary symbol references so that
	 * early boot code running relocated at a physical address (e.g.
	 * startup_64_setup_gdt_idt / RIP_REL_REF) gets a relocated address.
	 * Huge folded addends (e.g. &sym - __START_KERNEL_map from __pa())
	 * cannot be encoded as a PC32 displacement; keep the absolute 64-bit
	 * relocation for those. */
	if (con->bits.i > 0x40000000LL || con->bits.i < -0x40000000LL) {
		fprintf(e->f, "\tmovabsq $%s%s%+" PRId64 ", %%%s\n",
			p, l, (int64_t)con->bits.i,
			regtoa(toreg, SLong));
	} else {
		fprintf(e->f, "\tleaq %s%s", p, l);
		if (con->bits.i)
			fprintf(e->f, "%+" PRId64, (int64_t)con->bits.i);
		fprintf(e->f, "(%%rip), %%%s\n", regtoa(toreg, SLong));
	}
}

static void
emitcon(Con *con, E *e)
{
	char *p, *l;

	switch (con->type) {
	case CAddr:
		l = str(con->sym.id);
		p = l[0] == '"' ? "" : T.assym;
		if (con->sym.type == SThr) {
			assert(!T.apple);
			fprintf(e->f, "%%fs:%s%s@tpoff", p, l);
		} else {
			assert((con->sym.type & ~SExt) == SGlo);
			fprintf(e->f, "%s%s", p, l);
		}
		if (con->bits.i)
			fprintf(e->f, "%+"PRId64, con->bits.i);
		break;
	case CBits:
		fprintf(e->f, "%"PRId64, con->bits.i);
		break;
	default:
		die("unreachable");
	}
}

static char *
regtoa(int reg, int sz)
{
	static char buf[6];

	assert(reg <= XMM15);
	if (reg >= XMM0) {
		sprintf(buf, "xmm%d", reg-XMM0);
		return buf;
	} else
		return rname[reg][sz];
}

static Ref
getarg(char c, Ins *i)
{
	switch (c) {
	case '0':
		return i->arg[0];
	case '1':
		return i->arg[1];
	case '=':
		return i->to;
	default:
		die("invalid arg letter %c", c);
	}
}

/* spilled temps (slots) and folded addresses (Mem) are
 * memory operands; x86 has no mem-mem encoding for
 * xchg or test, so the Oswap and Oxtest cases below
 * route mem-mem operands through a scratch register */
static int
ismemop(Ref r)
{
	return rtype(r) == RSlot || rtype(r) == RMem;
}

/* pick a scratch register that is not the base or index
 * register of either memory operand (those are read by
 * every xchg in the swap sequence, so the scratch must
 * not clobber them) */
static int
pickscratch(E *e, Ref a, Ref b)
{
	static int cand[] = { R10, R11, RAX, RCX, RDX, R8, R9, RSI, RDI };
	Ref ms[2];
	int i, j, reg;

	ms[0] = a; ms[1] = b;
	for (i=0; i<9; i++) {
		reg = cand[i];
		for (j=0; j<2; j++) {
			Mem *m;
			if (rtype(ms[j]) != RMem)
				continue;
			m = &e->fn->mem[ms[j].val];
			if ((isreg(m->base) && m->base.val == reg)
			|| (isreg(m->index) && m->index.val == reg))
				break;
		}
		if (j == 2)
			return reg;
	}
	die("amd64 emit: no scratch register");
	return RAX;
}

static void emitins(Ins, E *);

static void
emitcopy(Ref r1, Ref r2, int k, E *e)
{
	Ins icp;

	icp.op = Ocopy;
	icp.arg[0] = r2;
	icp.to = r1;
	icp.cls = k;
	icp.arg[1] = R; /* Cproc-Linux: defined for the -no-sse scan in emitins */
	emitins(icp, e);
}

static void
emitf(char *s, Ins *i, E *e)
{
	static char clstoa[][3] = {"l", "q", "ss", "sd"};
	char c;
	int sz;
	Ref ref;
	Mem *m;
	Con off;

	switch (*s) {
	case '+':
		if (req(i->arg[1], i->to)) {
			ref = i->arg[0];
			i->arg[0] = i->arg[1];
			i->arg[1] = ref;
		}
		/* fall through */
	case '-':
		assert((!req(i->arg[1], i->to) || req(i->arg[0], i->to)) &&
			"cannot convert to 2-address");
		emitcopy(i->to, i->arg[0], i->cls, e);
		s++;
		break;
	}

	fputc('\t', e->f);
Next:
	while ((c = *s++) != '%')
		if (!c) {
			fputc('\n', e->f);
			return;
		} else
			fputc(c, e->f);
	switch ((c = *s++)) {
	case '%':
		fputc('%', e->f);
		break;
	case 'k':
		fputs(clstoa[i->cls], e->f);
		break;
	case '0':
	case '1':
	case '=':
		sz = KWIDE(i->cls) ? SLong : SWord;
		s--;
		goto Ref;
	case 'D':
	case 'S':
		sz = SLong; /* does not matter for floats */
	Ref:
		c = *s++;
		ref = getarg(c, i);
		switch (rtype(ref)) {
		case RTmp:
			assert(isreg(ref));
			fprintf(e->f, "%%%s", regtoa(ref.val, sz));
			break;
		case RSlot:
			fprintf(e->f, "%d(%%%s)",
				slot(ref, e),
				regtoa(e->fp, SLong)
			);
			break;
		case RMem:
		Mem:
			m = &e->fn->mem[ref.val];
			if (rtype(m->base) == RSlot) {
				off.type = CBits;
				off.bits.i = slot(m->base, e);
				addcon(&m->offset, &off, 1);
				m->base = TMP(e->fp);
			}
			if (m->offset.type != CUndef)
				emitcon(&m->offset, e);
			fputc('(', e->f);
			if (!req(m->base, R))
				fprintf(e->f, "%%%s",
					regtoa(m->base.val, SLong)
				);
			else if (m->offset.type == CAddr)
				fprintf(e->f, "%%rip");
			if (!req(m->index, R))
				fprintf(e->f, ", %%%s, %d",
					regtoa(m->index.val, SLong),
					m->scale
				);
			fputc(')', e->f);
			break;
		case RCon:
			fputc('$', e->f);
			emitcon(&e->fn->con[ref.val], e);
			break;
		default:
			die("unreachable");
		}
		break;
	case 'L':
		sz = SLong;
		goto Ref;
	case 'W':
		sz = SWord;
		goto Ref;
	case 'H':
		sz = SShort;
		goto Ref;
	case 'B':
		sz = SByte;
		goto Ref;
	case 'M':
		c = *s++;
		ref = getarg(c, i);
		switch (rtype(ref)) {
		case RMem:
			goto Mem;
		case RSlot:
			fprintf(e->f, "%d(%%%s)",
				slot(ref, e),
				regtoa(e->fp, SLong)
			);
			break;
		case RCon:
			off = e->fn->con[ref.val];
			emitcon(&off, e);
			if (off.type == CAddr)
			if (off.sym.type != SThr)
				fprintf(e->f, "(%%rip)");
			break;
		case RTmp:
			assert(isreg(ref));
			fprintf(e->f, "(%%%s)", regtoa(ref.val, SLong));
			break;
		default:
			die("unreachable");
		}
		break;
	default:
		die("invalid format specifier %%%c", c);
	}
	goto Next;
}

static bits negmask[4] = {
	[Ks] = 0x80000000,
	[Kd] = 0x8000000000000000,
};

static void
emitins(Ins i, E *e)
{
	Ref r;
	int64_t val;
	int o, t0;
	Ins ineg;
	Con *con;
	char *sym;

	/* Cproc-Linux patch: -no-sse belt-and-braces.  The abi0 scan
	 * in targ.c already rejects float IL; this catches any
	 * SSE/xmm use materialized later (internal copies, the
	 * float Odiv/Oswap xmm15 dances, float constants)
	 * before it can reach the output.  The reserved R11
	 * scratch (TMP(R11) below) is a GPR, never XMM, so it
	 * passes here. */
	if (amd64_nosse) {
		int a;
		Ref rr[3];

		if (KBASE(i.cls) == 1)
			die("%s: floating-point instruction '%s' not allowed with -no-sse",
				e->fn->name, optab[i.op].name);
		rr[0] = i.to;
		rr[1] = i.arg[0];
		rr[2] = i.arg[1];
		for (a = 0; a < 3; a++) {
			Mem *m;

			if (isreg(rr[a]) && rr[a].val >= XMM0)
				die("%s: SSE register in instruction '%s' not allowed with -no-sse",
					e->fn->name, optab[i.op].name);
			if (rtype(rr[a]) == RCon
			&& e->fn->con[rr[a].val].flt)
				die("%s: floating-point constant in instruction '%s' not allowed with -no-sse",
					e->fn->name, optab[i.op].name);
			if (rtype(rr[a]) == RMem) {
				m = &e->fn->mem[rr[a].val];
				if ((isreg(m->base) && m->base.val >= XMM0)
				|| (isreg(m->index) && m->index.val >= XMM0))
					die("%s: SSE register in instruction '%s' not allowed with -no-sse",
						e->fn->name, optab[i.op].name);
			}
		}
	}

	/* If a two-address ALU op takes a memory source whose base or
	 * index is the destination register, loading arg0 into the
	 * destination first would clobber the address.  Load the memory
	 * source into the destination first, then apply the (commuted)
	 * operation to arg0.  This needs no scratch register and so
	 * applies to all amd64 targets, not only -no-sse. */
	if ((i.op == Oadd || i.op == Osub || i.op == Oand || i.op == Oor
	|| i.op == Oxor || i.op == Omul)
	&& KBASE(i.cls) == 0
	&& isreg(i.to) && rtype(i.arg[1]) == RMem
	&& !req(i.arg[0], i.to)) {
		Mem *m = &e->fn->mem[i.arg[1].val];
		if ((isreg(m->base) && m->base.val == i.to.val)
		|| (isreg(m->index) && m->index.val == i.to.val)) {
			Ins j = i;
			j.arg[0] = i.arg[1];
			emitf("mov%k %0, %=", &j, e);
			if (i.op == Osub) {
				/* to = -mem; add arg0, to */
				emitf("neg%k %=", &i, e);
				i.op = Oadd;
			} else if (i.op == Omul && rtype(i.arg[0]) == RCon) {
				i.arg[1] = i.to;
				emitf("imul%k %0, %1, %=", &i, e);
				return;
			}
			i.arg[1] = i.to;
			goto Table;
		}
	}
	switch (i.op) {
	default:
		if (isxsel(i.op))
			goto case_Oxsel;
	Table:
		/* most instructions are just pulled out of
		 * the table omap[], some special cases are
		 * detailed below */
		for (o=0;; o++) {
			/* this linear search should really be a binary
			 * search */
			if (omap[o].op == NOp)
				die("no match for %s(%c)",
					optab[i.op].name, "wlsd"[i.cls]);
			if (omap[o].op == i.op)
			if (omap[o].cls == i.cls
			|| (omap[o].cls == Ki && KBASE(i.cls) == 0)
			|| (omap[o].cls == Ka))
				break;
		}
		emitf(omap[o].fmt, &i, e);
		break;
	case Onop:
		/* just do nothing for nops, they are inserted
		 * by some passes */
		break;
	case Odefreg:
		/* internal liveness-only definition marker, emits no code */
		break;
	case Ousereg:
		/* internal liveness-only physical-register use marker */
		break;
	case Ounop: {
		static const char *const crs[] = {
			[0] = "cr0", [2] = "cr2", [3] = "cr3",
			[4] = "cr4", [8] = "cr8",
		};
		static const char *const segs[] = {
			[XSEG_DS] = "ds", [XSEG_ES] = "es",
			[XSEG_FS] = "fs", [XSEG_GS] = "gs",
			[XSEG_SS] = "ss", [XSEG_CS] = "cs",
		};
		int64_t sel = 0;
		char fmt[64];

		if (rtype(i.arg[0]) == RCon && e->fn->con[i.arg[0].val].type == CBits)
			sel = e->fn->con[i.arg[0].val].bits.i;
		if (sel == XU_BSR32) emitf("bsrl %W1, %W=", &i, e);
		else if (sel == XU_BSR64) emitf("bsrq %L1, %L=", &i, e);
		else if (sel == XU_BSF32) emitf("bsfl %W1, %W=", &i, e);
		else if (sel == XU_BSF64) emitf("bsfq %L1, %L=", &i, e);
		else if (sel == XU_TZCNT32) emitf("rep; bsfl %W1, %W=", &i, e);
		else if (sel == XU_TZCNT64) emitf("rep; bsfq %L1, %L=", &i, e);
		else if (sel == XU_POPCNT32) emitf("popcntl %W1, %W=", &i, e);
		else if (sel == XU_POPCNT64) emitf("popcntq %L1, %L=", &i, e);
		else if (sel == XU_RDFSBASE) emitf("rdfsbase %L=", &i, e);
		else if (sel == XU_RDGSBASE) emitf("rdgsbase %L=", &i, e);
		else if (sel >= XU_READCR_BASE && sel < XU_READCR_BASE + 16) {
			int n = (int)(sel - XU_READCR_BASE);
			if (n >= 0 && n < (int)(sizeof crs / sizeof crs[0]) && crs[n]) {
				snprintf(fmt, sizeof fmt, "movq %%%%%s, %%L=", crs[n]);
				emitf(fmt, &i, e);
			} else
				die("invalid readcr selector");
		} else if (sel >= XU_READDB_BASE && sel < XU_READDB_BASE + 8) {
			int n = (int)(sel - XU_READDB_BASE);
			snprintf(fmt, sizeof fmt, "movq %%%%db%d, %%L=", n);
			emitf(fmt, &i, e);
		} else if (sel >= XU_READSEG_BASE && sel <= XU_READSEG_LAST) {
			int n = (int)(sel - XU_READSEG_BASE);
			snprintf(fmt, sizeof fmt, "movl %%%%%s, %%W=", segs[n]);
			emitf(fmt, &i, e);
		} else
			die("invalid unop selector %" PRId64, sel);
		break;
	}
	case Ovop1: {
		static const char *const crs[] = {
			[0] = "cr0", [2] = "cr2", [3] = "cr3",
			[4] = "cr4", [8] = "cr8",
		};
		static const char *const segs[] = {
			[XSEG_DS] = "ds", [XSEG_ES] = "es",
			[XSEG_FS] = "fs", [XSEG_GS] = "gs",
			[XSEG_SS] = "ss", [XSEG_CS] = "cs",
		};
		int64_t sel = 0;
		char fmt[64];

		if (rtype(i.arg[0]) == RCon && e->fn->con[i.arg[0].val].type == CBits)
			sel = e->fn->con[i.arg[0].val].bits.i;
		if (sel == XV_PAUSE) emitf("pause", &i, e);
		else if (sel == XV_MFENCE) emitf("mfence", &i, e);
		else if (sel == XV_LFENCE) emitf("lfence", &i, e);
		else if (sel == XV_SFENCE) emitf("sfence", &i, e);
		else if (sel == XV_SWAPGS) emitf("swapgs", &i, e);
		else if (sel == XV_WBINVD) emitf("wbinvd", &i, e);
		else if (sel == XV_NOP) emitf("nop", &i, e);
		else if (sel == XV_WRFSBASE) emitf("wrfsbase %L1", &i, e);
		else if (sel == XV_WRGSBASE) emitf("wrgsbase %L1", &i, e);
		else if (sel >= XV_WRITECR_BASE && sel < XV_WRITECR_BASE + 16) {
			int n = (int)(sel - XV_WRITECR_BASE);
			if (n >= 0 && n < (int)(sizeof crs / sizeof crs[0]) && crs[n]) {
				snprintf(fmt, sizeof fmt, "movq %%L1, %%%%%s", crs[n]);
				emitf(fmt, &i, e);
			} else
				die("invalid writecr selector");
		} else if (sel >= XV_WRITEDB_BASE && sel < XV_WRITEDB_BASE + 8) {
			int n = (int)(sel - XV_WRITEDB_BASE);
			snprintf(fmt, sizeof fmt, "movq %%L1, %%%%db%d", n);
			emitf(fmt, &i, e);
		} else if (sel >= XV_WRITESEG_BASE && sel <= XV_WRITESEG_LAST) {
			int n = (int)(sel - XV_WRITESEG_BASE);
			snprintf(fmt, sizeof fmt, "movw %%H1, %%%%%s", segs[n]);
			emitf(fmt, &i, e);
		} else if (sel == XV_LOADSEGFS) {
			static uint lsegseq;
			uint id = ++lsegseq;
			fprintf(e->f, ".Lcproclsegfs%u_1:\n", id);
			emitf("movw %H1, %%fs", &i, e);
			fprintf(e->f, ".Lcproclsegfs%u_2:\n", id);
			fprintf(e->f,
				"\t.pushsection \"__ex_table\",\"a\"\n"
				"\t.balign 4\n"
				"\t.long .Lcproclsegfs%u_1 - .\n"
				"\t.long .Lcproclsegfs%u_2 - .\n"
				"\t.long 5\n"
				"\t.popsection\n", id, id);
		} else if (sel == XV_INVLPG) {
			emitf("invlpg (%L1)", &i, e);
		} else if (sel == XV_CLFLUSH) {
			emitf("clflush (%L1)", &i, e);
		} else if (sel == XV_SGDT) {
			emitf("sgdt (%L1)", &i, e);
		} else if (sel == XV_SIDT) {
			emitf("sidt (%L1)", &i, e);
		} else if (sel == XV_LGDT) {
			emitf("lgdt (%L1)", &i, e);
		} else if (sel == XV_LIDT) {
			emitf("lidt (%L1)", &i, e);
		} else if (sel == XV_FXSAVEQ) {
			emitf("fxsaveq (%L1)", &i, e);
		} else if (sel == XV_LDMXCSR) {
			emitf("ldmxcsr (%L1)", &i, e);
		} else if (sel == XV_FNINIT) {
			emitf("fninit", &i, e);
		} else if (sel >= XV_OUTB_IMM_BASE && sel <= XV_OUTB_IMM_LAST) {
			fprintf(e->f, "\toutb %%al, $%d\n", (int)(sel & 0xff));
		} else
			die("invalid vop1 selector %" PRId64, sel);
		break;
	}
	case Orealign: {
		int64_t n = 0;
		if (rtype(i.arg[0]) == RCon && e->fn->con[i.arg[0].val].type == CBits)
			n = e->fn->con[i.arg[0].val].bits.i;
		fprintf(e->f, "\t.p2align %d\n", (int)n);
		break;
	}
	case Orawhweight32:
	case Orawhweight64: {
		int is64 = i.op == Orawhweight64;
		fprintf(e->f,
			"# ALT: oldinstr\n"
			"771:\n\tcall __sw_hweight%d\n"
			"772:\n"
			"# ALT: padding\n"
			".skip -((((775f-774f)-(772b-771b)) > 0) * ((775f-774f)-(772b-771b))),0x90\n"
			"773:\n"
			".pushsection .altinstructions,\"a\"\n"
			" .long 771b - .\n"
			" .long 774f - .\n"
			" .4byte %d\n"
			" .byte 773b-771b\n"
			" .byte 775f-774f\n"
			".popsection\n"
			".pushsection .altinstr_replacement, \"ax\"\n"
			"# ALT: replacement\n"
			"774:\n\t%s\n"
			"775:\n"
			".popsection\n",
			is64 ? 64 : 32, 4 * 32 + 23,
			is64 ? "popcntq %rdi, %rax" : "popcntl %edi, %eax");
		break;
	}
	case Orawusermovs:
		fprintf(e->f,
			"1:\n"
			"# ALT: oldinstr\n"
			"771:\n"
			"\trep movsb\n"
			"772:\n"
			"# ALT: padding\n"
			".skip -((((775f-774f)-(772b-771b)) > 0) * ((775f-774f)-(772b-771b))),0x90\n"
			"773:\n"
			"\t.pushsection .altinstructions,\"a\"\n"
			"\t.long 771b - .\n"
			"\t.long 774f - .\n"
			"\t.4byte %u\n"
			"\t.byte 773b-771b\n"
			"\t.byte 775f-774f\n"
			"\t.popsection\n"
			"\t.pushsection .altinstr_replacement, \"ax\"\n"
			"# ALT: replacement\n"
			"774:\n"
			"\tcall rep_movs_alternative\n"
			"775:\n"
			"\t.popsection\n"
			"2:\n"
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long 1b - .\n"
			"\t.long 2b - .\n"
			"\t.long 3\n"
			"\t.popsection\n",
			(1u << 16) | (18u * 32u + 4u));
		break;
	case Orawuserstos:
		fprintf(e->f,
			"1:\n"
			"# ALT: oldinstr\n"
			"771:\n"
			"\trep stosb\n"
			"772:\n"
			"# ALT: padding\n"
			".skip -((((775f-774f)-(772b-771b)) > 0) * ((775f-774f)-(772b-771b))),0x90\n"
			"773:\n"
			"\t.pushsection .altinstructions,\"a\"\n"
			"\t.long 771b - .\n"
			"\t.long 774f - .\n"
			"\t.4byte %u\n"
			"\t.byte 773b-771b\n"
			"\t.byte 775f-774f\n"
			"\t.popsection\n"
			"\t.pushsection .altinstr_replacement, \"ax\"\n"
			"# ALT: replacement\n"
			"774:\n"
			"\tcall rep_stos_alternative\n"
			"775:\n"
			"\t.popsection\n"
			"2:\n"
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long 1b - .\n"
			"\t.long 2b - .\n"
			"\t.long 3\n"
			"\t.popsection\n",
			(1u << 16) | (12u * 32u + 11u));
		break;
	case Orawrepstosw:
		fprintf(e->f, "\trep stosw\n");
		break;
	case Orawrepstosl:
		fprintf(e->f, "\trep stosl\n");
		break;
	case Orawrepstosq:
		fprintf(e->f, "\trep stosq\n");
		break;
	case Orawloadseg: {
		static const char *const segs[] = {
			[XSEG_DS] = "ds", [XSEG_ES] = "es",
			[XSEG_FS] = "fs", [XSEG_GS] = "gs",
			[XSEG_SS] = "ss", [XSEG_CS] = "cs",
		};
		static uint lsegseq;
		uint id = ++lsegseq;
		int64_t sel = 0;
		int sn;

		if (rtype(i.arg[0]) == RCon && e->fn->con[i.arg[0].val].type == CBits)
			sel = e->fn->con[i.arg[0].val].bits.i;
		if (sel < 0 || sel > XSEG_CS)
			die("invalid loadseg selector");
		sn = (int)sel;
		fprintf(e->f,
			".Lcprocrawlsg%u_1:\n\tmovl %%eax, %%%s\n"
			".Lcprocrawlsg%u_2:\n", id, segs[sn], id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcprocrawlsg%u_1 - .\n"
			"\t.long .Lcprocrawlsg%u_1 - .\n"
			"\t.long 17\n"
			"\t.popsection\n", id, id);
		break;
	}
	case Orawlkgs: {
		static uint lkgsseq;
		uint id = ++lkgsseq;

		fprintf(e->f,
			".Lcprocrawlkgs%u_1:\n"
			"\t.byte 0xf2,0x0f,0x00,0xf7\n"
			".Lcprocrawlkgs%u_2:\n", id, id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcprocrawlkgs%u_1 - .\n"
			"\t.long .Lcprocrawlkgs%u_1 - .\n"
			"\t.long %d\n"
			"\t.popsection\n", id, id, 17 + (7 << 8));
		break;
	}
	case Orawrdpmc:
		fprintf(e->f, "\trdpmc\n");
		break;
	case Orawdmsr: {
		static uint msrseq;
		uint id = ++msrseq;

		fprintf(e->f, ".Lcprocrdmsr%u_1:\n\trdmsr\n.Lcprocrdmsr%u_2:\n",
			id, id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcprocrdmsr%u_1 - .\n"
			"\t.long .Lcprocrdmsr%u_2 - .\n"
			"\t.long 9\n"
			"\t.popsection\n", id, id);
		break;
	}
	case Orawwrmsr: {
		static uint msrseq;
		uint id = ++msrseq;

		fprintf(e->f, ".Lcprocwrmsr%u_1:\n\twrmsr\n.Lcprocwrmsr%u_2:\n",
			id, id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcprocwrmsr%u_1 - .\n"
			"\t.long .Lcprocwrmsr%u_2 - .\n"
			"\t.long 8\n"
			"\t.popsection\n", id, id);
		break;
	}
	case Orawsrdmsr: {
		static uint msrseq;
		uint id = ++msrseq;

		fprintf(e->f, ".Lcprocsrdmsr%u_1:\n\trdmsr\n\txorl %%esi, %%esi\n"
			".Lcprocsrdmsr%u_2:\n", id, id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcprocsrdmsr%u_1 - .\n"
			"\t.long .Lcprocsrdmsr%u_2 - .\n"
			"\t.long %d\n"
			"\t.popsection\n", id, id, 11 + (6 << 8));
		break;
	}
	case Orawwrmsrplain:
		fprintf(e->f, "\twrmsr\n");
		break;
	case Orawswrmsr: {
		static uint msrseq;
		uint id = ++msrseq;

		fprintf(e->f, ".Lcprocswrmsr%u_1:\n\twrmsr\n\txorl %%eax, %%eax\n"
			".Lcprocswrmsr%u_2:\n", id, id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcprocswrmsr%u_1 - .\n"
			"\t.long .Lcprocswrmsr%u_2 - .\n"
			"\t.long %d\n"
			"\t.popsection\n", id, id, 10);
		break;
	}
	case Orawbsriw:
		emitf("bsrl %W0, %%eax", &i, e);
		break;
	case Orawbsril:
		emitf("bsrq %L0, %%rax", &i, e);
		break;
	case Orawbsfiw:
		emitf("bsfl %W0, %%eax", &i, e);
		break;
	case Orawbsfil:
		emitf("bsfq %L0, %%rax", &i, e);
		break;
	case Orawcpuid:
		fprintf(e->f, "\tcpuid\n");
		break;
	case Orawrdtsc:
		fprintf(e->f, "\trdtsc\n");
		break;
	case Orawrdtscordered:
		fprintf(e->f,
			"# ALT: oldinstr\n"
			"771:\n\t"
			"# ALT: oldinstr\n"
			"771:\n\t"
			"rdtsc\n"
			"772:\n"
			"# ALT: padding\n"
			".skip -(((775f-774f)-(772b-771b)) > 0) * ((775f-774f)-(772b-771b)),0x90\n"
			"773:\n"
			".pushsection .altinstructions,\"a\"\n"
			" .long 771b - .\n"
			" .long 774f - .\n"
			" .4byte (20*32+ 2)\n"
			" .byte 773b-771b\n"
			" .byte 775f-774f\n"
			".popsection\n"
			".pushsection .altinstr_replacement, \"ax\"\n"
			"# ALT: replacement\n"
			"774:\n"
			"\tlfence; rdtsc\n"
			"775:\n"
			".popsection\n"
			"772:\n"
			"# ALT: padding\n"
			".skip -(((775f-774f)-(772b-771b)) > 0) * ((775f-774f)-(772b-771b)),0x90\n"
			"773:\n"
			".pushsection .altinstructions,\"a\"\n"
			" .long 771b - .\n"
			" .long 774f - .\n"
			" .4byte ( 1*32+27)\n"
			" .byte 773b-771b\n"
			" .byte 775f-774f\n"
			".popsection\n"
			".pushsection .altinstr_replacement, \"ax\"\n"
			"# ALT: replacement\n"
			"774:\n"
			"\trdtscp\n"
			"775:\n"
			".popsection\n");
		break;
	case Orawxgetbv:
		fprintf(e->f, "\txgetbv\n");
		break;
	case Oportinb:
	case Oportinw:
	case Oportinl: {
		int w = i.op == Oportinb ? 1 : i.op == Oportinw ? 2 : 4;
		int imm = -1;

		if (rtype(i.arg[0]) == RCon && e->fn->con[i.arg[0].val].type == CBits) {
			int64_t v = e->fn->con[i.arg[0].val].bits.i;
			if (v >= 0 && v <= 255)
				imm = (int)v;
		}
		if (imm >= 0) {
			if (w == 1)
				fprintf(e->f, "\tinb $%d, %%al\n\tmovzbl %%al, %%eax\n", imm);
			else if (w == 2)
				fprintf(e->f, "\tinw $%d, %%ax\n\tmovzwl %%ax, %%eax\n", imm);
			else
				fprintf(e->f, "\tinl $%d, %%eax\n", imm);
		} else {
			if (w == 1)
				fprintf(e->f, "\tinb %%dx, %%al\n\tmovzbl %%al, %%eax\n");
			else if (w == 2)
				fprintf(e->f, "\tinw %%dx, %%ax\n\tmovzwl %%ax, %%eax\n");
			else
				fprintf(e->f, "\tinl %%dx, %%eax\n");
		}
		break;
	}
	case Oportoutb:
	case Oportoutw:
	case Oportoutl: {
		int w = i.op == Oportoutb ? 1 : i.op == Oportoutw ? 2 : 4;
		int imm = -1;

		if (rtype(i.arg[1]) == RCon && e->fn->con[i.arg[1].val].type == CBits) {
			int64_t v = e->fn->con[i.arg[1].val].bits.i;
			if (v >= 0 && v <= 255)
				imm = (int)v;
		}
		if (w == 1)
			fprintf(e->f, "\toutb %%al, ");
		else if (w == 2)
			fprintf(e->f, "\toutw %%ax, ");
		else
			fprintf(e->f, "\toutl %%eax, ");
		if (imm >= 0)
			fprintf(e->f, "$%d\n", imm);
		else
			fprintf(e->f, "(%%dx)\n");
		break;
	}
	case Oalt0: {
		int64_t pk = 0, bytes = 0;
		uint32_t feature;
		int len, k;

		if (rtype(i.arg[0]) == RCon && e->fn->con[i.arg[0].val].type == CBits)
			pk = e->fn->con[i.arg[0].val].bits.i;
		if (rtype(i.arg[1]) == RCon && e->fn->con[i.arg[1].val].type == CBits)
			bytes = e->fn->con[i.arg[1].val].bits.i;
		feature = (uint32_t)pk;
		len = (int)((pk >> 32) & 0xff);
		fprintf(e->f,
			"# ALT: oldinstr\n"
			"771:\n\t\n"
			"772:\n"
			"# ALT: padding\n"
			".skip -((((775f-774f)-(772b-771b)) > 0) * ((775f-774f)-(772b-771b))),0x90\n"
			"773:\n"
			".pushsection .altinstructions,\"a\"\n"
			" .long 771b - .\n"
			" .long 774f - .\n"
			" .4byte %u\n"
			" .byte 773b-771b\n"
			" .byte 775f-774f\n"
			".popsection\n"
			".pushsection .altinstr_replacement, \"ax\"\n"
			"# ALT: replacement\n"
			"774:\n",
			feature);
		fprintf(e->f, "\t.byte ");
		for (k = 0; k < len; k++)
			fprintf(e->f, "%s0x%02x", k ? "," : "",
				(unsigned)((bytes >> (8 * k)) & 0xff));
		fprintf(e->f,
			"\n775:\n"
			".popsection\n");
		break;
	}
	case Oxcmp:
		if (KBASE(i.cls) == 0
		&& rtype(i.arg[0]) == RCon
		&& rtype(i.arg[1]) == RTmp && isreg(i.arg[1])
		&& e->fn->con[i.arg[0].val].type == CBits
		&& e->fn->con[i.arg[0].val].bits.i == 0) {
			Ins ix = i;
			ix.arg[0] = i.arg[1];
			emitf("test%k %0, %0", &ix, e);
			break;
		}
		goto Table;
	case Ozeroload:
		emitf("1:\tmovq %M0, %L=\n\t2:", &i, e);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long (1b) - .\n"
			"\t.long (2b) - .\n"
			"\t.long 20\n"
			"\t.popsection\n");
		break;
	case Ogetuser1: case Ogetuser2: case Ogetuser4: case Ogetuser8: {
		/* Linux 7.4 removed the separate __get_user_nocheck_* helpers;
		 * checked get_user() uses __get_user_N. */
		static char *const names[] = {
			"__get_user_1", "__get_user_2", "__get_user_4", "__get_user_8",
		};
		int base = (int)(i.op - Ogetuser1);
		fprintf(e->f, "\tcall %s\n", names[base]);
		break;
	}
	case Ogetusern1: case Ogetusern2: case Ogetusern4: case Ogetusern8: {
		/* Userspace tests/mock builds still expect the historical
		 * __get_user_nocheck_* helper ABI.  Kernel builds
		 * (QBE_CMODEL_KERNEL) inline the unchecked load with a
		 * uaccess exception-table entry instead, because Linux 7.4
		 * removed the separate __get_user_nocheck_* helpers and the
		 * checked helpers reject kernel addresses via USER_PTR_MAX. */
		if (!qbe_kernel_cmodel) {
			static char *const names[] = {
				"__get_user_nocheck_1", "__get_user_nocheck_2",
				"__get_user_nocheck_4", "__get_user_nocheck_8",
			};
			int base = (int)(i.op - Ogetusern1);
			fprintf(e->f, "\tcall %s\n", names[base]);
			break;
		}
		static uint guseq;
		uint id = ++guseq;
		int w = (int)(i.op - Ogetusern1);
		char *mov = w == 0 ? "movzbl" : w == 1 ? "movzwl" :
		            w == 2 ? "movl" : "movq";
		char *dst = w == 3 ? "%rdx" : "%edx";
		fprintf(e->f, ".Lcproc_gu%u_load:\n\t%s (%%rax), %s\n",
			id, mov, dst);
		fprintf(e->f, "\txorl %%eax, %%eax\n\tjmp .Lcproc_gu%u_done\n",
			id);
		fprintf(e->f, ".Lcproc_gu%u_fault:\n\txorl %%edx, %%edx\n"
			"\tmovl $-14, %%eax\n.Lcproc_gu%u_done:\n", id, id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcproc_gu%u_load - .\n"
			"\t.long .Lcproc_gu%u_fault - .\n"
			"\t.long 3\n"
			"\t.popsection\n", id, id);
		break;
	}
	case Oputuser1: case Oputuser2: case Oputuser4: case Oputuser8: {
		static char *const names[] = {
			"__put_user_1", "__put_user_2", "__put_user_4", "__put_user_8",
		};
		int base = (int)(i.op - Oputuser1);
		fprintf(e->f, "\tcall %s\n", names[base]);
		break;
	}
	case Oputusern1: case Oputusern2: case Oputusern4: case Oputusern8: {
		/* See Ogetusern above: kernel builds inline the unchecked
		 * store (%rcx holds ptr, %rax holds value, error returned in
		 * %ecx); other builds keep the __put_user_nocheck_* helper. */
		if (!qbe_kernel_cmodel) {
			static char *const names[] = {
				"__put_user_nocheck_1", "__put_user_nocheck_2",
				"__put_user_nocheck_4", "__put_user_nocheck_8",
			};
			int base = (int)(i.op - Oputusern1);
			fprintf(e->f, "\tcall %s\n", names[base]);
			break;
		}
		static uint puseq;
		uint id = ++puseq;
		int w = (int)(i.op - Oputusern1);
		char *mov = w == 0 ? "movb" : w == 1 ? "movw" :
		            w == 2 ? "movl" : "movq";
		char *src = w == 0 ? "%al" : w == 1 ? "%ax" :
		            w == 2 ? "%eax" : "%rax";
		fprintf(e->f, ".Lcproc_pu%u_load:\n\t%s %s, (%%rcx)\n",
			id, mov, src);
		fprintf(e->f, "\txorl %%ecx, %%ecx\n\tjmp .Lcproc_pu%u_done\n",
			id);
		fprintf(e->f, ".Lcproc_pu%u_fault:\n\tmovl $-14, %%ecx\n"
			".Lcproc_pu%u_done:\n", id, id);
		fprintf(e->f,
			"\t.pushsection \"__ex_table\",\"a\"\n"
			"\t.balign 4\n"
			"\t.long .Lcproc_pu%u_load - .\n"
			"\t.long .Lcproc_pu%u_fault - .\n"
			"\t.long 3\n"
			"\t.popsection\n", id, id);
		break;
	}
	case Obug: {
		static uint bugseq;
		uint id = ++bugseq;
		Con *fc = NULL;
		int64_t pk;
		uint32_t line, flags, esz;
		int reach;
		if (rtype(i.arg[0]) == RTmp)
			die("bug: file operand must be constant");
		if (rtype(i.arg[0]) == RCon)
			fc = &e->fn->con[i.arg[0].val];
		pk = (rtype(i.arg[1]) == RCon &&
		      e->fn->con[i.arg[1].val].type == CBits)
			? e->fn->con[i.arg[1].val].bits.i : 0;
		line = (uint32_t)(pk & 0xffff);
		flags = (uint32_t)((pk >> 16) & 0xffff);
		esz = (uint32_t)((pk >> 32) & 0xff);
		reach = (int)((pk >> 40) & 1);
		fprintf(e->f, ".Lcprocb%u:\n\tud2\n.Lcprocb%u_after:\n", id, id);
		fprintf(e->f,
			"\t.pushsection __bug_table,\"aw\"\n"
			".Lcprocb%u_entry:\n"
			"\t.long .Lcprocb%u - .\n"
			"\t.long ", id, id);
		if (fc) {
			emitcon(fc, e);
			fprintf(e->f, " - .\n");
		} else
			fprintf(e->f, "0\n");
		fprintf(e->f,
			"\t.word %u\n"
			"\t.word %u\n"
			"\t.org .Lcprocb%u_entry+%u\n"
			"\t.popsection\n",
			line, flags, id, esz);
		if (reach)
			fprintf(e->f,
				"\t.pushsection .discard.reachable\n"
				"\t.long .Lcprocb%u_after\n"
				"\t.popsection\n", id);
		break;
	}
	case Oaltdiv:
		fprintf(e->f,
			"# ALT: oldinstr\n"
			"771:\n\t\n"
			"772:\n"
			"# ALT: padding\n"
			".skip -(((775f-774f)-(772b-771b)) > 0) * ((775f-774f)-(772b-771b)),0x90\n"
			"773:\n"
			".pushsection .altinstructions,\"a\"\n"
			" .long 771b - .\n"
			" .long 774f - .\n"
			" .4byte (22 *32 + (1*32 + 1))\n"
			" .byte 773b-771b\n"
			" .byte 775f-774f\n"
			".popsection\n"
			".pushsection .altinstr_replacement, \"ax\"\n"
			"# ALT: replacement\n"
			"774:\n"
			"\tdiv %%ecx\n"
			"\t\n"
			"775:\n"
			".popsection\n");
		break;
	case Omul:
		/* here, we try to use the 3-addresss form
		 * of multiplication when possible */
		if (rtype(i.arg[1]) == RCon) {
			r = i.arg[0];
			i.arg[0] = i.arg[1];
			i.arg[1] = r;
		}
		if (KBASE(i.cls) == 0 /* only available for ints */
		&& rtype(i.arg[0]) == RCon
		&& rtype(i.arg[1]) == RTmp) {
			emitf("imul%k %0, %1, %=", &i, e);
			break;
		}
		goto Table;
	case Osub:
		/* we have to use the negation trick to handle
		 * some 3-address subtractions */
		if (req(i.to, i.arg[1]) && !req(i.arg[0], i.to)) {
			ineg = (Ins){.op = Oneg, .cls = i.cls, .to = i.to, .arg = {i.to}};
			emitins(ineg, e);
			emitf("add%k %0, %=", &i, e);
			break;
		}
		goto Table;
	case Oneg:
		if (!req(i.to, i.arg[0]))
			emitf("mov%k %0, %=", &i, e);
		if (KBASE(i.cls) == 0)
			emitf("neg%k %=", &i, e);
		else
			fprintf(e->f,
				"\txorp%c %sfp%d(%%rip), %%%s\n",
				"xxsd"[i.cls],
				T.asloc,
				stashbits(negmask[i.cls], 16),
				regtoa(i.to.val, SLong)
			);
		break;
	case Odiv:
		/* use xmm15 to adjust the instruction when the
		 * conversion to 2-address in emitf() would fail */
		if (req(i.to, i.arg[1])) {
			i.arg[1] = TMP(XMM0+15);
			emitf("mov%k %=, %1", &i, e);
			emitf("mov%k %0, %=", &i, e);
			i.arg[0] = i.to;
		}
		goto Table;
	case Ouwcopy:
		if (req(i.to, i.arg[0]))
			break;
		emitf("movl %W0, %W=", &i, e);
		break;
	case Ocopy:
		/* copies are used for many things; see my note
		 * to understand how to load big constants:
		 * https://c9x.me/notes/2015-09-19.html */
		assert(rtype(i.to) != RMem);
		if (req(i.to, R) || req(i.arg[0], R))
			break;
		if (req(i.to, i.arg[0]))
			break;
		t0 = rtype(i.arg[0]);
		if (i.cls <= Kl
		&& KBASE(i.cls) == 0
		&& t0 == RCon
		&& e->fn->con[i.arg[0].val].type == CBits
		&& e->fn->con[i.arg[0].val].bits.i == 0
		&& isreg(i.to)
		&& !e->flagslive) {
			/* zero a GPR with xor; shorter than mov imm32.
			 * Only when flags are dead after this copy: QBE
			 * treats Ocopy as flag-preserving. */
			emitf("xorl %W=, %W=", &i, e);
			break;
		}
		if (i.cls == Kl
		&& t0 == RCon
		&& e->fn->con[i.arg[0].val].type == CBits) {
			val = e->fn->con[i.arg[0].val].bits.i;
			if (isreg(i.to))
			if (val >= 0 && val <= UINT32_MAX) {
				emitf("movl %W0, %W=", &i, e);
				break;
			}
			if (rtype(i.to) == RSlot)
			if (val < INT32_MIN || val > INT32_MAX) {
				emitf("movl %0, %=", &i, e);
				emitf("movl %0>>32, 4+%=", &i, e);
				break;
			}
		}
		if (isreg(i.to)
		&& t0 == RCon
		&& e->fn->con[i.arg[0].val].type == CAddr) {
			con = &e->fn->con[i.arg[0].val];
			if (qbe_kernel_cmodel) {
				emit_kernel_addr(con, i.to.val, e);
				break;
			}
			emitf("lea%k %M0, %=", &i, e);
			break;
		}
		if (rtype(i.to) == RSlot
		&& (t0 == RSlot || t0 == RMem)) {
			/* Cproc-Linux patch: under -no-sse route the
			 * mem-mem copy through the reserved R11
			 * GPR scratch (never allocated, never a
			 * SysV arg/ret reg, and never a mem base
			 * or index) at integer width, instead of
			 * the xmm15 float-width route below. */
			if (amd64_nosse) {
				i.cls = KWIDE(i.cls) ? Kl : Kw;
				i.arg[1] = TMP(R11);
			} else {
				i.cls = KWIDE(i.cls) ? Kd : Ks;
				i.arg[1] = TMP(XMM0+15);
			}
			emitf("mov%k %0, %1", &i, e);
			emitf("mov%k %1, %=", &i, e);
			break;
		}
		/* conveniently, the assembler knows if it
		 * should use movabsq when reading movq */
		emitf("mov%k %0, %=", &i, e);
		break;
	case Oaddr:
		if (rtype(i.arg[0]) != RCon)
			goto Table;
		con = &e->fn->con[i.arg[0].val];
		assert(isreg(i.to) && con->type == CAddr);
		if (qbe_kernel_cmodel) {
			emit_kernel_addr(con, i.to.val, e);
			break;
		}
		sym = str(con->sym.id);
		if (T.apple && (con->sym.type & SThr)) {
			fprintf(e->f,
				"\tmovq %s%s@tlvp(%%rip), %%%s\n",
				sym[0] == '"' ? "" : T.assym, sym,
				regtoa(i.to.val, SLong));
			break;
		}
		if (T.windows && con->sym.type != SGlo)
			die("extern/thread unsupported on amd64_win");
		switch (con->sym.type) {
		case SThr:
			/* derive the symbol address from the TCB
			 * address at offset 0 of %fs */
			emitf("movq %%fs:0, %L=", &i, e);
			fprintf(e->f, "\tleaq %s%s@tpoff",
				sym[0] == '"' ? "" : T.assym, sym);
			if (con->bits.i)
				fprintf(e->f, "%+"PRId64,
					con->bits.i);
			fprintf(e->f, "(%%%s), %%%s\n",
				regtoa(i.to.val, SLong),
				regtoa(i.to.val, SLong));
			break;
		case SExtThr:
			/* initial-exec TLS: load offset from
			 * GOT, add to thread-base register */
			assert(!con->bits.i);
			emitf("movq %%fs:0, %L=", &i, e);
			fprintf(e->f,
				"\taddq %s%s@gottpoff(%%rip), %%%s\n",
				sym[0] == '"' ? "" : T.assym, sym,
				regtoa(i.to.val, SLong));
			break;
		case SExt:
			/* load address from the GOT */
			assert(!con->bits.i);
			fprintf(e->f,
				"\tmovq %s%s@gotpcrel(%%rip), %%%s\n",
				sym[0] == '"' ? "" : T.assym, sym,
				regtoa(i.to.val, SLong));
			break;
		default:
			goto Table;
		}
		break;
	case Ocall:
		/* calls simply have a weird syntax in AT&T
		 * assembly... */
		switch (rtype(i.arg[0])) {
		case RCon:
			con = &e->fn->con[i.arg[0].val];
			fprintf(e->f, i.tail ? "\tjmp " : "\tcallq ");
			emitcon(con, e);
			if (con->type == CAddr
			&& (con->sym.type & SExt)
			&& !T.apple && !qbe_kernel_cmodel)
				fprintf(e->f, "@plt");
			fprintf(e->f, "\n");
			break;
		case RTmp:
			if (i.tail)
				die("indirect tail call");
			emitf("callq *%L0", &i, e);
			break;
		default:
			die("invalid call argument");
		}
		break;
	case Osalloc:
		/* there is no good reason why this is here
		 * maybe we should split Osalloc in 2 different
		 * instructions depending on the result
		 */
		assert(e->fp == RBP);
		emitf("subq %L0, %%rsp", &i, e);
		if (!req(i.to, R))
			emitcopy(i.to, TMP(RSP), Kl, e);
		break;
	case Oswap:
		if (req(i.arg[0], i.arg[1]))
			break;
		if (ismemop(i.arg[0]) && ismemop(i.arg[1])) {
			/* mem-mem swap: xchg has no mem-mem
			 * encoding (and the float 3-copy dance
			 * below clobbers its xmm15 temporary in
			 * the middle copy when both operands are
			 * memory).  Exchange each operand with a
			 * scratch GPR in turn: t,a0 ; t,a1 ; t,a0
			 * leaves a0/a1 swapped and t restored to
			 * its original value (xchg does not touch
			 * flags, and the 32-bit form leaves the
			 * top half of t untouched), so no
			 * push/pop -- and no %rsp-relative slot
			 * displacement shift -- is needed.
			 * Floats swap on their bit pattern:
			 * Ks as Kw, Kd as Kl. */
			Ins ix;
			int sr;
			int icls;

			sr = pickscratch(e, i.arg[0], i.arg[1]);
			icls = (i.cls == Kw || i.cls == Ks) ? Kw : Kl;
			ix = (Ins){.op = Oswap, .cls = icls, .to = R};
			ix.arg[0] = i.arg[0];
			ix.arg[1] = TMP(sr);
			emitf("xchg%k %0, %1", &ix, e);
			ix.arg[0] = TMP(sr);
			ix.arg[1] = i.arg[1];
			emitf("xchg%k %0, %1", &ix, e);
			ix.arg[0] = i.arg[0];
			ix.arg[1] = TMP(sr);
			emitf("xchg%k %0, %1", &ix, e);
			break;
		}
		if (KBASE(i.cls) == 0)
			goto Table;
		/* for floats, there is no swap instruction
		 * so we use xmm15 as a temporary
		 */
		emitcopy(TMP(XMM0+15), i.arg[0], i.cls, e);
		emitcopy(i.arg[0], i.arg[1], i.cls, e);
		emitcopy(i.arg[1], TMP(XMM0+15), i.cls, e);
		break;
	case Oxtest:
		/* Cproc-Linux patch: test has no mem-mem encoding,
		 * so a mem-mem Oxtest (both operands spilled
		 * or folded to memory after isel) cannot go
		 * through the table.  Route the first operand
		 * through a scratch register -- the reserved
		 * R11 under -no-sse (cf. the Ocopy mem-mem
		 * route above), else a pickscratch() GPR
		 * backed up in the reserved xmm15 (cf. the
		 * Ocopy float route), which is never allocated
		 * and, unlike xchg, leaves both memory
		 * operands untouched so aliasing operands
		 * still test their original values.  The movs
		 * do not touch flags, and the resulting
		 * reg,mem test is accepted by GNU as and by
		 * the Cproc-Linux assembler (reg-first arm). */
		if (KBASE(i.cls) == 0
		&& ismemop(i.arg[0]) && ismemop(i.arg[1])) {
			Ins ix;

			if (amd64_nosse) {
				ix = (Ins){.op = Ocopy, .cls = i.cls, .to = R};
				ix.arg[0] = i.arg[0];
				ix.arg[1] = TMP(R11);
				emitf("mov%k %0, %1", &ix, e);
				ix.arg[0] = TMP(R11);
				ix.arg[1] = i.arg[1];
				emitf("test%k %0, %1", &ix, e);
			} else {
				int sr;

				sr = pickscratch(e, i.arg[0], i.arg[1]);
				ix = (Ins){.op = Ocopy, .cls = Kl, .to = R};
				ix.arg[0] = TMP(sr);
				ix.arg[1] = TMP(XMM0+15);
				emitf("movq %0, %1", &ix, e);
				ix.cls = i.cls;
				ix.arg[0] = i.arg[0];
				ix.arg[1] = TMP(sr);
				emitf("mov%k %0, %1", &ix, e);
				ix.arg[0] = TMP(sr);
				ix.arg[1] = i.arg[1];
				emitf("test%k %0, %1", &ix, e);
				ix.cls = Kl;
				ix.arg[0] = TMP(XMM0+15);
				ix.arg[1] = TMP(sr);
				emitf("movq %0, %1", &ix, e);
			}
			break;
		}
		goto Table;
	case Odbgloc:
		emitdbgloc(i.arg[0].val, i.arg[1].val, e->f);
		break;
	case_Oxsel:
		if (req(i.to, i.arg[1]))
			emitf(cmov[i.op-Oxsel][0], &i, e);
		else {
			if (!req(i.to, i.arg[0]))
				emitf("mov %0, %=", &i, e);
			emitf(cmov[i.op-Oxsel][1], &i, e);
		}
		break;
	}
}

/* cproc-linux: mark direct tail calls in frame-less functions.
 *
 * A leaf-like wrapper such as __x64_sys_openat() or a case block of the
 * syscall dispatch function ends in "call f; return".  When the caller has
 * no stack frame and no callee-saved registers to restore, the call can be
 * emitted as a direct jmp to f: f's return goes straight to our caller.
 * This matches the sibling-call optimization GCC performs for syscall
 * wrappers and removes a call/ret pair from every such syscall.
 */
static void
amd64_sysv_tailcall(Fn *fn)
{
	Blk *b, *s, *retb;
	Ins *ci;
	int steps;

	for (b=fn->start; b; b=b->link)
		for (ci=b->ins; ci<&b->ins[b->nins]; ci++)
			ci->tail = 0;

	if (fn->retty >= 0 || fn->dynalloc || fn->vararg || fn->use_fp)
		return;

	for (b=fn->start; b; b=b->link) {
		if (b->nins == 0)
			continue;
		ci = &b->ins[b->nins - 1];
		if (ci->op != Ocall
		|| rtype(ci->arg[0]) != RCon
		|| rtype(ci->arg[1]) != RCall)
			continue;
		if (fn->con[ci->arg[0].val].type != CAddr)
			continue;
		/* Reject outgoing stack arguments and varargs/struct ABI. */
		if ((ci->arg[1].val >> 12) != 0
		|| ((ci->arg[1].val >> 4) & 15) > 6
		|| ((ci->arg[1].val >> 8) & 15) > 8)
			continue;

		retb = 0;
		if (b->jmp.type == Jret0)
			retb = b;
		else if (b->jmp.type == Jjmp) {
			s = b->s1;
			steps = 0;
			while (s && s->nins == 0 && !s->phi
			&& s->jmp.type == Jjmp && steps++ < 8)
				s = s->s1;
			if (s && s->nins == 0 && !s->phi
			&& s->jmp.type == Jret0)
				retb = s;
		}
		if (!retb || !req(retb->jmp.arg, R))
			continue;
		ci->tail = 1;
	}
}

static void
sysv_framesz(E *e)
{
	uint64_t i, o, f;
	int kalign8;

	/* specific to NAlign == 3 */
	o = 0;
	/* The Linux x86-64 kernel is built with -mpreferred-stack-boundary=3
	 * (8-byte stack alignment).  Matching that avoids an extra 8-byte
	 * alignment pad in every non-leaf function.  Non-kernel SysV code
	 * keeps the standard 16-byte stack alignment. */
	kalign8 = qbe_kernel_cmodel;
	if (!kalign8 && !e->fn->leaf) {
		for (i=0, o=0; i<NCLR_SYSV; i++)
			o ^= e->fn->reg >> amd64_sysv_rclob[i];
		o &= 1;
	}
	f = e->fn->slot;
	if (kalign8)
		f = (f + 1) & -2;
	else
		f = (f + 3) & -4;
	if (e->fp == RSP) {
		if (kalign8) {
			if (f > 0 && e->fn->salign == 4)
				f += 2;
		} else if ((f > 0 && e->fn->salign == 4) || !e->fn->leaf)
			f += 2;
	}
	e->fsz = 4*f + 8*o + 176*e->fn->vararg;
}

void
amd64_sysv_emitfn(Fn *fn, FILE *f)
{
	static char *ctoa[][2] = {
	#define X(c, s, n) [c] = {s, n},
		CMP(X)
	#undef X
	};
	static int id0;
	Blk *b, *s;
	Ins itmp;
	int *r, c, o, n, lbl;
	E *e;

	int needfp;

	e = &(E){.f = f, .fn = fn};
	emitfnlnk(fn->name, &fn->lnk, f);
	if (!qbe_no_endbr)
		fputs("\tendbr64\n", f);
	needfp = fn->use_fp;
	if (needfp) {
		e->fp = RBP;
		fputs("\tpushq %rbp\n\tmovq %rsp, %rbp\n", f);
	} else
		e->fp = RSP;
	sysv_framesz(e);
	if (e->fsz == 0 && !fn->use_fp) {
		int hasclob = 0;
		for (r=amd64_sysv_rclob; r<&amd64_sysv_rclob[NCLR_SYSV]; r++)
			if (fn->reg & BIT(*r)) {
				hasclob = 1;
				break;
			}
		if (!hasclob)
			amd64_sysv_tailcall(fn);
	}
	if (e->fsz)
		fprintf(f, "\tsubq $%"PRIu64", %%rsp\n", e->fsz);
	if (fn->vararg) {
		o = -176;
		for (r=amd64_sysv_rsave; r<&amd64_sysv_rsave[6]; r++, o+=8)
			fprintf(f, "\tmovq %%%s, %d(%%rbp)\n", rname[*r][0], o);
		/* Cproc-Linux patch: under -no-sse skip the xmm save
		 * area (float varargs already died in the scan,
		 * so caller AL=0 by construction); the 176-byte
		 * frame layout is unchanged, xmm area uninitialized. */
		if (!amd64_nosse)
			for (n=0; n<8; ++n, o+=16)
				fprintf(f, "\tmovaps %%xmm%d, %d(%%rbp)\n", n, o);
	}
	for (r=amd64_sysv_rclob; r<&amd64_sysv_rclob[NCLR_SYSV]; r++)
		if (fn->reg & BIT(*r)) {
			itmp.arg[0] = TMP(*r);
			emitf("pushq %L0", &itmp, e);
			e->nclob++;
		}

	for (lbl=0, b=fn->start; b; b=b->link) {
		if (lbl || b->npred > 1)
			fprintf(f, "%sbb%d:\n", T.asloc, id0+b->id);
		{
			uint bn = b->nins, k;
			uchar *fl = emalloc(bn ? bn : 1);
			int lf = (b->jmp.type >= Jjf && b->jmp.type <= Jjf1);
			for (k = bn; k-- > 0;) {
				Ins *ji = &b->ins[k];
				fl[k] = lf;
				if (isxsel(ji->op)
				|| INRANGE(ji->op, Oflagieq, Oflagfuo))
					lf = 1;
				else if (amd64_op[ji->op].zflag)
					lf = 0;
				else if (!amd64_op[ji->op].lflag)
					lf = 0;
			}
			for (k = 0; k < bn; k++) {
				e->flagslive = fl[k];
				emitins(b->ins[k], e);
			}
			e->flagslive = 0;
			free(fl);
		}
		lbl = 1;
		if (b->nins && b->ins[b->nins-1].tail)
			continue;
		switch (b->jmp.type) {
		case Jhlt:
			fprintf(f, "\tud2\n");
			break;
		case Jret0:
			if (fn->dynalloc)
				fprintf(f,
					"\tmovq %%rbp, %%rsp\n"
					"\tsubq $%"PRIu64", %%rsp\n",
					e->fsz + e->nclob * 8);
			for (r=&amd64_sysv_rclob[NCLR_SYSV]; r>amd64_sysv_rclob;)
				if (fn->reg & BIT(*--r)) {
					itmp.arg[0] = TMP(*r);
					emitf("popq %L0", &itmp, e);
				}
			if (e->fp == RBP)
				fputs("\tleave\n", f);
			else if (e->fsz)
				fprintf(f,
					"\taddq $%"PRIu64", %%rsp\n",
					e->fsz);
			fputs("\tret\n", f);
			break;
		case Jjtab:
			{
				Jtab *jt = b->jtab;
				int r = jt->idx.val, k, off;
				char *r64, *r32;
				uint64_t span, max;
				if (!jt || jt->span < 2 || !isreg(jt->idx))
					die("invalid jump table");
				r64 = regtoa(r, SLong);
				r32 = regtoa(r, SWord);
				if (jt->cls == Kw)
					fprintf(f, "\tmovl %%%s, %%%s\n", r32, r32);
				if (jt->min != 0) {
					fprintf(f, "\tcmpq $%"PRIu64", %%%s\n", jt->min, r64);
					fprintf(f, "\tjb %sbb%d\n", T.asloc, id0 + jt->def->id);
				}
				span = jt->span;
				max = jt->min + span - 1;
				fprintf(f, "\tcmpq $%"PRIu64", %%%s\n", max, r64);
				fprintf(f, "\tja %sbb%d\n", T.asloc, id0 + jt->def->id);
				if (jt->min)
					fprintf(f, "\tleaq %sbb%dt-%"PRIu64"(%%rip), %%r11\n",
						T.asloc, id0 + b->id, jt->min * 4);
				else
					fprintf(f, "\tleaq %sbb%dt(%%rip), %%r11\n",
						T.asloc, id0 + b->id);
				if (jt->needstack) {
					off = slot(SLOT(jt->slot), e);
					fprintf(f, "\tmovq %%r11, %d(%%%s)\n", off, regtoa(e->fp, SLong));
					fprintf(f, "\tmovslq (%%r11,%%%s,4), %%r11\n", r64);
					fprintf(f, "\taddq %d(%%%s), %%r11\n", off, regtoa(e->fp, SLong));
					fprintf(f, "\tjmp *%%r11\n");
				} else {
					fprintf(f, "\tmovslq (%%r11,%%%s,4), %%%s\n", r64, r64);
					fprintf(f, "\taddq %%r11, %%%s\n", r64);
					fprintf(f, "\tjmp *%%%s\n", r64);
				}
				fprintf(f, "\t.pushsection .rodata,\"a\",@progbits\n\t.balign 4\n%sbb%dt:\n",
					T.asloc, id0 + b->id);
				for (k = 0; k < (int)span; k++)
					fprintf(f, "\t.long %sbb%d - %sbb%dt + %"PRIu64"\n",
						T.asloc, id0 + jt->tgt[k]->id,
						T.asloc, id0 + b->id, jt->min * 4);
				fprintf(f, "\t.popsection\n");
				break;
			}
		case Jjmp:
		Jmp:
			if (b->s1 != b->link)
				fprintf(f, "\tjmp %sbb%d\n",
					T.asloc, id0+b->s1->id);
			else
				lbl = 0;
			break;
		default:
			c = b->jmp.type - Jjf;
			if (0 <= c && c <= NCmp) {
				if (b->link == b->s2) {
					s = b->s1;
					b->s1 = b->s2;
					b->s2 = s;
					n = 0;
				} else
					n = 1;
				fprintf(f, "\tj%s %sbb%d\n", ctoa[c][n],
					T.asloc, id0+b->s2->id);
				goto Jmp;
			}
			die("unhandled jump %d", b->jmp.type);
		}
	}
	id0 += fn->nblk;
	if (!T.apple)
		elf_emitfnfin(fn->name, f);
}

static void
winabi_framesz(E *e)
{
	uint64_t i, o, f;

	/* specific to NAlign == 3 */
	o = 0;
	if (!e->fn->leaf) {
		for (i=0, o=0; i<NCLR_WIN; i++)
			o ^= e->fn->reg >> amd64_winabi_rclob[i];
		o &= 1;
	}
	f = e->fn->slot;
	f = (f + 3) & -4;
	if (f > 0
	&& e->fp == RSP
	&& e->fn->salign == 4)
		f += 2;
	e->fsz = 4*f + 8*o;
}

void
amd64_winabi_emitfn(Fn *fn, FILE *f)
{
	static char *ctoa[][2] = {
	#define X(c, s, n) [c] = {s, n},
		CMP(X)
	#undef X
	};
	static int id0;
	Blk *b, *s;
	Ins itmp;
	int *r, c, n, lbl;
	E *e;

	e = &(E){.f = f, .fn = fn};
	emitfnlnk(fn->name, &fn->lnk, f);
	if (!qbe_no_endbr)
		fputs("\tendbr64\n", f);
	if (fn->vararg) {
		fprintf(f, "\tmovq %%rcx, 0x8(%%rsp)\n");
		fprintf(f, "\tmovq %%rdx, 0x10(%%rsp)\n");
		fprintf(f, "\tmovq %%r8, 0x18(%%rsp)\n");
		fprintf(f, "\tmovq %%r9, 0x20(%%rsp)\n");
	}
	if (!fn->leaf || fn->vararg || fn->dynalloc) {
		e->fp = RBP;
		fputs("\tpushq %rbp\n\tmovq %rsp, %rbp\n", f);
	} else
		e->fp = RSP;
	winabi_framesz(e);
	if (e->fsz)
		fprintf(f, "\tsubq $%"PRIu64", %%rsp\n", e->fsz);
	for (r=amd64_winabi_rclob; r<&amd64_winabi_rclob[NCLR_WIN]; r++)
		if (fn->reg & BIT(*r)) {
			itmp.arg[0] = TMP(*r);
			emitf("pushq %L0", &itmp, e);
			e->nclob++;
		}

	for (lbl=0, b=fn->start; b; b=b->link) {
		if (lbl || b->npred > 1)
			fprintf(f, "%sbb%d:\n", T.asloc, id0+b->id);
		{
			uint bn = b->nins, k;
			uchar *fl = emalloc(bn ? bn : 1);
			int lf = (b->jmp.type >= Jjf && b->jmp.type <= Jjf1);
			for (k = bn; k-- > 0;) {
				Ins *ji = &b->ins[k];
				fl[k] = lf;
				if (isxsel(ji->op)
				|| INRANGE(ji->op, Oflagieq, Oflagfuo))
					lf = 1;
				else if (amd64_op[ji->op].zflag)
					lf = 0;
				else if (!amd64_op[ji->op].lflag)
					lf = 0;
			}
			for (k = 0; k < bn; k++) {
				e->flagslive = fl[k];
				emitins(b->ins[k], e);
			}
			e->flagslive = 0;
			free(fl);
		}
		lbl = 1;
		switch (b->jmp.type) {
		case Jhlt:
			fprintf(f, "\tud2\n");
			break;
		case Jret0:
			if (fn->dynalloc)
				fprintf(f,
					"\tmovq %%rbp, %%rsp\n"
					"\tsubq $%"PRIu64", %%rsp\n",
					e->fsz + e->nclob * 8);
			for (r=&amd64_winabi_rclob[NCLR_WIN]; r>amd64_winabi_rclob;)
				if (fn->reg & BIT(*--r)) {
					itmp.arg[0] = TMP(*r);
					emitf("popq %L0", &itmp, e);
				}
			if (e->fp == RBP)
				fputs("\tleave\n", f);
			else if (e->fsz)
				fprintf(f,
					"\taddq $%"PRIu64", %%rsp\n",
					e->fsz);
			fputs("\tret\n", f);
			break;
		case Jjmp:
		Jmp:
			if (b->s1 != b->link)
				fprintf(f, "\tjmp %sbb%d\n",
					T.asloc, id0+b->s1->id);
			else
				lbl = 0;
			break;
		default:
			c = b->jmp.type - Jjf;
			if (0 <= c && c <= NCmp) {
				if (b->link == b->s2 || c >= NCmpI) {
					s = b->s1;
					b->s1 = b->s2;
					b->s2 = s;
					n = 0;
				} else
					n = 1;
				fprintf(f, "\tj%s %sbb%d\n", ctoa[c][n],
					T.asloc, id0+b->s2->id);
				goto Jmp;
			}
			die("unhandled jump %d", b->jmp.type);
		}
	}
	id0 += fn->nblk;
}
