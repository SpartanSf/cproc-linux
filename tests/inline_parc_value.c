/*
 * Inlining a callee with a by-value aggregate parameter must give the
 * callee a private copy.  Binding the parameter to the caller's object
 * lets stores to the parameter mutate the caller's variable, which is
 * observable after the call returns.  Cover a register-sized struct and
 * one larger than the 16-byte argument area.
 */
struct small {
	int a, b;
};

struct large {
	long a, b, c, d, e;
};

static int
small_set(struct small v)
{
	v.a = 99;
	return v.a;
}

static long
large_set(struct large v)
{
	v.a = 99;
	v.e = 77;
	return v.a + v.e;
}

int
main(void)
{
	struct small s = {1, 2};
	struct large l = {1, 2, 3, 4, 5};

	if (small_set(s) != 99)
		return 1;
	if (s.a != 1 || s.b != 2)
		return 2;
	if (large_set(l) != 176)
		return 3;
	if (l.a != 1 || l.b != 2 || l.c != 3 || l.d != 4 || l.e != 5)
		return 4;
	return 0;
}
