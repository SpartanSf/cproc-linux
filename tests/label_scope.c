static int f(int x)
{
	__label__ out;
	int r = 0;
	if (x)
		goto out;
	r = 5;
out:
	return r;
}

static int g(void)
{
	int r = 0;
	({ __label__ done; int y = 1; if (y) goto done; y = 2; done: r = y; });
	return r;
}

int main(void)
{
	if (f(0) != 5 || f(1) != 0) return 1;
	if (g() != 1) return 2;
	return 0;
}
