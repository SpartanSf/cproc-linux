/* Regression: post-regalloc compare fusion must not treat distinct values
 * that share a physical register as the same comparison. */
static int fail;

static int
all_nonzero(const unsigned char *p)
{
	if (p[0] == 0 || p[1] == 0 || p[2] == 0 || p[3] == 0)
		return 0;
	return 1;
}

static int
none_zero4(unsigned a0, unsigned a1, unsigned a2, unsigned a3)
{
	if (a0 == 0 || a1 == 0 || a2 == 0 || a3 == 0)
		return 0;
	return 1;
}

static int
checks(unsigned x)
{
	int n = 0;

	if (x == 1)
		n += 1;
	if (x == 2)
		n += 2;
	if (x == 3)
		n += 4;
	if (x == 4)
		n += 8;
	return n;
}

int
main(void)
{
	unsigned char a[4] = {1, 0, 1, 1};
	unsigned char b[4] = {1, 1, 1, 1};

	if (all_nonzero(a) != 0)
		fail = 1;
	if (all_nonzero(b) != 1)
		fail = 2;
	if (none_zero4(1, 0, 2, 3) != 0)
		fail = 3;
	if (none_zero4(4, 5, 6, 7) != 1)
		fail = 4;
	if (checks(1) != 1 || checks(2) != 2 || checks(3) != 4 ||
	    checks(4) != 8 || checks(5) != 0)
		fail = 5;
	return fail;
}
