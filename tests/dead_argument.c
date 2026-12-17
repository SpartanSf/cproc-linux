/*
 * Dead argument elision: a direct call to a function defined in the same
 * translation unit that never reads a parameter can pass any value for it.
 * The value is not computed, so the object must not reference
 * dead_reference at all; the link in tests/self-test.sh would fail if the
 * pass did not run (the array is never defined).  Read parameters must
 * still receive their real values.
 */
extern int dead_reference[];

__attribute__((noinline))
static int ignores_params(int *unused, int *used)
{
	return used ? *used : 0;
}

__attribute__((noinline))
static int ignores_all(int *unused, long also_unused)
{
	return 5;
}

int main(void)
{
	int local = 7;

	if (ignores_params(dead_reference, &local) != 7)
		return 1;
	if (ignores_all(dead_reference, local) != 5)
		return 2;
	return 0;
}
