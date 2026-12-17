/* __builtin_frame_address(0/1/2) and __builtin_return_address(0/1).
 * Callers use frame_address(0) so the frame chain is well-defined. */
__attribute__((noinline)) static unsigned long fa1(void)
{
	return (unsigned long)__builtin_frame_address(1);
}
__attribute__((noinline)) static unsigned long fa2(void)
{
	return (unsigned long)__builtin_frame_address(2);
}
__attribute__((noinline)) static unsigned long ra0(void)
{
	return (unsigned long)__builtin_return_address(0);
}
__attribute__((noinline)) static unsigned long ra1(void)
{
	return (unsigned long)__builtin_return_address(1);
}
__attribute__((noinline)) static int inner(void)
{
	volatile unsigned long anchor = (unsigned long)__builtin_frame_address(0);
	unsigned long f1 = fa1();
	unsigned long f2 = fa2();
	unsigned long r0 = ra0();
	unsigned long r1 = ra1();
	(void)anchor;
	if (!f1 || !f2) return 0;
	if (*(unsigned long *)f1 != f2) return 0;
	if (!r0 || !r1) return 0;
	return 1;
}

int main(void)
{
	volatile unsigned long anchor = (unsigned long)__builtin_frame_address(0);
	(void)anchor;
	return inner() == 1 ? 0 : 1;
}
