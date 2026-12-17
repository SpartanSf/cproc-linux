/*
 * Frontend inlining of functions with asm "i" operands:
 *  - only the parameter's own expression is copied, not the rest of the
 *    call argument list (sibling link),
 *  - a materialised parameter keeps its incoming constant for an asm input
 *    that is evaluated before a later assignment,
 *  - an unnamed parameter's argument is still evaluated,
 *  - constant-propagating recursion terminates and still inlines,
 *  - #pragma / _Pragma inside a captured body is not replayed,
 *  - an unused inline body with a violating asm immediate is silent,
 *  - a const local copied to another local still folds.
 */
extern int printf(const char *, ...);

#define CHECK(c) do { if (!(c)) { printf("asm_imm_inline: line %d: %s\n", __LINE__, #c); ++errors; } } while (0)

static int errors;
static int counter;

static inline int two(int x, int y)
{
	__asm__ volatile("" :: "i"(x));
	__asm__ volatile("" :: "i"(y));
	return x + y;
}

/* y is unused by the body; evaluating counter++ exactly once matters. */
static inline int sibling(int x, int y)
{
	__asm__ volatile("" :: "i"(x));
	(void)y;
	return x;
}

static inline int modified(int bit, int *p)
{
	__asm__ volatile("addl %0, (%1)" :: "i"(bit), "r"(p) : "memory");
	bit = 9;
	return bit;
}

static inline int unnamed(int x, int ignored)
{
	__asm__ volatile("" :: "i"(x));
	return x;
}

static inline int unnamed2(int ignored, int x)
{
	__asm__ volatile("" :: "i"(x));
	return x;
}

static inline __attribute__((always_inline)) int rec(int x)
{
	__asm__ volatile("" :: "i"(x));
	return x ? rec(x - 1) + 1 : 0;
}

static inline int prag(int x)
{
#pragma GCC diagnostic ignored "-Wunused"
	__asm__ volatile("" :: "i"(x));
	return x;
}

static inline int pragop(int x)
{
	_Pragma("GCC diagnostic ignored \"-Wunused\"")
	__asm__ volatile("" :: "i"(x));
	return x;
}

/* never called: must not emit a diagnostic */
static inline int unused(int *p)
{
	int k = 3;

	__asm__ volatile("addl %0, (%1)" :: "i"(k), "r"(p) : "memory");
	k = 9;
	return k;
}

static inline int constcopy(void)
{
	const int k = 3;
	int y = k;
	int z = 0;

	__asm__ volatile("addl %1, %0" : "+r"(z) : "i"(y));
	return z;
}

int main(void)
{
	int v = 1;

	CHECK(two(3, 4) == 7);

	counter = 0;
	CHECK(sibling(3, counter++) == 3);
	CHECK(counter == 1);

	v = 1;
	CHECK(modified(3, &v) == 9);
	CHECK(v == 4);

	counter = 0;
	CHECK(unnamed(3, counter++) == 3);
	CHECK(counter == 1);

	counter = 0;
	CHECK(unnamed2(counter++, 3) == 3);
	CHECK(counter == 1);

	CHECK(rec(4) == 4);
	CHECK(prag(5) == 5);
	CHECK(pragop(6) == 6);
	CHECK(constcopy() == 3);

	if (errors) {
		printf("asm_imm_inline: %d failure(s)\n", errors);
		return 1;
	}
	return 0;
}
