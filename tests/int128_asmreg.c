/* Negative: a 128-bit value does not fit a single asm register operand. */
typedef __int128 s128;

int touch(s128 x)
{
	int r = 0;

	__asm__ volatile("" : "+r"(x));
	__asm__ volatile("" : "+r"(r) : "r"(x));
	return r;
}

int main(void)
{
	return touch(1);
}
