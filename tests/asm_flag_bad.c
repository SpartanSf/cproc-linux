/* Negative: an unknown "=@cc<cond>" asm flag output is diagnosed by the
 * compiler instead of emitting a set<cond> the assembler rejects. */
int f(void)
{
	int v;

	__asm__ volatile("cmpl %1, %1" : "=@ccbogus"(v) : "r"(1));
	return v;
}

int main(void)
{
	return f();
}
