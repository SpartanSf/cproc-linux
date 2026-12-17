/*
 * __int128: frontend type, 64<->128 conversions, arithmetic, comparisons,
 * the two-word aggregate ABI, and 16-byte memory operands.
 *
 * Exits non-zero on any mismatch, so self-test.sh can just run it.
 *
 * Deliberately no <stdio.h>: host glibc headers are not cproc-parseable.
 */
extern int printf(const char *, ...);
extern void *memset(void *, int, unsigned long);

typedef unsigned long long u64;
typedef long long s64;
typedef unsigned __int128 u128;
typedef __int128 s128;

#define CHECK(c) do { if (!(c)) { printf("int128: check failed line %d: %s\n", __LINE__, #c); ++errors; } } while (0)

static int errors;

static u64 rng = 0x9e3779b97f4a7c15ull;
static u64 nextrand(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return rng;
}

static u128 mk(u64 hi, u64 lo)
{
	return ((u128)hi << 64) | lo;
}

static u64 hi64(u128 v) { return (u64)(v >> 64); }
static u64 lo64(u128 v) { return (u64)v; }

/* reference high word of a 64x64 product, using only 32-bit pieces */
static u64 refmulhi(u64 a, u64 b)
{
	u64 al = (unsigned)a, ah = a >> 32, bl = (unsigned)b, bh = b >> 32;
	u64 p0 = al * bl, p1 = al * bh, p2 = ah * bl, p3 = ah * bh;
	u64 mid = (p0 >> 32) + (unsigned)p1 + (unsigned)p2;

	return p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
}

/* the kernel's mul_u64_u32_shr() native path (include/linux/math64.h) */
static u64 kernel_mul_shr(u64 a, unsigned mul, unsigned int shift)
{
	return (u64)(((unsigned __int128)a * mul) >> shift);
}

/* the kernel's div64.c widening multiply */
static void kernel_div64_product(u64 a, u64 b, u64 *lo, u64 *hi)
{
	u128 prod = (u128)a * b;

	*lo = prod;
	*hi = prod >> 64;
}

static u128 pass3(u128 a, u64 b, u128 c)
{
	return (a + b) ^ (c - b);
}

static u128 id(u128 v) { return v; }

static u128 g = ((u128)0x0123456789abcdefull << 64) | 0xfedcba9876543210ull;
static const u128 cst = ((u128)1 << 100) + 7;

union halves {
	u128 full;
	struct {
		u64 low, high;
	};
};

static void test_layout(void)
{
	CHECK(sizeof(u128) == 16);
	CHECK(_Alignof(u128) == 16);
	CHECK(__alignof__(u128) == 16);
	CHECK(sizeof(s128) == 16);
	CHECK(sizeof(union halves) == 16);
	CHECK(_Alignof(union halves) == 16);

	{
		struct {
			char c;
			u128 v;
		} s;
		CHECK((char *)&s.v - (char *)&s == 16);
		CHECK(sizeof s == 32);
	}
}

static void test_conversions(void)
{
	u64 v = 0xdeadbeef12345678ull;

	CHECK(lo64((u128)v) == v);
	CHECK(hi64((u128)v) == 0);
	CHECK(hi64((u128)-1) == ~0ull);          /* signed source sign-extends */
	CHECK(lo64((u128)(s64)-2) == ~0ull - 1);
	CHECK(hi64((u128)(s64)-2) == ~0ull);
	CHECK(lo64((u128)(unsigned char)0xff) == 0xff); /* unsigned source zero-extends */
	CHECK(hi64((u128)(unsigned char)0xff) == 0);
	CHECK((u64)mk(0x100000002ull, 0x300000004ull) == 0x300000004ull);
	CHECK((unsigned)mk(0, 0x1122334455667788ull) == 0x55667788u);
	CHECK((s128)-1 == (s128)mk(~0ull, ~0ull));
	CHECK((u128)1 << 100 == cst - 7);
	CHECK(hi64(g) == 0x0123456789abcdefull);
	CHECK(lo64(g) == 0xfedcba9876543210ull);
}

static u128 add128(u128 a, u128 b) { return a + b; }
static u128 sub128(u128 a, u128 b) { return a - b; }

static void test_ops(void)
{
	u128 one = mk(0, 1);
	u128 max = mk(~0ull, ~0ull);
	u128 x = mk(0x0000000000000001ull, ~0ull); /* lo all ones, hi 1 */
	int i;

	CHECK(add128(one, one) == 2);
	CHECK(add128(max, one) == 0);
	CHECK(sub128(mk(1, 0), one) == mk(0, ~0ull));
	CHECK(lo64(mk(0, ~0ull) + one) == 0);
	CHECK(hi64(mk(0, ~0ull) + one) == 1);

	CHECK(-one == max);
	CHECK(~one == mk(~0ull, ~0ull - 1));

	CHECK((x & mk(0, 0xff)) == mk(0, 0xff));
	CHECK((x | mk(1, 0)) == mk(1, ~0ull));
	CHECK((x ^ mk(1, 0)) == mk(0, ~0ull));

	/* shifts: constant amounts */
	CHECK(mk(0, 1) << 64 == mk(1, 0));
	CHECK(mk(0, 1) << 65 == mk(2, 0));
	CHECK(mk(1, 0) >> 64 == 1);
	CHECK(mk(1, 0) >> 65 == 0);
	CHECK((mk(0x8000000000000000ull, 0) >> 127) == 1);
	CHECK((mk(0x8000000000000000ull, 0) >> 63) == mk(1, 0));
	CHECK((mk(0, 0x8000000000000000ull) >> 63) == 1);
	CHECK((x >> 1) == mk(0, ~0ull));
	CHECK(x << 0 == x);
	CHECK(x >> 0 == x);

	/* shifts: variable amounts must match the constant ones */
	for (i = 0; i < 128; i += 7) {
		volatile int n = i;
		int m = 127 - i;
		volatile int k = m;

		CHECK((mk(0x123456789abcdefull, 0x0fedcba987654321ull) >> n) ==
		      (mk(0x123456789abcdefull, 0x0fedcba987654321ull) >> i));
		CHECK((mk(0x123456789abcdefull, 0x0fedcba987654321ull) << n) ==
		      (mk(0x123456789abcdefull, 0x0fedcba987654321ull) << i));
		CHECK((mk(3, 0) >> k) == (mk(3, 0) >> m));
	}

	/* signed right shift is arithmetic */
	CHECK(((s128)mk(~0ull, ~0ull) >> 64) == -1);
	CHECK(((s128)mk(0x8000000000000000ull, 0) >> 64) ==
	      (s128)mk(0xffffffffffffffffull, 0x8000000000000000ull));
	CHECK(((s128)mk(0, 0x8000000000000000ull) >> 1) == mk(0, 0x4000000000000000ull));

	/* increment/decrement and compound assignment */
	{
		u128 v = mk(0, ~0ull);
		u128 old = v++;
		CHECK(old == mk(0, ~0ull));
		CHECK(v == mk(1, 0));
		CHECK(--v == mk(0, ~0ull));
		v = mk(0, 1);
		v += x;
		CHECK(v == mk(2, 0));
		v -= mk(1, 0);
		CHECK(v == mk(1, 0));
		v -= mk(1, 0);
		CHECK(v == 0);
		v = 1;
		v <<= 64;
		CHECK(v == mk(1, 0));
		v >>= 32;
		CHECK(v == mk(0, 0x100000000ull));
	}
}

static void test_compare(void)
{
	u128 a = mk(1, 0), b = mk(1, 1), c = mk(2, 0);
	s128 sa = (s128)a, sb = (s128)-1, sc = (s128)b;

	CHECK(a < b);
	CHECK(b < c);
	CHECK(c > b);
	CHECK(a <= a);
	CHECK(a >= a);
	CHECK(a != b);
	CHECK(!(a == b));
	CHECK(a == mk(1, 0));
	CHECK(sa > sb);
	CHECK(sc > 0);
	CHECK(sb < 0);
	CHECK((s128)mk(~0ull, 0) < 0);
	CHECK(!((u128)mk(~0ull, 0) < 0));

	if (b)
		CHECK(1);
	else
		CHECK(0);
	if (mk(0, 0))
		CHECK(0);
	if (!mk(0, 0))
		CHECK(1);
	CHECK((b && 1) == 1);
	CHECK((mk(0, 0) || 1) == 1);
	CHECK(!!b == 1);
}

static void test_mul(void)
{
	u64 vals[] = {0, 1, 2, 3, 0xffffffffull, 0x100000000ull,
	              0x123456789abcdefull, 0x8000000000000000ull,
	              0xffffffffffffffffull, 123456789};
	int n = (int)(sizeof vals / sizeof vals[0]);
	int i, j;

	for (i = 0; i < n; i++) {
		for (j = 0; j < n; j++) {
			u64 a = vals[i], b = vals[j];
			u128 p = (u128)a * b;
			u64 lo, hi;

			CHECK(lo64(p) == a * b);
			CHECK(hi64(p) == refmulhi(a, b));
			kernel_div64_product(a, b, &lo, &hi);
			CHECK(lo == lo64(p) && hi == hi64(p));
			CHECK((u64)(((u128)a * b) >> 64) == refmulhi(a, b));
		}
	}
	for (i = 0; i < 200; i++) {
		u64 a = nextrand(), b = nextrand();
		unsigned mul = (unsigned)nextrand();
		unsigned sh = (unsigned)nextrand() & 63;
		u128 p = (u128)a * b;
		u64 hi = hi64(p), lo = lo64(p);
		u64 want = (u64)((((u128)a * mul) >> sh));

		CHECK(hi == refmulhi(a, b));
		CHECK(lo == a * b);
		CHECK(kernel_mul_shr(a, mul, sh) == want);
	}
}

static void test_aggregate_abi(void)
{
	u128 a = g, b = mk(0, 5);

	CHECK(id(a) == a);
	CHECK(pass3(a, 9, b) == ((a + 9) ^ (b - 9)));
	CHECK(hi64(pass3(a, 9, b)) == hi64((a + 9) ^ (b - 9)));
}

static void test_storage(void)
{
	union halves h;
	u128 arr[3];
	u128 *p = &arr[1];

	h.full = g;
	CHECK(h.low == lo64(g));
	CHECK(h.high == hi64(g));
	h.low = 7;
	h.high = 8;
	CHECK(h.full == mk(8, 7));

	/* 16-byte object as an asm memory operand */
	__asm__ volatile("" : "+m" (h.full) : : "memory");
	CHECK(h.full == mk(8, 7));
	__asm__ volatile("" : "+m" (h) : : "memory");
	CHECK(h.full == mk(8, 7));

	/* asm operands on the halves, as arch_cmpxchg128 does */
	{
		u64 lo = h.low, hi = h.high;
		__asm__ volatile("" : "+a" (lo), "+d" (hi) : "b" (7ull), "c" (8ull));
		CHECK(lo == 7 && hi == 8);
	}

	arr[0] = 1;
	arr[1] = g;
	arr[2] = mk(0, ~0ull);
	CHECK(*p == g);
	CHECK(hi64(p[1]) == 0);
	CHECK(lo64(p[1]) == ~0ull);
	CHECK(sizeof arr == 48);

	CHECK(cst == mk(1ull << 36, 7));
}

static u128 gcount;

static void test_struct_member(void)
{
	struct wrap {
		char c;
		u128 v;
		u64 tail;
	} w;
	struct pair {
		u128 v;
		u64 tail;
	} p;

	CHECK(sizeof(struct wrap) == 48);
	CHECK(_Alignof(struct wrap) == 16);
	memset(&w, 0, sizeof w);
	CHECK((char *)&w.v - (char *)&w == 16);
	CHECK((char *)&w.tail - (char *)&w == 32);
	w.c = 1;
	w.v = mk(2, 3);
	w.tail = 4;
	CHECK(w.v == mk(2, 3));

	CHECK(sizeof(struct pair) == 32);
	p.v = mk(5, 6);
	p.tail = 7;
	CHECK(p.v == mk(5, 6));
	CHECK(p.tail == 7);
}

/* structs containing __int128, passed and returned by value */
struct pair2 {
	u128 v;
	u64 tail;
};

static struct pair2 mkpair2(u128 v, u64 t)
{
	struct pair2 p;

	p.v = v;
	p.tail = t;
	return p;
}

static u128 pairsum2(struct pair2 p)
{
	return p.v + p.tail;
}

static void test_struct_abi(void)
{
	struct pair2 p = mkpair2(mk(0x1111, 0x2222), 9);

	CHECK(p.v == mk(0x1111, 0x2222));
	CHECK(p.tail == 9);
	CHECK(pairsum2(p) == mk(0x1111, 0x222b));
}

static void test_ternary(void)
{
	u128 a = mk(5, 6), b = mk(7, 8);

	gcount = a > b ? a : b;
	CHECK(gcount == b);
	gcount = a < b ? a : b;
	CHECK(gcount == a);
}

int main(void)
{
	test_layout();
	test_conversions();
	test_ops();
	test_compare();
	test_mul();
	test_aggregate_abi();
	test_storage();
	test_struct_member();
	test_struct_abi();
	test_ternary();

	if (errors) {
		printf("int128: %d failure(s)\n", errors);
		return 1;
	}
	printf("int128: ok\n");
	return 0;
}
