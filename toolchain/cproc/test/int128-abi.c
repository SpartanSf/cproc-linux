typedef unsigned long long u64;
typedef unsigned __int128 u128;

/* __int128 is a two-word aggregate: passed in two integer registers and
 * returned in rax:rdx, i.e. the SysV __int128 ABI. */

union halves {
	u128 full;
	struct {
		u64 low, high;
	};
};

u128 call(u128 a, u64 b, u128 c);
u128 global;
static const u128 constant = ((u128)1 << 100) + 7;

u128 forward(u128 a, u64 b, u128 c)
{
	return call(a, b, c);
}

u128 pick(u128 a, u128 b)
{
	return a > b ? a : b;
}

u128 load(const u128 *p)
{
	return *p;
}

void store(u128 *p, u128 v)
{
	*p = v;
}

u128 getglobal(void)
{
	return global;
}

u128 getconst(void)
{
	return constant;
}

u128 overlay(u128 v)
{
	union halves h = { .full = v };

	h.low += h.high;
	return h.full;
}

u64 asmhalves(u128 v)
{
	union halves h = { .full = v };
	u64 lo = h.low, hi = h.high;

	__asm__ volatile("" : "+a" (lo), "+d" (hi) : "b" (1ull), "c" (2ull) : "memory");
	return lo + hi;
}

u128 asmmem(u128 *p)
{
	u128 v = *p;

	__asm__ volatile("" : "+m" (*p) : : "memory");
	return v;
}

struct holder {
	char pad;
	u128 value;
};

u128 member(struct holder *h)
{
	return h->value;
}

/* a 16-byte aligned __int128 member must give the enclosing struct the
 * same layout in QBE's type system as in cproc's */
struct pair {
	u128 value;
	u64 tail;
};

struct pair mkpair(u128 v, u64 t);
u128 pairsum(struct pair p);

struct pair roundtrip(u128 v, u64 t)
{
	struct pair p = mkpair(v, t);

	return p;
}

u128 sumpair(struct pair p)
{
	return pairsum(p);
}
