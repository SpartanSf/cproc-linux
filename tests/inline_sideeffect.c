/* Regression test for inline const/void stub classification:
 * - pure ops on parameters may be dropped in a constant/void-return stub,
 * - but writes/reads through pointer parameters (even spilled to local
 *   slots) are side effects and must never be folded away. */
struct pair { long a, b; };

static int fail;

static void
check(int cond, int line)
{
	if (!cond)
		fail = line;
}

static inline void
set_first(struct pair *p, long v)
{
	p->a = v;
}

static inline void
swap_pair(struct pair *p)
{
	long t = p->a;

	p->a = p->b;
	p->b = t;
}

static inline int
zero_helper(const long *p)
{
	(void)p;
	return 0;
}

static inline int
always_false(const struct pair *p)
{
	return zero_helper(&p->a);
}

static inline void
local_compute(long x)
{
	long a = x + 1;
	long b = a * 3;

	(void)b;
}

int
main(void)
{
	struct pair p = {1, 2};

	set_first(&p, 5);
	check(p.a == 5, 1);
	swap_pair(&p);
	check(p.a == 2 && p.b == 5, 2);
	check(always_false(&p) == 0, 3);
	local_compute(7);
	return fail;
}
