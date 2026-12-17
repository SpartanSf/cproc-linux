/* Kernel-mode codegen checks: tail-call wrappers and 8-byte stack frames. */
extern long ext(long, long, long);

long
kwrap(long *p)
{
	return ext(p[0], p[1], p[2]);
}

long
knleaf(long a, long b)
{
	return ext(a, b, 0) + 1;
}
