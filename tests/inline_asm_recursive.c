/*
 * Negative: a constant-propagating recursive inline function would expand
 * forever.  The compiler must diagnose it, not overflow its own stack.
 */
static inline __attribute__((always_inline)) int rec(int x)
{
	__asm__ volatile("" :: "i"(x));
	return rec(x);
}

int main(void)
{
	return rec(3);
}
