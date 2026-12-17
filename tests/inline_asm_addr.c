/*
 * Negative: an inline function whose body needs a constant argument cannot
 * be referenced out of line.  Taking its address must produce a diagnostic
 * (deferred because it is only an error if the symbol is emitted), not an
 * undefined symbol at link time.
 */
static inline __attribute__((always_inline)) int leaf(int x)
{
	__asm__ volatile("" :: "i"(x));
	return x + 1;
}

int (*fp)(int) = leaf;

int main(void)
{
	return fp(3) == 4 ? 0 : 1;
}
