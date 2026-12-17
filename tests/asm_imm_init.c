/*
 * Negative: a local initialised from a mutable automatic object does not
 * have a constant value for its whole lifetime (here the initializer runs
 * again with a different value on the second loop iteration), so it cannot
 * satisfy an asm "i" operand.
 */
int g;

int f(void)
{
	int x = 4;
	int i;

	for (i = 0; i < 2; i++) {
		int y = x;

		__asm__ volatile("addl %1, %0" : "+r"(g) : "i"(y));
		x = 5;
	}
	return g;
}

int main(void)
{
	return f();
}
