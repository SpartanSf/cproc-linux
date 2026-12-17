/* Inline asm inside an unused inline-only function must not emit its
 * thunk (and thus must not reference symbols named only in the template). */
static inline int
never_used(int x)
{
	int r;

	asm volatile("call __no_such_symbol_xyz\n\tmovl %1, %0"
	             : "=r"(r) : "r"(x));
	return r;
}

int
main(void)
{
	return 0;
}
