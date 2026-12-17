/*
 * Negative (C11/C17 rules): a parameter type in a prototype must be
 * compatible with its default argument promotion to match an empty
 * (no-prototype) declaration.  float promotes to double, so this must be
 * rejected under -std=gnu11.
 */
int f();
int f(float x) { return (int)x; }

int main(void)
{
	return f(1.5f);
}
