/* Regression: folded load memory operand must not be clobbered by the
 * two-address destination copy when the destination aliases base/index. */
static int fail;

static void
ck(int cond, int code)
{
	if (!cond && !fail)
		fail = code;
}

__attribute__((noinline))
int
hadd(int *p, int a, int b)
{
	int r = a + p[b];
	return r + a * 3 + b * 5;
}

__attribute__((noinline))
int
hsub(int *p, int a, int b)
{
	int r = a - p[b];
	return r + a * 3 + b * 5;
}

__attribute__((noinline))
int
hmul(int *p, int a, int b)
{
	int r = a * p[b];
	return r + a * 3 + b * 5;
}

__attribute__((noinline))
int
hxor(int *p, int a, int b)
{
	int r = a ^ p[b];
	return r + a * 3 + b * 5;
}

__attribute__((noinline))
int
himm(int *p, int b)
{
	int r = 7 + p[b];
	return r + b * 11;
}

__attribute__((noinline))
int
hvol(volatile int *p, int a)
{
	int r = a + *p;
	return r + a * 2;
}

int
main(void)
{
	int arr[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	int a = 5, b = 2;
	int v = 13;

	ck(hadd(arr, a, b) == (a + arr[b]) + a * 3 + b * 5, 1);
	ck(hsub(arr, a, b) == (a - arr[b]) + a * 3 + b * 5, 2);
	ck(hmul(arr, a, b) == (a * arr[b]) + a * 3 + b * 5, 3);
	ck(hxor(arr, a, b) == (a ^ arr[b]) + a * 3 + b * 5, 4);
	ck(himm(arr, b) == (7 + arr[b]) + b * 11, 5);
	ck(hvol(&v, a) == (a + v) + a * 2, 6);
	return fail;
}
