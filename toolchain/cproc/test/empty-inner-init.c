struct inner { int a; long b; };
struct outer { struct inner in; int tail; };

struct outer whole = { { } };
struct outer tail = { { }, 7 };

int f(void)
{
	struct outer o = { { } };

	return o.in.a + o.in.b + o.tail;
}
