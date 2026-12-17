/* Regression tests for native kernel-style user-copy asm lowering:
 * copy_user_generic rep movsb and __clear_user rep stosb variants. */
register unsigned long csp asm("rsp");

static int fail;

/* Link-only stubs referenced from ALTERNATIVE replacement sections.  The
 * replacement path is never active in this userspace test. */
unsigned long
rep_movs_alternative(void *to, const void *from, unsigned long len)
{
	(void)to;
	(void)from;
	return len;
}

unsigned long
rep_stos_alternative(void *to, unsigned long len)
{
	(void)to;
	return len;
}

static unsigned long
my_copy_user(void *to, const void *from, unsigned long len)
{
	asm volatile(
		"rep movsb\n"
		"# rep_movs_alternative __ex_table\n"
		: "+c"(len), "+D"(to), "+S"(from), "+r"(csp)
		:
		: "memory", "rax");
	return len;
}

static unsigned long
my_clear_user(void *addr, unsigned long len)
{
	asm volatile(
		"rep stosb\n"
		"# rep_stos_alternative __ex_table\n"
		: "+c"(len), "+D"(addr), "+r"(csp)
		: "a"(0));
	return len;
}

int
main(void)
{
	unsigned char src[64];
	unsigned char dst[64];
	unsigned char zero[64];
	unsigned long r;
	int i;

	for (i = 0; i < 64; i++) {
		src[i] = (unsigned char)(i * 7 + 3);
		dst[i] = 0xa5;
		zero[i] = 0xff;
	}
	r = my_copy_user(dst, src, sizeof src);
	if (r != 0)
		fail = 1;
	for (i = 0; i < 64; i++)
		if (dst[i] != src[i])
			fail = 2;

	r = my_clear_user(zero, sizeof zero);
	if (r != 0)
		fail = 3;
	for (i = 0; i < 64; i++)
		if (zero[i] != 0)
			fail = 4;

	/* Zero length must leave surrounding bytes untouched. */
	dst[0] = 0x11;
	dst[63] = 0x22;
	r = my_copy_user(dst + 1, src, 0);
	if (r != 0 || dst[0] != 0x11 || dst[63] != 0x22)
		fail = 5;
	return fail;
}
