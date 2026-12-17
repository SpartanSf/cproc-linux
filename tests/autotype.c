struct S { int a; long b; };

static long twice(long x) { return x * 2; }

int main(void)
{
	__auto_type i = 5;
	__auto_type l = (long)7;
	__auto_type p = &i;
	struct S s = { 3, 4 };
	__auto_type c = s;
	__auto_type r = twice(21);
	if (i != 5 || l != 7 || *p != 5) return 1;
	if (c.a != 3 || c.b != 4) return 2;
	if (r != 42) return 3;
	return 0;
}
