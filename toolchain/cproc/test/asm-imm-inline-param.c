static inline int modified(int bit, int *p)
{
	__asm__ volatile("addl %0, (%1)" :: "i"(bit), "r"(p) : "memory");
	bit = 9;
	return bit;
}

static inline int unused(int *p)
{
	int k = 3;

	__asm__ volatile("addl %0, (%1)" :: "i"(k), "r"(p) : "memory");
	k = 9;
	return k;
}

int f(int *p)
{
	return modified(3, p);
}
