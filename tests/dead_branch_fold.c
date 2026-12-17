/*
 * Value-based dead-branch elimination.  cproc does not fold every C
 * expression itself (e.g. `x &= 0` from IS_ENABLED() macros), so QBE must
 * fold integer identities, stored constants loaded later, and branches
 * whose condition becomes constant after copy/phi propagation or inlining
 * a helper with constant arguments.
 *
 * The unreachable code calls undefined `dead_reference`; the link fails
 * if any such call survives.
 */
extern int dead_reference(void);

static int never_called(void)
{
	return dead_reference();
}

/* Identity folding on compound assignments. */
int mask_zero(int x)
{
	int v = 0, r;

	x &= 0;
	if (x)
		r = never_called();
	else
		r = 1;
	v |= 0;
	v = v & -1;
	v ^= 0;
	v = v * 1;
	v = v + 0;
	v = v - 0;
	v = v << 0;
	return r + v;
}

/* The same shape cproc emits for a parameter that is masked at entry:
 * alloc/store/load around a constant-folded identity. */
int slot_mask(int frame)
{
	int live = 0;

	frame &= 0;
	live |= 0;
	if (frame)
		return never_called();
	return live;
}

/* A branch on a phi whose incoming values are all the same constant. */
int phi_const(int c)
{
	int v;

	if (c)
		v = 3;
	else
		v = 3;
	if (v)
		return 4;
	return never_called();
}

/* A switch on a constant after a helper was inlined with constant
 * arguments (the shape of the kernel's scoped seqlock helper). */
static inline __attribute__((always_inline)) int pick(int target)
{
	switch (target) {
	case 1:
		return never_called();
	case 2:
		return 7;
	default:
		return never_called();
	}
}

int call_pick(void)
{
	return pick(2);
}

int main(void)
{
	if (mask_zero(5) != 1)
		return 1;
	if (slot_mask(5) != 0)
		return 2;
	if (phi_const(0) != 4 || phi_const(1) != 4)
		return 3;
	if (call_pick() != 7)
		return 4;
	return 0;
}
