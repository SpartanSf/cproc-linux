static const int file_k = 0x40;

void add(int *p)
{
	const int k = 3;
	__auto_type flags = 0x10 | 0x2;

	__asm__ volatile("addl %0, (%1)" :: "i"(k), "r"(p) : "memory");
	__asm__ volatile("addl %0, (%1)" :: "i"(flags), "r"(p) : "memory");
	__asm__ volatile("addl %0, (%1)" :: "i"(file_k), "r"(p) : "memory");
}
