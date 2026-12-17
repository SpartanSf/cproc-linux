#include "all.h"

/* Cproc-Linux patch: i386 target description. */

I386Op i386_op[NOp] = {
#define O(op, t, x) [O##op] =
#define X(nm, zf, lf) { nm },
	#include "../ops.h"
};

static int
i386_memargs(int op)
{
	return i386_op[op].nmem;
}

/* caller-save registers (generic passes free these at calls) */
int i386_rsave[] = { REAX, RECX, REDX, -1 };
/* callee-save registers (saved/restored by i386_emitfn) */
int i386_rclob[] = { REBX, RESI, REDI, -1 };

MAKESURE(rsave_size_ok, sizeof i386_rsave == (NGPS + 1) * sizeof(int));

/* SysV i386 calls require %esp 16-byte aligned before call; keep the
 * legacy 4-byte convention for realmode (.code16gcc) builds. */
int
i386_stackalign(int n)
{
	return qbe_code16 ? n : (n + 15) & -16;
}

/* ABI (i386/abi.c): all arguments are passed on the stack
 * (cdecl, caller cleans up), so no register is ever an
 * argument register.  Result registers, encoded in the low
 * two bits of the RCall value by abi.c:
 *   0 = no result, 1 = %eax, 2 = %eax:%edx (l, lo in %eax). */
bits
i386_retregs(Ref r, int p[2])
{
	bits b;
	int n;

	assert(rtype(r) == RCall);
	n = r.val & 3;
	b = 0;
	if (n >= 1)
		b |= BIT(REAX);
	if (n >= 2)
		b |= BIT(REDX);
	if (p) {
		p[0] = n;
		p[1] = 0;
	}
	return b;
}

bits
i386_argregs(Ref r, int p[2])
{
	static int argregs[3] = { REAX, REDX, RECX };
	bits b;
	int n, j;

	assert(rtype(r) == RCall);
	n = (r.val >> 4) & 15;
	if (n > 3)
		n = 3;
	b = 0;
	for (j = 0; j < n; j++)
		b |= BIT(argregs[j]);
	if (p) {
		p[0] = n;
		p[1] = 0;
	}
	return b;
}

Target T_i386 = {
	.name = "i386",
	.gpr0 = REAX,
	.ngpr = NGPR,
	.fpr0 = FPR0,
	.nfpr = NFPR,
	.rglob = BIT(REBP) | BIT(RESP),
	.nrglob = 2,
	.rsave = i386_rsave,
	.nrsave = {NGPS, 0},
	.retregs = i386_retregs,
	.argregs = i386_argregs,
	.memargs = i386_memargs,
	.abi0 = elimsb,
	.abi1 = i386_abi,
	.isel = i386_isel,
	.emitfn = i386_emitfn,
	.emitfin = i386_emitfin,
	.asloc = ".L",
	.cansel = 0,
};
