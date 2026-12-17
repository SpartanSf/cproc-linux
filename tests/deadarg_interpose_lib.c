/*
 * Interposition fixture for dead-argument elision.  f is exported and its
 * definition ignores x, but a shared object loaded with LD_PRELOAD can
 * replace f with one that reads x, so the call must keep the real 42.
 */
int
f(int x)
{
	return 0;
}

int
call_f(void)
{
	return f(42);
}
