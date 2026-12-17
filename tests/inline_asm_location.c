/*
 * Negative: the diagnostic for an unsupported asm constraint must point at
 * the asm statement, not at the token after it (the semicolon or the next
 * statement).  self-test.sh checks that the reported line is 10.
 */
int f(void)
{
	int x = 1;

	__asm__ volatile("nop" : "z"(x));
	x = 2;
	return x;
}

int main(void)
{
	return f();
}
