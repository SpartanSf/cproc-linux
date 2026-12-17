/*
 * The _Pragma operator (C99 6.10.9) is evaluated during preprocessing and
 * produces no tokens.  This dialect accepts and ignores pragmas, so the
 * operator must simply disappear from the token stream, both at file scope
 * (the kernel's unroll.h/diag macros) and inside function bodies.
 */
#define STRINGIFY(x) #x
#define DO_PRAGMA(x) _Pragma(#x)
#define UNROLL _Pragma("GCC unroll 4")

UNROLL
DO_PRAGMA(GCC diagnostic push)
DO_PRAGMA(GCC visibility push(hidden))

static int add(int a, int b)
{
	return a + b;
}

DO_PRAGMA(GCC visibility pop)

static int chain(void)
{
	int r = 0;
	int r2;

	DO_PRAGMA(GCC diagnostic push)
	r2 = add(add(1, 2), 3);
	DO_PRAGMA(GCC diagnostic pop)
	r = r2 + add(4, 5);
	return r;
}

int main(void)
{
	if (chain() != 15)
		return 1;
	/* The macro must also work where a single token is expected. */
	return 0 UNROLL;
}
