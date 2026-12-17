/* Regression tests for the cproc-linux inliner/codegen additions:
 * CFG cloning (branches, phis, multiple returns), rotate folding,
 * large constant addresses, and GNU used attribute retention. */

static inline unsigned ror32(unsigned x, unsigned s)
{
	return (x >> (s & 31)) | (x << ((-s) & 31));
}

static inline int sign(int x)
{
	return x < 0 ? -1 : x > 0 ? 1 : 0;
}

static inline unsigned classify(int x)
{
	if (x < 0)
		return 11;
	if (x == 0)
		return 22;
	return 33;
}

static inline unsigned sum_to(unsigned n)
{
	unsigned i, s = 0;

	for (i = 0; i < n; i++)
		s += i;
	return s;
}

static inline int swap_ptr(int *p)
{
	int t = *p;

	*p = 7;
	return t;
}

static void __attribute__((used)) keep_used(void)
{
	/* must remain emitted despite having no C reference */
}

static unsigned long high_const(unsigned long x)
{
	return (unsigned long)((char *)0xffff8880000a0000UL + x);
}

int main(void)
{
	int v = 3;
	unsigned i;

	if (ror32(0x12345678U, 8) != 0x78123456U)
		return 1;
	if (ror32(0x80000001U, 1) != 0xc0000000U)
		return 2;
	for (i = 0; i < 32; i++)
		if (ror32(0xdeadbeefU, i) != (i ? ((0xdeadbeefU >> i) | (0xdeadbeefU << (32 - i))) : 0xdeadbeefU))
			return 3;
	if (sign(-7) != -1 || sign(0) != 0 || sign(9) != 1)
		return 4;
	if (classify(-1) != 11 || classify(0) != 22 || classify(5) != 33)
		return 5;
	if (sum_to(10) != 45 || sum_to(0) != 0)
		return 6;
	if (swap_ptr(&v) != 3 || v != 7)
		return 7;
	if (high_const(0x1234UL) != 0xffff8880000a1234UL)
		return 8;
	(void)keep_used;
	return 0;
}
