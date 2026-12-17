/*
 * Empty inner initializers, as used by the kernel:
 *	struct outer o = { { } };		all-zero, no initializer list
 *	struct outer o = { { }, 7 };		explicit second member
 * struct outer o = { { .a = 1 } };		designated inside braces
 * An empty brace pair zero-initializes the subobject it applies to.
 */
struct inner {
	int a;
	long b[2];
};

struct outer {
	struct inner in;
	unsigned long tail;
};

static struct outer all_zero = { { } };
static struct outer with_tail = { { }, 7 };
static struct outer designated = { { .a = 1 } };
static struct outer nested_array[2] = { { { } }, { { }, 2 } };

static struct outer local_zero(void)
{
	struct outer o = { { } };

	return o;
}

static struct outer local_tail(void)
{
	struct outer o = { { }, 9 };

	return o;
}

int main(void)
{
	struct outer a = local_zero();
	struct outer b = local_tail();

	if (all_zero.in.a || all_zero.in.b[0] || all_zero.in.b[1] ||
	    all_zero.tail)
		return 1;
	if (with_tail.in.a || with_tail.in.b[1] || with_tail.tail != 7)
		return 2;
	if (designated.in.a != 1 || designated.in.b[0] || designated.in.b[1] ||
	    designated.tail)
		return 3;
	if (nested_array[0].in.a || nested_array[0].tail)
		return 4;
	if (nested_array[1].in.a || nested_array[1].tail != 2)
		return 5;
	if (a.in.a || a.in.b[0] || a.in.b[1] || a.tail)
		return 6;
	if (b.in.a || b.in.b[1] || b.tail != 9)
		return 7;
	return 0;
}
