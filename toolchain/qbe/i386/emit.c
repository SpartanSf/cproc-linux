#include "all.h"

/* Cproc-Linux patch: i386 (AT&T syntax, GNU as) emitter.
 *
 * Frame layout (always a frame pointer, %ebp):
 *
 *   %ebp+8+4k ..   incoming stack arguments (SLOT(-1-k))
 *   %ebp+4         return address
 *   %ebp+0         saved %ebp
 *   %ebp-4*fn->slot .. %ebp-4   locals and spill slots
 *                  (SLOT(s>=0) at -4*(fn->slot-s))
 *   below that     saved callee-save registers
 *                  (%ebx, %esi, %edi, only those used)
 *   %esp           padding / outgoing argument area
 *
 * l (64-bit) values do not reach this file: isel.c expands
 * every Kl operation into w operations (see isel.c), so
 * the only widths emitted here are 4 bytes (and sub-word
 * moves for load/store/ext of bytes and shorts).
 *
 * Cproc-Linux patch: volatile is optimizer-level only.
 * Volatile loads/stores emit the plain mov instructions
 * below, exactly like non-volatile ones.
 */

typedef struct E E;

struct E {
	FILE *f;
	Fn *fn;
};

enum {
	SLong = 0, /* full register (32-bit on i386) */
	SWord = 1,
	SShort = 2,
	SByte = 3,
};

static char *rlnames[] = {
	[REAX] = "eax",
	[RECX] = "ecx",
	[REDX] = "edx",
	[REBX] = "ebx",
	[RESI] = "esi",
	[REDI] = "edi",
	[REBP] = "ebp",
	[RESP] = "esp",
};
static char *rwnames[] = {
	[REAX] = "ax", [RECX] = "cx", [REDX] = "dx", [REBX] = "bx",
	[RESI] = "si", [REDI] = "di", [REBP] = "bp", [RESP] = "sp",
};
static char *rbnames[] = {
	[REAX] = "al", [RECX] = "cl", [REDX] = "dl", [REBX] = "bl",
	[RESI] = "sil", [REDI] = "dil", [REBP] = "bpl", [RESP] = "spl",
};

int i386_usediv; /* set by isel.c */
int i386_usemul; /* set by isel.c */
int i386_useshift; /* set by isel.c */

static int64_t
slot(Ref r, Fn *fn)
{
	int s;

	s = rsval(r);
	assert(s <= fn->slot);
	if (s < 0)
		/* incoming stack arguments, above %ebp:
		 * SLOT(-1) is the first argument at +8 */
		return 8 + 4 * (-s - 1);
	else
		/* locals / spill slots, below %ebp */
		return -4 * (fn->slot - s);
}

static void
emitcon(Con *con, E *e)
{
	char *p, *l;

	switch (con->type) {
	case CAddr:
		l = str(con->sym.id);
		p = l[0] == '"' ? "" : T.assym;
		fprintf(e->f, "%s%s", p, l);
		if (con->bits.i)
			fprintf(e->f, "%+"PRId64, con->bits.i);
		break;
	case CBits:
		fprintf(e->f, "%"PRId64, (int64_t)(int32_t)con->bits.i);
		break;
	default:
		die("unreachable");
	}
}

static char *
regtoa(int reg, int sz)
{
	assert(REAX <= reg && reg <= RESP);
	switch (sz) {
	case SShort: return rwnames[reg];
	case SByte: return rbnames[reg];
	default: return rlnames[reg];
	}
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

/* print a memory operand for a Mem ref; base SLOTs are
 * folded into the displacement against %ebp */
static void
emitmem(Ref r, E *e)
{
	int64_t extra, total;
	Mem *m;
	Ref base, index;
	int have;

	m = &e->fn->mem[r.val];
	base = m->base;
	index = m->index;
	extra = 0;
	if (rtype(base) == RSlot) {
		extra = slot(base, e->fn);
		base = TMP(REBP);
	}
	have = 0;
	if (m->offset.type == CAddr) {
		char *p, *l;
		Con save;

		total = m->offset.bits.i + extra;
		save = m->offset;
		save.bits.i = 0;
		l = str(save.sym.id);
		p = l[0] == '"' ? "" : T.assym;
		fprintf(e->f, "%s%s", p, l);
		if (total)
			fprintf(e->f, "%+"PRId64, total);
		have = 1;
	} else if (m->offset.type == CBits) {
		fprintf(e->f, "%"PRId64, m->offset.bits.i + extra);
		have = 1;
	} else if (extra) {
		fprintf(e->f, "%"PRId64, extra);
		have = 1;
	}
	if (!req(base, R) || !req(index, R)) {
		/* sym/disp followed by (...) is fine:
		 * foo+4(%eax,%ecx,4) */
		fputc('(', e->f);
		if (!req(base, R)) {
			assert(isreg(base));
			fprintf(e->f, "%%%s", regtoa(base.val, SLong));
		}
		if (!req(index, R)) {
			assert(isreg(index));
			fprintf(e->f, ", %%%s, %d",
				regtoa(index.val, SLong), m->scale);
		}
		fputc(')', e->f);
	} else if (!have) {
		/* empty memory operand should not occur */
		fputc('0', e->f);
	}
}

/* print an operand (register, memory, slot or $-immediate) */
static void
emitop(Ref r, int sz, E *e)
{
	switch (rtype(r)) {
	case RTmp:
		assert(isreg(r));
		fprintf(e->f, "%%%s", regtoa(r.val, sz));
		break;
	case RSlot:
		fprintf(e->f, "%"PRId64"(%%ebp)", slot(r, e->fn));
		break;
	case RMem:
		emitmem(r, e);
		break;
	case RCon:
		fputc('$', e->f);
		emitcon(&e->fn->con[r.val], e);
		break;
	default:
		die("unreachable operand");
	}
}

/* print a pure memory operand (no $ for constants) */
static void
emitmemop(Ref r, E *e)
{
	switch (rtype(r)) {
	case RMem:
		emitmem(r, e);
		break;
	case RSlot:
		fprintf(e->f, "%"PRId64"(%%ebp)", slot(r, e->fn));
		break;
	case RCon: {
		Con *c;

		c = &e->fn->con[r.val];
		if (c->type == CAddr)
			emitcon(c, e);
		else
			fprintf(e->f, "%"PRId64,
				(int64_t)(int32_t)c->bits.i);
		break;
	}
	case RTmp:
		assert(isreg(r));
		fprintf(e->f, "(%%%s)", regtoa(r.val, SLong));
		break;
	default:
		die("unreachable memory operand");
	}
}

/* registers whose low byte is not encodable in
 * 32-bit mode (no REX-prefixed %sil/%dil forms) */
static int
badbyte(Ref r)
{
	return isreg(r) && (r.val == RESI || r.val == REDI
		|| r.val == REBP || r.val == RESP);
}

/* spilled temps (slots) and folded addresses (Mem) are
 * memory operands; x86 has no mem-mem encoding for
 * mov/alu/cmp/test/swap and no mem destination for
 * lea/load/ext, so emitins routes those forms through
 * %eax (pushl/popl %eax around the operation: mov and
 * push/pop do not affect flags, and %esp-based Mem
 * bases cannot occur -- REBP/RESP are global regs and
 * slot operands are %ebp-based) */
static int
ismemop(Ref r)
{
	return rtype(r) == RSlot || rtype(r) == RMem;
}

static void
emitmovl(Ref src, Ref dst, E *e)
{
	fprintf(e->f, "\tmovl ");
	emitop(src, SLong, e);
	fprintf(e->f, ", ");
	emitop(dst, SLong, e);
	fprintf(e->f, "\n");
}

/* pick a scratch register for %eax-style routing that is
 * not the base/index register of any of the Mem operands
 * a/b/c (those are read after the scratch load, so the
 * scratch must not clobber them -- %eax-based store
 * addresses were corrupted exactly this way) and not
 * forbidreg (a plain register operand read later).
 * byteok restricts to byte-encodable regs (%al..%dl). */
static int
pickscratch(E *e, Ref a, Ref b, Ref c, int forbidreg, int byteok)
{
	static int cand[] = { REAX, RECX, REDX, REBX, RESI, REDI };
	Ref ms[3];
	int i, j, reg;

	ms[0] = a; ms[1] = b; ms[2] = c;
	for (i=0; i<6; i++) {
		reg = cand[i];
		if (byteok && i >= 4)
			break;
		if (reg == forbidreg)
			continue;
		for (j=0; j<3; j++) {
			Mem *m;
			if (rtype(ms[j]) != RMem)
				continue;
			m = &e->fn->mem[ms[j].val];
			if ((isreg(m->base) && m->base.val == reg)
			|| (isreg(m->index) && m->index.val == reg))
				break;
		}
		if (j == 3)
			return reg;
	}
	die("i386 emit: no scratch register");
	return REAX;
}

static void emitins(Ins, E *);

/* QBE relies on moves not changing flags between a compare and
 * its setcc/jcc consumer; xorl does change flags, so only use it
 * to materialize zero outside such an interval. */
static int flags_live;

static void
emitcopy(Ref r1, Ref r2, int k, E *e)
{
	Ins icp;

	(void)k;
	icp = (Ins){.op = Ocopy, .to = r1, .arg = {r2, R}};
	icp.cls = Kw;
	emitins(icp, e);
}

/* formats: leading + commutative two-address, - two-address;
 * %k = "l", %0/%1/%= operands, %M<digit> memory operand,
 * %<W,H,B,L><digit> sized register operand */
static void
emitf(char *s, Ins *i, E *e)
{
	int sz;
	Ref ref;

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
	for (;;) {
		char c;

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
			fputs("l", e->f);
			break;
		case '0':
		case '1':
		case '=':
			ref = getarg(c, i);
			emitop(ref, SLong, e);
			break;
		case 'L':
		case 'W':
			sz = SLong;
			goto Ref_sz;
		case 'H':
			sz = SShort;
			goto Ref_sz;
		case 'B':
			sz = SByte;
		Ref_sz:
			c = *s++;
			ref = getarg(c, i);
			emitop(ref, sz, e);
			break;
		case 'M':
			c = *s++;
			ref = getarg(c, i);
			emitmemop(ref, e);
			break;
		default:
			die("invalid format specifier %%%c", c);
		}
	}
}

static struct {
	short op;
	short cls;
	char *fmt;
} omap[] = {
	{ Oadd,     Kw, "+addl %1, %=" },
	{ Osub,     Kw, "-subl %1, %=" },
	{ Oand,     Kw, "+andl %1, %=" },
	{ Oor,      Kw, "+orl %1, %=" },
	{ Oxor,     Kw, "+xorl %1, %=" },
	{ Oneg,     Kw, "-negl %=" },
	{ Omul,     Kw, "+imull %1, %=" },
	{ Osar,     Kw, "-sarl %B1, %=" },
	{ Oshr,     Kw, "-shrl %B1, %=" },
	{ Oshl,     Kw, "-shll %B1, %=" },
	{ Ostoreb,  Kw, "movb %B0, %M1" },
	{ Ostoreh,  Kw, "movw %H0, %M1" },
	{ Ostorew,  Kw, "movl %0, %M1" },
	{ Oload,    Kw, "movl %M0, %=" },
	{ Oloadsw,  Kw, "movl %M0, %=" },
	{ Oloaduw,  Kw, "movl %M0, %=" },
	{ Oloadsh,  Kw, "movswl %M0, %=" },
	{ Oloaduh,  Kw, "movzwl %M0, %=" },
	{ Oloadsb,  Kw, "movsbl %M0, %=" },
	{ Oloadub,  Kw, "movzbl %M0, %=" },
	{ Oextsb,   Kw, "movsbl %B0, %=" },
	{ Oextub,   Kw, "movzbl %B0, %=" },
	{ Oextsh,   Kw, "movswl %H0, %=" },
	{ Oextuh,   Kw, "movzwl %H0, %=" },
	{ Oswap,    Kw, "xchgl %0, %1" },
	{ Oxcmp,    Kw, "cmpl %1, %0" },
	{ Oxtest,   Kw, "testl %1, %0" },
	{ Oxdiv,    Kw, "divl %0" },
	{ Oxidiv,   Kw, "idivl %0" },
	{ NOp, 0, 0 }
};

static char *ccname[] = {
	[Cieq] = "z", [Cine] = "nz",
	[Cisge] = "ge", [Cisgt] = "g", [Cisle] = "le", [Cislt] = "l",
	[Ciuge] = "ae", [Ciugt] = "a", [Ciule] = "be", [Ciult] = "b",
};

static void
emitins(Ins i, E *e)
{
	int o;
	Con *con;

	/* memory-destination / two-memory-operand forms:
	 * route through a scratch register (see ismemop;
	 * pickscratch keeps it clear of Mem base/index
	 * regs read afterwards).  Loads and extensions
	 * recurse with to=scratch (register dest, normal
	 * path below); stores load the value into the
	 * scratch first (width-matched zero-extending
	 * moves, so a byte/half store never reads past
	 * the source operand); ALU ops compute there. */
	if ((isload(i.op)
	|| i.op == Oextsb || i.op == Oextub
	|| i.op == Oextsh || i.op == Oextuh
	|| i.op == Oaddr)
	&& ismemop(i.to)) {
		Ins j;
		int sr;

		sr = pickscratch(e, i.to, R, R, -1, 0);
		j = i;
		j.to = TMP(sr);
		fprintf(e->f, "\tpushl %%%s\n", regtoa(sr, SLong));
		emitins(j, e);
		emitmovl(TMP(sr), i.to, e);
		fprintf(e->f, "\tpopl %%%s\n", regtoa(sr, SLong));
		return;
	}
	if ((i.op == Ostoreb || i.op == Ostoreh || i.op == Ostorew)
	&& ismemop(i.arg[0])) {
		int sr;

		sr = pickscratch(e, i.arg[1], R, R, -1,
			i.op == Ostoreb);
		fprintf(e->f, "\tpushl %%%s\n\t%s ",
			regtoa(sr, SLong),
			i.op == Ostoreb ? "movzbl"
			: i.op == Ostoreh ? "movzwl" : "movl");
		emitop(i.arg[0], SLong, e);
		fprintf(e->f, ", %%%s\n\t%s ",
			regtoa(sr, SLong),
			i.op == Ostoreb ? "movb" : i.op == Ostoreh ? "movw" : "movl");
		if (i.op == Ostoreb)
			fprintf(e->f, "%%%s, ", regtoa(sr, SByte));
		else if (i.op == Ostoreh)
			fprintf(e->f, "%%%s, ", regtoa(sr, SShort));
		else
			fprintf(e->f, "%%%s, ", regtoa(sr, SLong));
		emitmemop(i.arg[1], e);
		fprintf(e->f, "\n\tpopl %%%s\n", regtoa(sr, SLong));
		return;
	}
	if ((i.op == Oxcmp || i.op == Oxtest)
	&& ismemop(i.arg[0]) && ismemop(i.arg[1])) {
		int sr;

		sr = pickscratch(e, i.arg[0], R, R,
			isreg(i.arg[0]) ? i.arg[0].val : -1, 0);
		fprintf(e->f, "\tpushl %%%s\n", regtoa(sr, SLong));
		emitmovl(i.arg[1], TMP(sr), e);
		fprintf(e->f, "\t%s %%%s, ",
			i.op == Oxcmp ? "cmpl" : "testl",
			regtoa(sr, SLong));
		emitop(i.arg[0], SLong, e);
		fprintf(e->f, "\n\tpopl %%%s\n", regtoa(sr, SLong));
		return;
	}
	if (i.op == Oswap && ismemop(i.arg[0]) && ismemop(i.arg[1])
	&& !req(i.arg[0], i.arg[1])) {
		/* mem-mem swap via one scratch reg: stash
		 * arg[0] on the stack (pushl/movl mem<->reg
		 * only -- a direct movl arg[1]->arg[0] here
		 * would be an unassemblable mem-mem movl) */
		int sr;

		sr = pickscratch(e, i.arg[0], i.arg[1], R, -1, 0);
		fprintf(e->f, "\tpushl %%%s\n", regtoa(sr, SLong));
		emitmovl(i.arg[0], TMP(sr), e);
		fprintf(e->f, "\tpushl %%%s\n", regtoa(sr, SLong));
		emitmovl(i.arg[1], TMP(sr), e);
		emitmovl(TMP(sr), i.arg[0], e);
		fprintf(e->f, "\tpopl %%%s\n", regtoa(sr, SLong));
		emitmovl(TMP(sr), i.arg[1], e);
		fprintf(e->f, "\tpopl %%%s\n", regtoa(sr, SLong));
		return;
	}
	if (ismemop(i.to)
	&& (i.op == Oadd || i.op == Osub || i.op == Oand
	|| i.op == Oor || i.op == Oxor || i.op == Omul
	|| i.op == Oshl || i.op == Oshr || i.op == Osar)) {
		const char *mn;
		int isshift, sr;

		isshift = i.op == Oshl || i.op == Oshr || i.op == Osar;
		mn = i.op == Oadd ? "addl" : i.op == Osub ? "subl"
			: i.op == Oand ? "andl" : i.op == Oor ? "orl"
			: i.op == Oxor ? "xorl" : i.op == Omul ? "imull"
			: i.op == Oshl ? "shll" : i.op == Oshr ? "shrl"
			: "sarl";
		sr = pickscratch(e, i.to,
			ismemop(i.arg[1]) ? i.arg[1] : R, R,
			isreg(i.arg[1]) ? i.arg[1].val : -1, 0);
		fprintf(e->f, "\tpushl %%%s\n", regtoa(sr, SLong));
		emitmovl(i.arg[0], TMP(sr), e);
		if (i.op == Omul && rtype(i.arg[1]) == RCon
		&& e->fn->con[i.arg[1].val].type == CBits) {
			/* three-operand imull: see Omul
			 * intercept in the default path */
			fprintf(e->f, "\timull ");
			emitop(i.arg[1], SLong, e);
			fprintf(e->f, ", %%%s, %%%s\n",
				regtoa(sr, SLong), regtoa(sr, SLong));
		} else {
			fprintf(e->f, "\t%s ", mn);
			emitop(i.arg[1], isshift ? SByte : SLong, e);
			fprintf(e->f, ", %%%s\n", regtoa(sr, SLong));
		}
		emitmovl(TMP(sr), i.to, e);
		fprintf(e->f, "\tpopl %%%s\n", regtoa(sr, SLong));
		return;
	}

	switch (i.op) {
	case Onop:
	case Obarrier:
		break;
	case Ocopy:
		if (req(i.to, R) || req(i.arg[0], R))
			break;
		if (req(i.to, i.arg[0]))
			break;
		/* materializing zero in a register: xorl r,r is 3 bytes
		 * in code16gcc vs 6 for movl $0,r.  Do not clobber flags
		 * while a compare result is still pending. */
		if (!flags_live && rtype(i.to) == RTmp && isreg(i.to)
		&& rtype(i.arg[0]) == RCon
		&& e->fn->con[i.arg[0].val].type == CBits
		&& (uint32_t)e->fn->con[i.arg[0].val].bits.i == 0) {
			fprintf(e->f, "\txorl %%%s, %%%s\n",
				regtoa(i.to.val, SLong),
				regtoa(i.to.val, SLong));
			break;
		}
		if (ismemop(i.to) && ismemop(i.arg[0])) {
			/* memory-to-memory move via a scratch
			 * reg (the old pushl/movl (%esp),slot
			 * trick was itself a mem-mem movl:
			 * unassemblable) */
			int sr;

			sr = pickscratch(e, i.to, R, R, -1, 0);
			fprintf(e->f, "\tpushl %%%s\n",
				regtoa(sr, SLong));
			emitmovl(i.arg[0], TMP(sr), e);
			emitmovl(TMP(sr), i.to, e);
			fprintf(e->f, "\tpopl %%%s\n",
				regtoa(sr, SLong));
			break;
		}
		emitf("movl %0, %=", &i, e);
		break;
	case Oaddr:
		/* arg is a slot, a symbol constant or a Mem */
		if (rtype(i.arg[0]) == RCon)
			emitf("movl %0, %=", &i, e);
		else
			emitf("lea %M0, %=", &i, e);
		break;
	case Ocall:
		switch (rtype(i.arg[0])) {
		case RCon:
			con = &e->fn->con[i.arg[0].val];
			fprintf(e->f, "\tcall ");
			emitcon(con, e);
			if (con->type == CAddr
			&& (con->sym.type & SExt))
				fprintf(e->f, "@plt");
			fprintf(e->f, "\n");
			break;
		case RTmp:
		case RSlot:
		case RMem:
			fprintf(e->f, "\tcall *");
			emitop(i.arg[0], SLong, e);
			fprintf(e->f, "\n");
			break;
		default:
			die("invalid call argument");
		}
		break;
	case Osalloc:
		fprintf(e->f, "\tsubl ");
		emitop(i.arg[0], SLong, e);
		fprintf(e->f, ", %%esp\n");
		if (!req(i.to, R)) {
			fprintf(e->f, "\tmovl %%esp, ");
			emitop(i.to, SLong, e);
			fprintf(e->f, "\n");
		}
		break;
	case Odbgloc:
		emitdbgloc(i.arg[0].val, i.arg[1].val, e->f);
		break;
	case Osign:
		fprintf(e->f, "\tcltd\n");
		break;
	case Oextsb:
	case Oextub:
	case Ostoreb:
		/* Cproc-Linux patch: in 32-bit mode the low byte
		 * of %esi/%edi/%ebp/%esp has no encoding
		 * (%sil etc. need REX); route byte sources
		 * in those registers through %eax (saved
		 * and restored around the operation).  For
		 * ext with destination %eax the saved copy
		 * is discarded instead of restored. */
		if (isreg(i.arg[0]) && badbyte(i.arg[0])) {
			if (i.op == Ostoreb) {
				/* Cproc-Linux patch: the scratch reg
				 * must not be the destination
				 * Mem's base/index reg (%eax
				 * clobbered an %eax-based store
				 * address in parse_madt's ISO
				 * branch: movb to (%eax)=value).
				 * RTmp dest (%reg) also counts. */
				int sr;
				Ref dst;

				dst = i.arg[1];
				if (rtype(dst) == RTmp && isreg(dst))
					sr = pickscratch(e, R, R, R,
						dst.val, 1);
				else
					sr = pickscratch(e, dst, R, R,
						-1, 1);
				fprintf(e->f, "\tpushl %%%s\n\tmovl ",
					regtoa(sr, SLong));
				emitop(i.arg[0], SLong, e);
				fprintf(e->f, ", %%%s\n\tmovb %%%s, ",
					regtoa(sr, SLong),
					regtoa(sr, SByte));
				emitmemop(i.arg[1], e);
				fprintf(e->f, "\n\tpopl %%%s\n",
					regtoa(sr, SLong));
			} else {
				fprintf(e->f, "\tpushl %%eax\n\tmovl ");
				emitop(i.arg[0], SLong, e);
				fprintf(e->f, ", %%eax\n\t%s %%al, %%eax\n",
					i.op == Oextsb ? "movsbl" : "movzbl");
				fprintf(e->f, "\tmovl %%eax, ");
				emitop(i.to, SLong, e);
				fprintf(e->f, "\n\t%s\n",
					req(i.to, TMP(REAX))
					? "\taddl $4, %esp" : "\tpopl %eax");
			}
			break;
		}
		/* fall through */
	case Osub:
		/* Cproc-Linux patch (mirrors amd64/emit.c): when
		 * the destination register already holds
		 * arg[1], compute arg[0]-arg[1] as
		 * arg[1] negated plus arg[0] instead of the
		 * 2-address subl, which would first clobber
		 * arg[1] with arg[0]. */
		if (req(i.to, i.arg[1]) && !req(i.arg[0], i.to)) {
			Ins ineg;

			ineg = (Ins){.op = Oneg, .cls = i.cls,
				.to = i.to, .arg = {i.to}};
			emitins(ineg, e);
			emitf("addl %0, %=", &i, e);
			break;
		}
		/* fall through */
	case Oshl:
	case Oshr:
	case Osar:
		/* Cproc-Linux patch: a register-count shift
		 * whose destination is %ecx itself (the
		 * count register) cannot go through the
		 * 2-address form: loading arg[0] into %ecx
		 * would destroy the count in %cl.  Shift
		 * a stack copy of arg[0] by %cl instead
		 * (x86 allows memory destinations), then
		 * move the result into %ecx.  Immediate
		 * counts never conflict (arg[1] is a
		 * constant then). */
		if ((i.op == Oshl || i.op == Oshr || i.op == Osar)
		&& req(i.arg[1], i.to)) {
			const char *mn;

			assert(isreg(i.arg[1])
				&& i.arg[1].val == RECX);
			mn = i.op == Oshl ? "shll"
				: i.op == Oshr ? "shrl" : "sarl";
			fprintf(e->f, "\tpushl ");
			emitop(i.arg[0], SLong, e);
			fprintf(e->f, "\n\t%s %%cl, (%%esp)\n", mn);
			fprintf(e->f, "\tmovl (%%esp), ");
			emitop(i.to, SLong, e);
			fprintf(e->f, "\n\taddl $4, %%esp\n");
			break;
		}
		/* fall through */
	default:
		if (Oflagieq <= i.op && i.op <= Oflag1) {
			int c;

			c = i.op - Oflagieq;
			if (c >= NCmpI)
				die("i386 backend: float unsupported yet");
			if (rtype(i.to) == RSlot) {
				/* zero the slot byte, then set
				 * it from the flags (no scratch
				 * register is clobbered) */
				fprintf(e->f, "\tmovl $0, ");
				emitop(i.to, SLong, e);
				fprintf(e->f, "\n\tset%s ",
					ccname[c]);
				emitop(i.to, SByte, e);
				fprintf(e->f, "\n");
			} else if (badbyte(i.to)) {
				/* no %sil/%dil in 32-bit mode:
				 * setcc via %al with %eax saved on
				 * the stack (push/mov preserve the
				 * flags setcc reads) */
				fprintf(e->f, "\tpushl %%eax\n");
				fprintf(e->f, "\tset%s %%al\n", ccname[c]);
				fprintf(e->f, "\tmovzbl %%al, %%eax\n");
				fprintf(e->f, "\tmovl %%eax, ");
				emitop(i.to, SLong, e);
				fprintf(e->f, "\n\tpopl %%eax\n");
			} else {
				assert(isreg(i.to));
				fprintf(e->f, "\tset%s %%%s\n\tmovzbl %%%s, %%%s\n",
					ccname[c],
					regtoa(i.to.val, SByte),
					regtoa(i.to.val, SByte),
					regtoa(i.to.val, SLong));
			}
			flags_live = 0;
			break;
		}
		if (i.op == Omul) {
			/* Cproc-Linux patch: the guest assembler
			 * mis-encodes two-operand imull with
			 * an immediate source (as.c emits
			 * 0F AF with a disp32 mem operand:
			 * imull $2,%ebx became imul mem[2]
			 * in the guest kernel's vga_clear);
			 * the three-operand form encodes
			 * correctly there (0x69 path) */
			Ref imm, src;
			int hasimm;

			imm = src = R;
			hasimm = 0;
			if (rtype(i.arg[1]) == RCon
			&& e->fn->con[i.arg[1].val].type == CBits) {
				imm = i.arg[1]; src = i.arg[0]; hasimm = 1;
			} else if (rtype(i.arg[0]) == RCon
			&& e->fn->con[i.arg[0].val].type == CBits) {
				imm = i.arg[0]; src = i.arg[1]; hasimm = 1;
			}
			if (hasimm) {
				if (!req(i.to, src))
					emitcopy(i.to, src, i.cls, e);
				fprintf(e->f, "\timull ");
				emitop(imm, SLong, e);
				fprintf(e->f, ", ");
				emitop(i.to, SLong, e);
				fprintf(e->f, ", ");
				emitop(i.to, SLong, e);
				fprintf(e->f, "\n");
				break;
			}
		}
		/* post-isel only Kw instructions may reach the
		 * op-only omap search; a surviving s/d/l ins must
		 * die loudly here, never emit a 32-bit ALU op */
		if (i.cls != Kw)
			die("i386 emit: unlowered %s cls=%d",
				optab[i.op].name, (int)i.cls);
		if (i.op == Oxcmp && isreg(i.arg[0])
		&& rtype(i.arg[1]) == RCon
		&& e->fn->con[i.arg[1].val].type == CBits
		&& (uint32_t)e->fn->con[i.arg[1].val].bits.i == 0) {
			/* testl r,r has the same SF/ZF/OF/CF as cmp r,0 */
			fprintf(e->f, "\ttestl %%%s, %%%s\n",
				regtoa(i.arg[0].val, SLong),
				regtoa(i.arg[0].val, SLong));
			flags_live = 1;
			break;
		}
		for (o=0;; o++) {
			if (omap[o].op == NOp)
				die("no match for %s(%c)",
					optab[i.op].name, "wlsd"[i.cls]);
			if (omap[o].op == i.op)
				break;
		}
		emitf(omap[o].fmt, &i, e);
		if (i.op == Oxcmp || i.op == Oxtest)
			flags_live = 1;
		else if (i.op >= Oflagieq && i.op <= Oflag1)
			flags_live = 0;
		break;
	}
}

#define CMP_JUMPS(X) \
	X(Ciule, "be", "a") X(Ciult, "b", "ae") \
	X(Cisle, "le", "g") X(Cislt, "l", "ge") \
	X(Cisgt, "g", "le") X(Cisge, "ge", "l") \
	X(Ciugt, "a", "be") X(Ciuge, "ae", "b") \
	X(Cieq, "z", "nz") X(Cine, "nz", "z")

static int
refneedsframe(Fn *fn, Ref r)
{
	Mem *m;

	switch (rtype(r)) {
	case RSlot:
		return 1;
	case RMem:
		m = &fn->mem[r.val];
		if (rtype(m->base) == RSlot || rtype(m->index) == RSlot)
			return 1;
		if (rtype(m->base) == RTmp && m->base.val == REBP)
			return 1;
		if (rtype(m->index) == RTmp && m->index.val == REBP)
			return 1;
		return 0;
	}
	return 0;
}

static int
fn_needsframe(Fn *fn)
{
	Blk *b;
	Ins *i;

	if (fn->dynalloc)
		return 1;
	for (b=fn->start; b; b=b->link) {
		for (i=b->ins; i!=&b->ins[b->nins]; i++)
			if (refneedsframe(fn, i->to)
			|| refneedsframe(fn, i->arg[0])
			|| refneedsframe(fn, i->arg[1]))
				return 1;
		if (refneedsframe(fn, b->jmp.arg))
			return 1;
	}
	return 0;
}

void
i386_emitfn(Fn *fn, FILE *f)
{
	static char *ctoa[][2] = {
	#define X(c, s, n) [c] = {s, n},
		CMP_JUMPS(X)
	#undef X
	};
	static int id0;
	Blk *b, *s;
	Ins *i;
	E *e;
	uint64_t fsz, fpad;
	int lbl, c, n, *r, k, ncal, cal[4], useframe;

	e = &(E){.f = f, .fn = fn};
	emitfnlnk(fn->name, &fn->lnk, f);
	flags_live = 0;

	ncal = 0;
	for (r=i386_rclob; *r>=0; r++)
		if (fn->reg & BIT(*r))
			cal[ncal++] = *r;
	useframe = fn_needsframe(fn);

	/* A frame pointer is only needed for slots / stack parameters.
	 * Callee-saved registers are pushed below the local frame (or
	 * directly at entry in frameless functions) and popped at each
	 * return, which is shorter than movl through %ebp slots. */
	fsz = (4 * (uint64_t)fn->slot + 15) & -16;
	/* SysV callers have %esp == 0 (mod 16) before a call, so at callee
	 * entry it is 12 (mod 16).  Pad the prologue so the body runs at
	 * 0 (mod 16); all body stack adjustments are multiples of 16. */
	fpad = 0;
	if (!qbe_code16) {
		uint64_t used = (useframe ? 4 : 0) + 4 * (uint64_t)ncal;
		fpad = (12 + 16 - (used & 15)) & 15;
	}
	if (useframe) {
		fprintf(f, "\tpushl %%ebp\n\tmovl %%esp, %%ebp\n");
		if (fsz + fpad)
			fprintf(f, "\tsubl $%"PRIu64", %%esp\n", fsz + fpad);
	}
	for (k=0; k<ncal; k++)
		fprintf(f, "\tpushl %%%s\n", rlnames[cal[k]]);
	if (!useframe && fpad)
		fprintf(f, "\tsubl $%"PRIu64", %%esp\n", fpad);

	for (lbl=0, b=fn->start; b; b=b->link) {
		if (lbl || b->npred > 1)
			fprintf(f, "%sbb%d:\n", T.asloc, id0 + b->id);
		for (i=b->ins; i!=&b->ins[b->nins]; i++)
			emitins(*i, e);
		lbl = 1;
		switch (b->jmp.type) {
		case Jhlt:
			fprintf(f, "\tud2\n");
			break;
		case Jret0:
			if (useframe && fn->dynalloc && ncal)
				fprintf(f, "\tleal -%"PRIu64"(%%ebp), %%esp\n",
					fsz + fpad + 4 * (uint64_t)ncal);
			if (!useframe && fpad)
				fprintf(f, "\taddl $%"PRIu64", %%esp\n", fpad);
			for (k=ncal-1; k>=0; k--)
				fprintf(f, "\tpopl %%%s\n", rlnames[cal[k]]);
			if (useframe)
				fprintf(f, "\tleave\n");
			if (fn->retty >= 0
			&& !(i386_regparm3 && !fn->vararg))
				/* aggregate return: the caller
				 * passed a hidden result pointer
				 * as the first stack argument;
				 * i386 SysV callee pops it.  Under
				 * -mregparm=3 the pointer arrives in
				 * %eax and the caller cleans up. */
				fprintf(f, "\tret $4\n");
			else
				fprintf(f, "\tret\n");
			break;
		case Jjmp:
		Jmp:
			if (b->s1 != b->link)
				fprintf(f, "\tjmp %sbb%d\n",
					T.asloc, id0 + b->s1->id);
			else
				lbl = 0;
			break;
		default:
			c = b->jmp.type - Jjf;
			if (0 <= c && c < NCmpI) {
				if (b->link == b->s2) {
					s = b->s1;
					b->s1 = b->s2;
					b->s2 = s;
					n = 0;
				} else
					n = 1;
				fprintf(f, "\tj%s %sbb%d\n",
					ctoa[c][n], T.asloc, id0 + b->s2->id);
				goto Jmp;
			}
			die("unhandled jump %d", b->jmp.type);
		}
		/* any pending compare flags are consumed by the branch */
		flags_live = 0;
	}
	id0 += fn->nblk;
	elf_emitfnfin(fn->name, f);
}

/* 64-bit unsigned div/mod helpers, emitted by the backend
 * itself (the Cproc-Linux libc has no __udivdi3 family).
 * Calling convention (internal): dividend low/high and
 * divisor low/high pushed right-to-left on the stack
 * (cdecl), result (quotient for udiv, remainder for mod)
 * in %eax:%edx.  Bitwise shift-subtract loop, 64 rounds;
 * a zero divisor yields 0 instead of trapping. */
static void
emitdivmod(FILE *f, const char *name, const char *pfx, int ismod)
{
	fprintf(f, "\t.p2align 4\n");
	fprintf(f, "%s:\n", name);
	fprintf(f,
		"\tpushl %%ebp\n"
		"\tmovl %%esp, %%ebp\n"
		"\tsubl $24, %%esp\n"
		"\tmovl 8(%%ebp), %%eax\n"
		"\tmovl %%eax, -4(%%ebp)\n"	/* n lo */
		"\tmovl 12(%%ebp), %%eax\n"
		"\tmovl %%eax, -8(%%ebp)\n"	/* n hi */
		"\tmovl $0, -12(%%ebp)\n"	/* rem lo */
		"\tmovl $0, -16(%%ebp)\n"	/* rem hi */
		"\tmovl $0, -20(%%ebp)\n"	/* quo lo */
		"\tmovl $0, -24(%%ebp)\n"	/* quo hi */
		"\tmovl 16(%%ebp), %%eax\n"
		"\torl 20(%%ebp), %%eax\n"
		"\tjz %sdone\n"
		"\tmovl $64, %%ecx\n"
		"%sloop:\n"
		"\tmovl -8(%%ebp), %%eax\n"
		"\tshrl $31, %%eax\n"
		"\tmovl -4(%%ebp), %%edx\n"
		"\tshldl $1, %%edx, -8(%%ebp)\n"
		"\tshll $1, -4(%%ebp)\n"
		"\tmovl -12(%%ebp), %%edx\n"
		"\tshldl $1, %%edx, -16(%%ebp)\n"
		"\tshll $1, -12(%%ebp)\n"
		"\torl %%eax, -12(%%ebp)\n"
		"\tmovl -20(%%ebp), %%edx\n"
		"\tshldl $1, %%edx, -24(%%ebp)\n"
		"\tshll $1, -20(%%ebp)\n"
		"\tmovl -16(%%ebp), %%eax\n"
		"\tcmpl 20(%%ebp), %%eax\n"
		"\tjb %sskip\n"
		"\tja %ssub\n"
		"\tmovl -12(%%ebp), %%eax\n"
		"\tcmpl 16(%%ebp), %%eax\n"
		"\tjb %sskip\n"
		"%ssub:\n"
		"\tmovl -12(%%ebp), %%eax\n"
		"\tsubl 16(%%ebp), %%eax\n"
		"\tmovl %%eax, -12(%%ebp)\n"
		"\tmovl -16(%%ebp), %%eax\n"
		"\tsbbl 20(%%ebp), %%eax\n"
		"\tmovl %%eax, -16(%%ebp)\n"
		"\torl $1, -20(%%ebp)\n"
		"%sskip:\n"
		"\tdecl %%ecx\n"
		"\tjnz %sloop\n"
		"%sdone:\n",
		pfx, pfx, pfx, pfx, pfx, pfx, pfx, pfx, pfx);
	if (ismod)
		fprintf(f,
			"\tmovl -12(%%ebp), %%eax\n"
			"\tmovl -16(%%ebp), %%edx\n");
	else
		fprintf(f,
			"\tmovl -20(%%ebp), %%eax\n"
			"\tmovl -24(%%ebp), %%edx\n");
	fprintf(f, "\tleave\n\tret\n\n");
}

/* 64-bit multiply helper, emitted by the backend itself
 * (mirrors the div/mod helpers above).  Calling convention
 * (internal): multiplier low/high and multiplicand low/high
 * pushed right-to-left on the stack (cdecl), result (low 64
 * bits of the product) in %eax:%edx.  Uses the unsigned
 * "mull" instruction (%edx:%eax = %eax * operand) for the
 * three partial products contributing below bit 64:
 *   lo = alo*blo (full 64, kept)
 *   hi = hi64(alo*blo) + lo64(alo*bhi) + lo64(ahi*blo)
 * (cross terms sit at bit 32, so their low halves --
 * %eax after mull -- feed the hi accumulator)
 * ahi*bhi contributes only bits >= 64 and is dropped. */
static void
emitmul(FILE *f)
{
	fprintf(f,
		"\t.p2align 4\n"
		".Lqbe_muldi3:\n"
		"\tpushl %%ebp\n"
		"\tmovl %%esp, %%ebp\n"
		"\tsubl $8, %%esp\n"
		"\tmovl 8(%%ebp), %%eax\n"
		"\tmull 16(%%ebp)\n"
		"\tmovl %%eax, -4(%%ebp)\n"	/* result lo */
		"\tmovl %%edx, -8(%%ebp)\n"	/* result hi accum */
		"\tmovl 8(%%ebp), %%eax\n"
		"\tmull 20(%%ebp)\n"
		"\taddl %%eax, -8(%%ebp)\n"
		"\tmovl 12(%%ebp), %%eax\n"
		"\tmull 16(%%ebp)\n"
		"\taddl %%eax, -8(%%ebp)\n"
		"\tmovl -4(%%ebp), %%eax\n"
		"\tmovl -8(%%ebp), %%edx\n"
		"\tleave\n"
		"\tret\n\n");
}

/* 64-bit shift helper, emitted by the backend itself.
 * Calling convention (internal, cdecl): value low/high,
 * count low, kind (0=shl, 1=shr, 2=sar) pushed
 * right-to-left on the stack; result lo in %eax, hi in
 * %edx.  The count is masked to 6 bits, so counts
 * counts >= 64 yield 0 (resp. the sign for sar),
 * matching the immediate-shift lowering in isel.c.
 * Locals: -4(ebp)=save lo, -8(ebp)=save hi,
 * -12(ebp)=count&63. */
static void
emitshiftld(FILE *f)
{
	fprintf(f,
		"\t.p2align 4\n"
		".Lqbe_shiftldi3:\n"
		"\tpushl %%ebp\n"
		"\tmovl %%esp, %%ebp\n"
		"\tsubl $12, %%esp\n"
		"\tmovl 8(%%ebp), %%eax\n"	/* lo */
		"\tmovl %%eax, -4(%%ebp)\n"
		"\tmovl 12(%%ebp), %%edx\n"	/* hi */
		"\tmovl %%edx, -8(%%ebp)\n"
		"\tmovl 20(%%ebp), %%ecx\n"	/* count hi */
		"\ttestl %%ecx, %%ecx\n"
		"\tjnz .Lqbe_shift_sat\n"
		"\tmovl 16(%%ebp), %%ecx\n"	/* count lo */
		"\tcmpl $64, %%ecx\n"
		"\tjb .Lqbe_shift_cntok\n"
		".Lqbe_shift_sat:\n"
		"\tmovl $0, %%eax\n"		/* count >= 64: like the */
		"\tmovl $0, %%edx\n"		/* immediate path in isel */
		"\tcmpl $2, 24(%%ebp)\n"
		"\tjne .Lqbe_shift_done\n"
		"\tmovl -8(%%ebp), %%eax\n"	/* sar: lo=hi=sign */
		"\tmovl %%eax, %%edx\n"
		"\tsarl $31, %%eax\n"
		"\tmovl %%eax, %%edx\n"
		"\tjmp .Lqbe_shift_done\n"
		".Lqbe_shift_cntok:\n"
		"\tmovl %%ecx, -12(%%ebp)\n"
		"\ttestl %%ecx, %%ecx\n"
		"\tjz .Lqbe_shift_done\n"
		"\tcmpl $32, %%ecx\n"
		"\tjb .Lqbe_shift_small\n"
		"\tsubl $32, %%ecx\n"		/* 32 <= n < 64 */
		"\tmovl -8(%%ebp), %%edx\n"
		"\tcmpl $2, 24(%%ebp)\n"
		"\tje .Lqbe_shift_big_sar\n"
		"\tcmpl $1, 24(%%ebp)\n"
		"\tje .Lqbe_shift_big_shr\n"
		"\tmovl -4(%%ebp), %%edx\n"
		"\tshll %%cl, %%edx\n"		/* shl: lo=0, hi=alo<<n */
		"\tmovl $0, %%eax\n"
		"\tjmp .Lqbe_shift_done\n"
		".Lqbe_shift_big_shr:\n"
		"\tshrl %%cl, %%edx\n"		/* lo = ahi>>n, hi = 0 */
		"\tmovl %%edx, %%eax\n"
		"\tmovl $0, %%edx\n"
		"\tjmp .Lqbe_shift_done\n"
		".Lqbe_shift_big_sar:\n"
		/* lo = ahi sar (n-32) (sign-filled above),
		 * hi = sign of ahi replicated */
		"\tmovl %%edx, %%eax\n"
		"\tsarl %%cl, %%eax\n"
		"\tsarl $31, %%edx\n"
		"\tjmp .Lqbe_shift_done\n"
		".Lqbe_shift_small:\n"
		"\tcmpl $1, 24(%%ebp)\n"	/* kind==shr ? */
		"\tje .Lqbe_shift_small_shr\n"
		"\tcmpl $2, 24(%%ebp)\n"
		"\tje .Lqbe_shift_small_sar\n"
		/* shl, 1<=n<32: cross=alo>>(32-n) */
		"\tmovl -4(%%ebp), %%edx\n"
		"\tmovl $32, %%eax\n"
		"\tsubl -12(%%ebp), %%eax\n"
		"\tmovl %%eax, %%ecx\n"
		"\tshrl %%cl, %%edx\n"		/* edx = cross */
		"\tmovl -8(%%ebp), %%eax\n"
		"\tmovl -12(%%ebp), %%ecx\n"
		"\tshll %%cl, %%eax\n"
		"\torl %%edx, %%eax\n"
		"\tmovl %%eax, %%edx\n"		/* hi result */
		"\tmovl -4(%%ebp), %%eax\n"
		"\tmovl -12(%%ebp), %%ecx\n"
		"\tshll %%cl, %%eax\n"		/* lo result */
		"\tjmp .Lqbe_shift_done\n"
		".Lqbe_shift_small_shr:\n"
		/* shr, 1<=n<32: cross=ahi<<(32-n) */
		"\tmovl -8(%%ebp), %%edx\n"
		"\tmovl $32, %%eax\n"
		"\tsubl -12(%%ebp), %%eax\n"
		"\tmovl %%eax, %%ecx\n"
		"\tshll %%cl, %%edx\n"		/* edx = cross */
		"\tmovl -4(%%ebp), %%eax\n"
		"\tmovl -12(%%ebp), %%ecx\n"
		"\tshrl %%cl, %%eax\n"
		"\torl %%edx, %%eax\n"		/* lo result */
		"\tmovl -8(%%ebp), %%edx\n"
		"\tmovl -12(%%ebp), %%ecx\n"
		"\tshrl %%cl, %%edx\n"		/* hi result */
		"\tjmp .Lqbe_shift_done\n"
		".Lqbe_shift_small_sar:\n"
		"\tmovl -8(%%ebp), %%edx\n"
		"\tmovl $32, %%eax\n"
		"\tsubl -12(%%ebp), %%eax\n"
		"\tmovl %%eax, %%ecx\n"
		"\tshll %%cl, %%edx\n"		/* edx = cross */
		"\tmovl -4(%%ebp), %%eax\n"
		"\tmovl -12(%%ebp), %%ecx\n"
		"\tshrl %%cl, %%eax\n"
		"\torl %%edx, %%eax\n"		/* lo result */
		"\tmovl -8(%%ebp), %%edx\n"
		"\tmovl -12(%%ebp), %%ecx\n"
		"\tsarl %%cl, %%edx\n"		/* hi result */
		".Lqbe_shift_done:\n"
		"\tleave\n"
		"\tret\n\n");
}

void
i386_emitfin(FILE *f)
{
	elf_emitfin(f);
	if (!i386_usediv && !i386_usemul && !i386_useshift)
		return;
	fprintf(f, "\t.text\n");
	if (i386_usediv) {
		emitdivmod(f, ".Lqbe_udivdi3", ".Lqbe_udiv_", 0);
		emitdivmod(f, ".Lqbe_umoddi3", ".Lqbe_umod_", 1);
	}
	if (i386_usemul)
		emitmul(f);
	if (i386_useshift)
		emitshiftld(f);
}
