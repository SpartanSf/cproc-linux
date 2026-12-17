/* Inline asm lowering: register/memory/immediate operands, modifiers,
 * named operands, tied constraints, clobbers, barriers. */
struct pair { long a, b; };

static int fail;

static void
check(int cond, int line)
{
	if (!cond)
		fail = line;
}

static int
add(int a, int b)
{
	int r;

	asm("movl %1, %0\n\taddl %2, %0" : "=r"(r) : "r"(a), "r"(b));
	return r;
}

static void
set7(int *p)
{
	asm volatile("movl $7, %0" : "=m"(*p));
}

static void
add5(int *p)
{
	asm volatile("addl %1, %0" : "+m"(*p) : "r"(5));
}

static long
inout(long x)
{
	asm volatile("addq $100, %0" : "+r"(x));
	return x;
}

static int
tied(int x)
{
	asm volatile("addl %1, %0" : "=r"(x) : "0"(x));
	return x;
}

static int
immediate(void)
{
	int r;

	asm("movl %1, %0" : "=r"(r) : "i"(42));
	return r;
}

static int
named(int x)
{
	asm volatile("addl %[a], %[b]" : [b] "+r"(x) : [a] "i"(3));
	return x;
}

static int
mods(int x)
{
	asm volatile("addl %k0, %0" : "+r"(x));
	return x;
}

static long
clob(long a, long b, long c)
{
	long r = a;

	asm volatile("movq %2, %%rbx\n\taddq %%rbx, %0"
	             : "+r"(r) : "r"(b), "r"(c) : "rbx", "cc");
	return r + b;
}

static long
many(long x)
{
	long a1 = x + 1, a2 = x + 2, a3 = x + 3;
	long a4 = x + 4, a5 = x + 5, a6 = x + 6;

	asm volatile("addq $1, %0" : "+r"(a1)
	             : : "rbx", "r12", "r13", "r14", "r15", "memory");
	return a1 + a2 + a3 + a4 + a5 + a6;
}

static int
barrier(int *p)
{
	int a = *p;

	asm volatile("" : : : "memory");
	*p = 5;
	return a + *p;
}

static int
special(int x)
{
	int r;

	asm volatile("movl %1, %%eax\n\taddl $1, %%eax" : "=a"(r) : "r"(x));
	return r;
}

static int
memglobal(void)
{
	static int g;
	int r;

	asm volatile("movl $0x1234, %0\n\tmovl %0, %1"
	             : "=&r"(r), "+m"(g) :: "memory");
	(void)r;
	return g;
}

int
main(void)
{
	int v = 10;

	check(add(3, 4) == 7, 1);
	set7(&v);
	check(v == 7, 2);
	add5(&v);
	check(v == 12, 3);
	check(inout(5) == 105, 4);
	check(tied(7) == 14, 5);
	check(immediate() == 42, 6);
	check(named(20) == 23, 7);
	check(mods(1) == 2, 8);
	check(clob(10, 2, 3) == 15, 9);
	check(many(10) == 82, 10);
	v = 9;
	check(barrier(&v) == 14, 11);
	check(special(41) == 42, 12);
	check(memglobal() == 0x1234, 13);
	return fail;
}
