/*
 * Single-call-site inlining of a large local function.
 *
 * A function with one call site in the translation unit is not duplicated
 * by inlining, so QBE inlines it even when it is larger than the usual
 * size limit (the "called once" heuristic).  That is what lets constant
 * arguments reach branches deep in a helper, so the dead branch below
 * disappears and the reference to the undefined `dead_reference` with it.
 */
extern int dead_reference(void);

static int large_helper(int mode, int seed)
{
	int r = seed;
	int i;

	for (i = 0; i < 8; i++)
		r = r * 3 + i;
	/* Enough straight-line work to exceed the default inline budget. */
	r = r * 3 + 1; r = r * 3 + 2; r = r * 3 + 3; r = r * 3 + 4;
	r = r * 3 + 5; r = r * 3 + 6; r = r * 3 + 7; r = r * 3 + 8;
	r = r * 3 + 9; r = r * 3 + 10; r = r * 3 + 11; r = r * 3 + 12;
	r = r * 3 + 13; r = r * 3 + 14; r = r * 3 + 15; r = r * 3 + 16;
	r = r * 3 + 17; r = r * 3 + 18; r = r * 3 + 19; r = r * 3 + 20;
	r = r * 3 + 21; r = r * 3 + 22; r = r * 3 + 23; r = r * 3 + 24;
	r = r * 3 + 25; r = r * 3 + 26; r = r * 3 + 27; r = r * 3 + 28;
	r = r * 3 + 29; r = r * 3 + 30; r = r * 3 + 31; r = r * 3 + 32;
	r = r * 3 + 33; r = r * 3 + 34; r = r * 3 + 35; r = r * 3 + 36;
	r = r * 3 + 37; r = r * 3 + 38; r = r * 3 + 39; r = r * 3 + 40;
	r = r * 3 + 41; r = r * 3 + 42; r = r * 3 + 43; r = r * 3 + 44;
	r = r * 3 + 45; r = r * 3 + 46; r = r * 3 + 47; r = r * 3 + 48;
	r = r * 3 + 49; r = r * 3 + 50; r = r * 3 + 51; r = r * 3 + 52;
	if (mode == 0)
		return dead_reference();
	return r;
}

/* The only call site: mode is a constant, so the branch is dead. */
int call_large(int seed)
{
	return large_helper(1, seed);
}

int main(void)
{
	if (call_large(0) == 0)
		return 1;
	return 0;
}
