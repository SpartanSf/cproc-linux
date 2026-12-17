/*
 * Negative case for the local asm-immediate fold: once the object is
 * assigned (here after the asm statement), it no longer holds only its
 * initializer, so the "i" operand is not a constant expression and the
 * compile must fail.  tests/self-test.sh checks that this fails.
 */
static int bad(int *p)
{
	__auto_type flags = 4;

	__asm__ volatile("addl %0, (%1)" :: "i"(flags), "r"(p) : "memory");
	flags = 9;
	return flags + *p;
}

int main(void)
{
	int v = 1;

	return bad(&v) == 10 ? 0 : 1;
}
