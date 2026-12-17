/* A cast to a 32-bit type must be truncated before its value is tested.
 * cproc can carry the cast as an l-class temp; the branch lowering must
 * then test the low word, not the full 64-bit value. */
int f(long v)
{
	return (int)v != 0;
}

int g(long v)
{
	return (unsigned)v != 0;
}

int main(void)
{
	if (!f(0x100000001L))
		return 1;
	if (f(0x100000000L))
		return 2;
	if (!g(0x100000001L))
		return 3;
	if (g(0x100000000L))
		return 4;
	return 0;
}
