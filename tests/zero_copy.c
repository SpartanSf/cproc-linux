/* Integer zero-materialization and flag-liveness checks (zero copies may
 * use xor instead of mov; flags must remain intact where a branch uses
 * a preceding comparison). */
static long
zero_long(void)
{
	return 0;
}

static int
zero_branch(int x, int y)
{
	long z = 0;

	if (x == 3)
		z = x + y;
	else if (y == 4)
		return 7;
	else
		z = 0;
	return (int)z;
}

static int
zero_cmp(int a, int b)
{
	long z = 0;

	if ((a ^ b) == 0) {
		z = 11;
	} else if (a < b) {
		z = 0;
	} else {
		z = 22;
	}
	return (int)z;
}

int
main(void)
{
	if (zero_long() != 0)
		return 1;
	if (zero_branch(3, 9) != 12)
		return 2;
	if (zero_branch(1, 4) != 7)
		return 3;
	if (zero_branch(1, 2) != 0)
		return 4;
	if (zero_cmp(5, 5) != 11)
		return 5;
	if (zero_cmp(1, 2) != 0)
		return 6;
	if (zero_cmp(9, 2) != 22)
		return 7;
	return 0;
}
