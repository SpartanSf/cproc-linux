#include "../all.h"

/* Cproc-Linux patch: i386 (32-bit x86, cdecl) backend.
 * See ../CPROC-PORT.md for the design. */

typedef struct I386Op I386Op;

enum I386Reg {
	REAX = RXX+1, /* caller-save */
	RECX,         /* caller-save */
	REDX,         /* caller-save */
	REBX,         /* callee-save */
	RESI,         /* callee-save */
	REDI,         /* callee-save */
	REBP,         /* globally live (frame pointer) */
	RESP,         /* globally live (stack pointer) */

	NFPR = 0,     /* v1: no floating-point registers */
	NGPR = RESP - REAX + 1,
	NGPS = REDX - REAX + 1, /* caller-save count */

	FPR0 = RESP + 1,        /* unused (nfpr == 0) */
};
MAKESURE(reg_not_tmp, RESP < (int)Tmp0);

struct I386Op {
	char nmem;
};

/* targ.c */
extern I386Op i386_op[];
extern int i386_rsave[]; /* caller-save regs, -1 terminated */
extern int i386_rclob[]; /* callee-save regs, -1 terminated */

extern int qbe_code16; /* realmode: keep legacy 4-byte stack convention */
/* round a constant stack allocation to the active alignment */
int i386_stackalign(int);

/* abi.c */
extern int i386_regparm3; /* -mregparm=3 incoming argument ABI */
bits i386_retregs(Ref, int[2]);
bits i386_argregs(Ref, int[2]);
void i386_abi(Fn *);

/* isel.c */
void i386_isel(Fn *);

/* emit.c */
extern int i386_usediv; /* set by isel.c when a Kl div/rem helper is needed */
void i386_emitfn(Fn *, FILE *);
void i386_emitfin(FILE *);
