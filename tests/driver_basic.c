/* Driver-path regression test (tools/cc-cproc): basic codegen and link. */
static int
twice(int x)
{
	return x * 2;
}

int
main(void)
{
	int i, s = 0;

	for (i = 0; i < 8; i++)
		s += twice(i);
	if (s != 56)
		return 1;
	if ((s >> 2) != 14)
		return 2;
	return 0;
}
