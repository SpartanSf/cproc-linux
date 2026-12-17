int f(void)
{
	alignas(64) char buf[8];

	return (unsigned long)buf % 64;
}
