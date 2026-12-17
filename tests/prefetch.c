/* __builtin_prefetch must evaluate the side effects of its arguments. */
static int f(int *p)
{
	int x = 0;
	__builtin_prefetch((void *)(p + x++));
	return x;
}

static int g(int v)
{
	__builtin_prefetch((void *)&v, 0, 3);
	return v;
}

int main(void)
{
	int a[2] = {0, 0};

	if (f(a) != 1) return 1;
	if (g(5) != 5) return 2;
	return 0;
}
