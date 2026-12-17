#define DO_PRAGMA(x) _Pragma(#x)
#define UNROLL _Pragma("GCC unroll 4")

UNROLL
DO_PRAGMA(GCC diagnostic push)
DO_PRAGMA(GCC visibility push(hidden))

int f(int x)
{
	DO_PRAGMA(GCC diagnostic pop)
	return x + 1;
}
