int target;
int *const p = &target;

unsigned long immediate(void)
{
	unsigned long r;

	__asm__ volatile("movq %1, %0" : "=r"(r) : "i"(p));
	return r;
}
