/* Volatile side effects: constret inline helpers must not be folded away
 * when they contain volatile accesses/asm, and volatile aggregate/source
 * copies must be emitted correctly. */
static int seen;
static int seen2;
static int seen_asm;

static inline int helper_vol(void)
{
	volatile int x = 123;
	x = 124;
	seen = x;
	return 5;
}

static inline int helper_asm(void)
{
	asm volatile("nop" ::: "memory");
	seen_asm++;
	return 6;
}

static inline int helper_pure(void)
{
	int x = 4;
	(void)x;
	return 5;
}

struct S { int x; int y; };
static volatile struct S vs;
static struct S plain;
struct V { volatile int x; int y; };
static struct V v1, v2;
struct Big { int a[20]; };
static volatile struct Big bigv;
static struct Big bigp;

int main(void)
{
	vs.x = 11;
	vs.y = 22;
	plain.x = 33;
	plain.y = 44;
	v1.x = 55;
	v1.y = 66;

	if (helper_vol() != 5 || seen != 124) return 1;
	if (helper_asm() != 6 || seen_asm != 1) return 2;
	if (helper_pure() != 5) return 3;

	plain = vs;
	if (plain.x != 11 || plain.y != 22) return 4;
	vs = plain;
	if (vs.x != 11 || vs.y != 22) return 5;
	v2 = v1;
	if (v2.x != 55 || v2.y != 66) return 6;
	bigv.a[3] = 77;
	bigp = bigv;
	if (bigp.a[3] != 77) return 7;
	seen2 = plain.x;
	(void)seen2;
	return 0;
}
