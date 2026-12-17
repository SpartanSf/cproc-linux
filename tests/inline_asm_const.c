/*
 * Frontend inlining of __always_inline helpers whose asm "i" operands are
 * parameters: the call site's compile-time constant must reach the asm
 * template, including through a forward-declared definition and with
 * __builtin_constant_p keeping its in-body (parameter) answer.
 */
static int side;

static __attribute__((always_inline)) int imm_param(unsigned bit)
{
	int r;

	asm("movl %1, %0" : "=r"(r) : "i"(bit * 4 + (bit & 3)));
	return r;
}

/* Wrapper: its parameter is only constant after the outer call is expanded. */
static __attribute__((always_inline)) int imm_wrapper(unsigned b)
{
	return imm_param(b) + 1;
}

/* Forward-declared always_inline definition (deferred caller reparse). */
static __attribute__((always_inline)) int imm_forward(int x);

static int call_forward(void)
{
	return imm_forward(9);
}

static __attribute__((always_inline)) int imm_forward(int x)
{
	return imm_param(x) + 1;
}

/* asm goto with parameter-derived immediates and labels, expanded more
 * than once in the same caller. */
static __attribute__((always_inline)) int imm_goto(unsigned bit)
{
	int r = 0;

	asm goto("movl %1, %0\n\tjmp %l[out]"
		 : "=r"(r) : "i"(bit * 3) : : out);
	r = 100;
out:
	return r;
}

/* __builtin_constant_p inside an inlined body must still see a parameter
 * as non-constant even when the call site passes a literal. */
static __attribute__((always_inline)) int constp_param(int n)
{
	if (__builtin_constant_p(n)) {
		side += 1000;
		return -1;
	}
	return n + (__builtin_constant_p(n) ? 1000 : 0);
}

/* Incoming constant used as an "i" operand while the same parameter is
 * also the asm output, like the kernel's rip_rel_ptr(). */
static int target;
static int cp_toplevel = __builtin_constant_p((unsigned long long)0x1);

static __attribute__((always_inline)) void *sym_imm(void *p)
{
	asm("leaq %c1(%%rip), %0" : "=r"(p) : "i"(p));
	return p;
}

int main(void)
{
	int *q;
	int *local = &target;

	if (imm_param(5) != 21)
		return 1;
	if (imm_wrapper(6) != 27)
		return 2;
	if (call_forward() != 38)
		return 3;
	if (imm_goto(2) != 6 || imm_goto(7) != 21)
		return 4;
	if (constp_param(4) != 4 || side != 0)
		return 5;
	if (__builtin_constant_p(4) != 1)
		return 6;
	if (cp_toplevel != 1)
		return 10;
	q = sym_imm(&target);
	if (q != &target)
		return 7;
	q = sym_imm(local);
	if (q != &target)
		return 8;
	*q = 11;
	if (target != 11)
		return 9;
	return 0;
}
