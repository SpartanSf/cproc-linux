/* GNU register variables: local register bindings on asm operands
 * (including the %rdx form used by uaccess) and C-level reads of the
 * global current_stack_pointer-style register variable asm("rsp"). */
register unsigned long csp asm("rsp");

static int
sp_sane(void)
{
	volatile int local;
	unsigned long sp = csp;
	long d = (long)((unsigned long)&local - sp);

	return d > 0 && d < 8192;
}

static long
regvar(long x)
{
	register long rv asm("%rdx");

	asm volatile("movq %1, %%rdx\n\taddq $5, %%rdx"
	             : "=r"(rv) : "r"(x));
	return rv;
}

static long
regvar_tied(long x)
{
	register long rv asm("r11") = x;

	asm volatile("addq $7, %0" : "+r"(rv));
	return rv;
}

int
main(void)
{
	if (!sp_sane())
		return 1;
	if (regvar(10) != 15)
		return 2;
	if (regvar_tied(3) != 10)
		return 3;
	return 0;
}
