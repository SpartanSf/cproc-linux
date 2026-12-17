/*
 * Negative: a local written by an asm output no longer holds only its
 * initializer, so a later "i" operand on it is not a constant expression.
 */
int f(void)
{
	int y = 4;
	int z = 0;

	__asm__ volatile("addl $1, %0" : "+r"(y));
	__asm__ volatile("addl %1, %0" : "+r"(z) : "i"(y));
	return z;
}

int main(void)
{
	return f();
}
