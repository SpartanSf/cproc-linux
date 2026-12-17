/*
 * Positive companion to noproto_promote.c: int parameters match their
 * default promotion, so an empty declaration and a prototype definition are
 * compatible under -std=gnu11.
 */
int f();
int f(int x, int y) { return x + y; }

int main(void)
{
	return f(1, 2) == 3 ? 0 : 1;
}
