/*
 * asm "i" operands may name an automatic object whose initializer is an
 * integer/pointer constant and that is never assigned and never has its
 * address taken.  Such an object holds that value for its whole lifetime,
 * so the value can be used as the immediate.  GCC gets the same result by
 * constant-propagating the local after inlining; the kernel relies on it
 * for the WARN flag word in arch/x86/include/asm/bug.h, where
 * __auto_type __flags = BUGFLAG_WARNING|(flags) is passed to an "i" operand.
 */
static int add_const(int *p)
{
	const int k = 3;

	__asm__ volatile("addl %0, (%1)" :: "i"(k), "r"(p) : "memory");
	return *p;
}

static int add_auto(int *p)
{
	__auto_type flags = 0x10 | 0x2;

	__asm__ volatile("addl %0, (%1)" :: "i"(flags), "r"(p) : "memory");
	return *p;
}

static int add_macro_arg(int *p)
{
#define ADD_FLAGS(flags)						\
	do {								\
		__auto_type __flags = 0x100 | (flags);			\
		__asm__ volatile("addl %0, (%1)"			\
			:: "i"(__flags), "r"(p) : "memory");		\
	} while (0)

	/* The macro argument is a constant expression, as with the kernel's
	 * BUGFLAG_TAINT(...) flag words. */
	ADD_FLAGS(0x23);
#undef ADD_FLAGS
	return *p;
}

/* A file-scope const object also satisfies an "i" operand: the value, not
 * the symbol address, must be substituted. */
static const int file_scope_k = 0x40;

static int add_file_scope(int *p)
{
	__asm__ volatile("addl %0, (%1)" :: "i"(file_scope_k), "r"(p) : "memory");
	return *p;
}

int main(void)
{
	int v = 1;

	if (add_const(&v) != 4)
		return 1;
	if (add_auto(&v) != 4 + 0x12)
		return 2;
	if (add_macro_arg(&v) != 4 + 0x12 + 0x123)
		return 3;
	if (add_file_scope(&v) != 4 + 0x12 + 0x123 + 0x40)
		return 4;
	return 0;
}
