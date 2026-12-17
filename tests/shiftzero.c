/* Regression: (x << y) == 0 / (x >> y) == 0 must not rely on stale x86
 * flags when the masked shift count is zero. */
static int fail;

static void
ck(int cond, int code)
{
	if (!cond && !fail)
		fail = code;
}

__attribute__((noinline))
static int
wf(unsigned x, unsigned y)
{
	return ((x >> y) == 0) ? 1 : 2;
}

__attribute__((noinline))
static int
wg(unsigned x, unsigned y)
{
	return ((x << y) == 0) ? 1 : 2;
}

__attribute__((noinline))
static int
ws(int x, unsigned y)
{
	return ((x >> y) == 0) ? 1 : 2;
}

__attribute__((noinline))
static int
lf(unsigned long x, unsigned y)
{
	return ((x >> y) == 0) ? 1 : 2;
}

__attribute__((noinline))
static int
lg(unsigned long x, unsigned y)
{
	return ((x << y) == 0) ? 1 : 2;
}

__attribute__((noinline))
static int
ls(long x, unsigned y)
{
	return ((x >> y) == 0) ? 1 : 2;
}

__attribute__((noinline))
static int
wi0(unsigned x)
{
	return ((x >> 0) == 0) ? 1 : 2;
}

__attribute__((noinline))
static int
li0(unsigned long x)
{
	return ((x << 0) == 0) ? 1 : 2;
}

int
main(void)
{
	ck(wf(1, 0) == 2, 1);
	ck(wf(1, 1) == 1, 2);
	ck(wf(1, 31) == 1, 3);
	ck(wf(0x80000000u, 31) == 2, 4);
	ck(wf(0, 0) == 1, 5);
	ck(wg(1, 0) == 2, 6);
	ck(wg(1, 1) == 2, 7);
	ck(wg(0x80000000u, 1) == 1, 8);
	ck(wg(1, 31) == 2, 9);
	ck(ws(-1, 0) == 2, 10);
	ck(ws(1, 31) == 1, 11);
	ck(lf(1UL, 0) == 2, 12);
	ck(lf(1UL, 1) == 1, 13);
	ck(lf(1UL, 63) == 1, 14);
	ck(lf(0x8000000000000000UL, 63) == 2, 15);
	ck(lg(1UL, 0) == 2, 16);
	ck(lg(0x8000000000000000UL, 1) == 1, 17);
	ck(lg(1UL, 63) == 2, 18);
	ck(ls(-1L, 0) == 2, 19);
	ck(ls(1L, 63) == 1, 20);
	ck(wi0(1) == 2, 21);
	ck(wi0(0) == 1, 22);
	ck(li0(1UL) == 2, 23);
	ck(li0(0UL) == 1, 24);
	return fail;
}
