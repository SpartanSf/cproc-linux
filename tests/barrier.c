/* Regression: empty asm with memory clobber (barrier) compiles and
 * orders memory accesses on the host target. */
static int fail;

__attribute__((noinline))
static int
bstore(int *p, int a)
{
	*p = 5;
	asm volatile("" : : : "memory");
	return a + *p;
}

int
main(void)
{
	int x = 0;
	if (bstore(&x, 37) != 42 || x != 5)
		fail = 1;
	return fail;
}
