/* Basic hosted C smoke test replacing the old infinite-loop placeholder. */
static int
fib(int n)
{
	int a = 0, b = 1;

	while (n-- > 0) {
		int t = a + b;
		a = b;
		b = t;
	}
	return a;
}

static long
sum(const long *p, int n)
{
	long s = 0;
	int i;

	for (i = 0; i < n; i++)
		s += p[i];
	return s;
}

static int global = 7;

int
main(void)
{
	long a[3] = {1, 2, 3};
	char buf[4] = "abc";
	int x = 0, i;

	for (i = 0; i < 10; i++)
		x += i;
	if (fib(10) != 55)
		return 1;
	if (sum(a, 3) != 6)
		return 2;
	if (global + x != 52)
		return 3;
	if (buf[0] != 'a' || buf[2] != 'c' || buf[3] != 0)
		return 4;
	return 0;
}
