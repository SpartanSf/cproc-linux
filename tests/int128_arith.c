/*
 * __int128 in ordinary integer contexts.
 *
 * __int128 is not a PROPINT type (it is a 16-byte aggregate), so every
 * integer context that accepts it has to say so explicitly: pointer
 * arithmetic and subscripts, shift counts, null pointer constants,
 * __builtin_choose_expr, constant multiplication (which must use the low
 * 32x32 product for the middle word), and _Bool conversion (which must look
 * at both words).  Exits non-zero on any mismatch.
 */
extern int printf(const char *, ...);

typedef __int128 s128;
typedef unsigned __int128 u128;
typedef unsigned long long u64;

#define CHECK(c) do { if (!(c)) { printf("int128_arith: line %d: %s\n", __LINE__, #c); ++errors; } } while (0)

static int errors;
static int arr[8] = {0, 1, 2, 3, 4, 5, 6, 7};

/* Folded by the frontend: must use the 32x32 low product for the middle
 * word, not the full 64-bit low product. */
static u128 constmul = (u128)0xffffffffffffffffull * (u128)0xffffffffffffffffull;

static u128 mul_const(u64 a, u64 b)
{
	return (u128)a * b;
}

static void test_pointer_arith(void)
{
	s128 i = 3;
	u128 u = 5;
	int *p = arr;

	CHECK(*(p + i) == 3);
	CHECK(*(p + i + 1) == 4);
	CHECK(*(p + u) == 5);
	CHECK(p[i] == 3);
	CHECK(i[p] == 3);
	CHECK(arr[(s128)6] == 6);
	CHECK((p + i) - p == 3);
	CHECK(p + (s128)0 == arr);
	CHECK(p + (u128)-1 == p - 1);
}

static void test_shift_and_choose(void)
{
	u128 one = 1;
	s128 n = 3;
	u128 big;
	int z;

	CHECK((one << n) == 8);
	CHECK((one << (s128)64) == ((u128)1 << 64));
	big = (u128)1 << 100;
	CHECK(big != 0);
	CHECK(!__builtin_choose_expr((s128)1, 0, 1));
	CHECK(__builtin_choose_expr((u128)1 << 100, 1, 0));
	CHECK(!__builtin_choose_expr((u128)0, 1, 0));

	z = 0;
	CHECK((int *)(u128)0 == 0);
	CHECK((u128)0 == 0);
	(void)z;
}

static void test_mul_bool(void)
{
	u128 c = mul_const(0xffffffffffffffffull, 0xffffffffffffffffull);
	u128 x = (u128)1 << 100;
	_Bool bt = (_Bool)x;
	_Bool bf = (_Bool)(u128)0;
	_Bool bh = (_Bool)((u128)1 << 64);
	u64 hi = c >> 64;
	u64 lo = (u64)c;

	/* (2^64 - 1)^2 = 2^128 - 2^65 + 1 */
	CHECK(lo == 1);
	CHECK(hi == 0xfffffffffffffffeull);
	CHECK((u64)constmul == 1);
	CHECK((u64)(constmul >> 64) == 0xfffffffffffffffeull);
	CHECK(bt == 1);
	CHECK(bh == 1);
	CHECK(bf == 0);

	/* the same product computed at the call site, not folded */
	{
		u128 a = 0xffffffffffffffffull, b = 0xffffffffffffffffull;
		u128 r = a * b;

		CHECK((u64)(r >> 64) == 0xfffffffffffffffeull);
		CHECK((u64)r == 1);
	}
}

static void test_cond(void)
{
	u128 big = (u128)1 << 100;
	u128 zero = 0;

	CHECK((big ? 1 : 2) == 1);
	CHECK((zero ? 1 : 2) == 2);
}

int main(void)
{
	test_pointer_arith();
	test_shift_and_choose();
	test_mul_bool();
	test_cond();

	if (errors) {
		printf("int128_arith: %d failure(s)\n", errors);
		return 1;
	}
	return 0;
}
