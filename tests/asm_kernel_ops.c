/* Runtime regressions for kernel-style native asm lowerings:
 * bsr/bsf init forms, rdtsc/cpuid, rep stos, empty templates, and the
 * __get_user/__put_user fallback ABI lowering. */
static int fail;
int mock_fail;

static void
check(int cond, int line)
{
	if (!cond)
		fail = line;
}

/* Kernel fls-like pattern: tied init operand for zero input. */
static int
fls32(unsigned int x)
{
	int r;

	asm("bsrl %1,%0" : "=r"(r) : "rm"(x), "0"(-1));
	return r + 1;
}

static int
fls64(unsigned long x)
{
	int r = -1;

	asm("bsrq %1,%q0" : "+r"(r) : "rm"(x));
	return r + 1;
}

static unsigned long
ffs64(unsigned long x)
{
	unsigned long r;

	asm("rep; bsf %1,%0" : "=r"(r) : "r"(x));
	return r;
}

static unsigned long
rdtsc_read(void)
{
	unsigned int lo, hi;

	asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return ((unsigned long)hi << 32) | lo;
}

static unsigned int
cpuid_eax(unsigned int leaf)
{
	unsigned int a, b, c, d;

	a = leaf;
	c = 0;
	asm volatile("cpuid"
	             : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
	             : "0"(a), "2"(c)
	             : "memory");
	(void)b;
	(void)d;
	return a;
}

static void
zero16(unsigned short *p, unsigned long n, unsigned short v)
{
	asm volatile("rep stosw"
	             : "+D"(p), "+c"(n)
	             : "a"(v)
	             : "memory");
}

static void
zero32(unsigned int *p, unsigned long n, unsigned int v)
{
	asm volatile("rep stosl"
	             : "+D"(p), "+c"(n)
	             : "a"(v)
	             : "memory");
}

static void
zero64(unsigned long *p, unsigned long n, unsigned long v)
{
	asm volatile("rep stosq"
	             : "+D"(p), "+c"(n)
	             : "a"(v)
	             : "memory");
}

/* Empty asm templates: inout and input-only. */
static int
empty_templates(int x)
{
	asm volatile("" : "+r"(x));
	asm volatile("" : : "r"(x));
	return x;
}

/* Mock uaccess helpers with the kernel's special ABI. */
__asm__(
	".globl __get_user_nocheck_8\n"
	".type __get_user_nocheck_8, @function\n"
	"__get_user_nocheck_8:\n"
	"\tcmpq $0, mock_fail(%rip)\n"
	"\tjnz 1f\n"
	"\tmovq (%rax), %rdx\n"
	"\txorl %eax, %eax\n"
	"\tret\n"
	"1:\n"
	"\txorl %edx, %edx\n"
	"\tmovl $-14, %eax\n"
	"\tret\n"
	".size __get_user_nocheck_8, .-__get_user_nocheck_8\n"
	".globl __put_user_nocheck_8\n"
	".type __put_user_nocheck_8, @function\n"
	"__put_user_nocheck_8:\n"
	"\tcmpq $0, mock_fail(%rip)\n"
	"\tjnz 1f\n"
	"\tmovq %rax, (%rcx)\n"
	"\txorl %ecx, %ecx\n"
	"\tret\n"
	"1:\n"
	"\tmovl $-14, %ecx\n"
	"\tret\n"
	".size __put_user_nocheck_8, .-__put_user_nocheck_8\n"
);

static int
get_user_fallback(long *out, const long *ptr)
{
	int err = 0;
	long val;

	asm volatile("\n1:\tmovq %[umem],%[output]\n"
		     "2:\n\t"
		     ".pushsection \"__ex_table\",\"a\"\n\t"
		     ".balign 4\n\t"
		     ".long 1b - .\n\t"
		     ".long 2b - .\n\t"
		     ".long 3\n\t"
		     ".popsection\n"
		     : [errout] "=r"(err), [output] "=a"(val)
		     : [umem] "m"(*(const long *)ptr), "0"(err));
	*out = val;
	return err;
}

static int
put_user_goto(long *ptr, long val)
{
	struct { long x[100]; } dummy;

	asm goto("\n1:\tmovq %0,%1\n\t"
		 ".pushsection \"__ex_table\",\"a\"\n\t"
		 ".balign 4\n\t"
		 ".long 1b - .\n\t"
		 ".long %l2 - .\n\t"
		 ".long 3\n\t"
		 ".popsection\n"
		 : : "r"(val), "m"(dummy) : : fail);
	(void)ptr;
	return 0;
fail:
	return 1;
}

static int
noinline_basic(void)
{
	asm(".p2align 4");
	asm("nop");
	return 7;
}

int
main(void)
{
	unsigned long long t1, t2;
	unsigned short a16[8];
	unsigned int a32[8];
	unsigned long a64[8];
	long v;
	int i;

	check(fls32(0) == 0, 1);
	check(fls32(1) == 1, 2);
	check(fls32(0x80000000U) == 32, 3);
	check(fls64(0) == 0, 4);
	check(fls64(1) == 1, 5);
	check(fls64(1UL << 63) == 64, 6);
	check(ffs64(1UL << 12) == 12, 7);

	t1 = rdtsc_read();
	t2 = rdtsc_read();
	check(t2 != 0, 8);
	(void)t1;
	check(cpuid_eax(0) >= 1, 9);

	zero16(a16, 8, 0x1234);
	for (i = 0; i < 8; i++)
		check(a16[i] == 0x1234, 10);
	zero32(a32, 8, 0xdeadbeefU);
	for (i = 0; i < 8; i++)
		check(a32[i] == 0xdeadbeefU, 11);
	zero64(a64, 8, 0x1122334455667788UL);
	for (i = 0; i < 8; i++)
		check(a64[i] == 0x1122334455667788UL, 12);

	check(empty_templates(41) == 41, 13);

	mock_fail = 0;
	v = 0;
	check(get_user_fallback(&v, (const long *)&a64[0]) == 0, 14);
	check(v == 0x1122334455667788L, 15);
	mock_fail = 1;
	v = 99;
	check(get_user_fallback(&v, (const long *)&a64[0]) == -14, 16);
	check(v == 0, 17);
	mock_fail = 0;
	check(put_user_goto((long *)&a64[0], 5) == 0, 18);
	mock_fail = 1;
	check(put_user_goto((long *)&a64[0], 5) == 1, 19);
	check(noinline_basic() == 7, 20);
	return fail;
}
