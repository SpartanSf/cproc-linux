/* Native lowering of kernel-style inline asm patterns: empty tied copies,
 * bitops and RMWcc asm goto, cmpxchg, unaligned zeropad load, runtime_const
 * helpers, and put_user/get_user special-ABI calls. */
register unsigned long csp asm("rsp");

static int fail;

static void
check(int cond, int line)
{
	if (!cond)
		fail = line;
}

/* Empty asm template with tied register operands (OPTIMIZER_HIDE_VAR /
 * RELOC_HIDE pattern). */
static long
hide(long x)
{
	long y;

	asm("" : "=r"(y) : "0"(x));
	return y + 1;
}

/* asm goto bitops with runtime and out-of-word constant bit indexes. */
static int
bts_goto(unsigned long *p, long nr)
{
	asm goto("btsq %[val], %[var]; jc %l[old]"
	         : : [var] "m"(*p), [val] "Ir"(nr) : "memory" : old);
	return 0;
old:
	return 1;
}

static int
btr_goto(unsigned long *p, long nr)
{
	asm goto("btrq %[val], %[var]; jc %l[old]"
	         : : [var] "m"(*p), [val] "Ir"(nr) : "memory" : old);
	return 0;
old:
	return 1;
}

static int
btc_goto(unsigned long *p, long nr)
{
	asm goto("btcq %[val], %[var]; jc %l[old]"
	         : : [var] "m"(*p), [val] "Ir"(nr) : "memory" : old);
	return 0;
old:
	return 1;
}

static int
dec_test_goto(int *p)
{
	asm goto("decl %[var]; je %l[zero]"
	         : : [var] "m"(*p) : "memory" : zero);
	return 0;
zero:
	return 1;
}

static int
sub_test_goto(int *p, int v)
{
	asm goto("subl %[val], %[var]; je %l[zero]"
	         : : [var] "m"(*p), [val] "er"(v) : "memory" : zero);
	return 0;
zero:
	return 1;
}

/* cmpxchg + setz success output (32-bit sign-extension regression). */
static int
try_cmpxchg32(int *p, int *oldp, int nw)
{
	int old = *oldp;
	int success;

	asm volatile("cmpxchgl %[new], %[ptr]\n\tsetz %[_cc_z]"
	             : [_cc_z] "=qm"(success),
	               [ptr] "+m"(*p),
	               [old] "+a"(old)
	             : [new] "r"(nw)
	             : "memory");
	if (!success)
		*oldp = old;
	return success;
}

static long
try_cmpxchg64(long *p, long *oldp, long nw)
{
	long old = *oldp;
	int success;

	asm volatile("cmpxchgq %[new], %[ptr]\n\tsetz %[_cc_z]"
	             : [_cc_z] "=qm"(success),
	               [ptr] "+m"(*p),
	               [old] "+a"(old)
	             : [new] "r"(nw)
	             : "memory");
	if (!success)
		*oldp = old;
	return success;
}

static unsigned long
load_zp(const void *addr)
{
	unsigned long ret;

	asm volatile(
		"1:\tmov %[mem], %[ret]\n"
		"2:\n\t"
		".pushsection __ex_table,\"a\"\n\t"
		".balign 4\n\t"
		".long (1b) - .\n\t"
		".long (2b) - .\n\t"
		".long 20\n\t"
		".popsection\n"
		: [ret] "=r"(ret)
		: [mem] "m"(*(const unsigned long *)addr));
	return ret;
}

unsigned long rc_sym = 0x1122334455667788UL;
unsigned int rc_shift = 7;

static unsigned long
runtime_ptr(void)
{
	unsigned long ret;

	asm("mov %1, %0\n1:\n"
	    ".pushsection runtime_ptr_rc_sym,\"a\"\n\t"
	    ".long 1b - %c2 - .\n\t"
	    ".popsection"
	    : "=r"(ret)
	    : "i"((unsigned long)0x0123456789abcdefUL), "i"(sizeof(long)));
	return ret;
}

static unsigned int
runtime_shift32(unsigned long val)
{
	unsigned int ret = (unsigned int)val;

	asm("shrl $12,%k0\n1:\n"
	    ".pushsection runtime_shift_rc_shift,\"a\"\n\t"
	    ".long 1b - 1 - .\n\t"
	    ".popsection"
	    : "+r"(ret));
	return ret;
}

/* Minimal mock uaccess helpers with the kernel's special ABI. */
__asm__(
	".globl __put_user_8\n"
	".type __put_user_8, @function\n"
	"__put_user_8:\n"
	"\tmov %rax, (%rcx)\n"
	"\txor %ecx, %ecx\n"
	"\tret\n"
	".size __put_user_8, .-__put_user_8\n"
	".globl __get_user_8\n"
	".type __get_user_8, @function\n"
	"__get_user_8:\n"
	"\tmov (%rax), %rdx\n"
	"\txor %eax, %eax\n"
	"\tret\n"
	".size __get_user_8, .-__get_user_8\n"
	".globl __put_user_4\n"
	".type __put_user_4, @function\n"
	"__put_user_4:\n"
	"\tmov %eax, (%rcx)\n"
	"\txor %ecx, %ecx\n"
	"\tret\n"
	".size __put_user_4, .-__put_user_4\n"
	".globl __get_user_4\n"
	".type __get_user_4, @function\n"
	"__get_user_4:\n"
	"\tmov (%rax), %edx\n"
	"\txor %eax, %eax\n"
	"\tret\n"
	".size __get_user_4, .-__get_user_4\n"
);

static int
put_user8(long *p, long v)
{
	int err;
	register long rv asm("%rax");

	rv = v;
	asm volatile("call __put_user_%c[size]"
	             : "=c"(err), "+r"(csp)
	             : "0"(p), "r"(rv), [size] "i"(8)
	             : "ebx");
	return err;
}

static int
get_user8(long *out, long *p)
{
	int err;
	register long rv asm("%rdx");

	asm volatile("call __get_user_%c[size]"
	             : "=a"(err), "=r"(rv), "+r"(csp)
	             : "0"(p), [size] "i"(8));
	*out = rv;
	return err;
}

static int
put_user4(int *p, int v)
{
	int err;
	register int rv asm("%eax");

	rv = v;
	asm volatile("call __put_user_%c[size]"
	             : "=c"(err), "+r"(csp)
	             : "0"(p), "r"(rv), [size] "i"(4)
	             : "ebx");
	return err;
}

static int
get_user4(int *out, int *p)
{
	int err;
	register int rv asm("%edx");

	asm volatile("call __get_user_%c[size]"
	             : "=a"(err), "=r"(rv), "+r"(csp)
	             : "0"(p), [size] "i"(4));
	*out = rv;
	return err;
}

int
main(void)
{
	unsigned long w[2];
	long v;
	int iv;
	long oval;

	check(hide(41) == 42, 1);

	w[0] = w[1] = 0;
	check(bts_goto(w, 65) == 0, 2);
	check(w[0] == 0 && w[1] == 2, 3);
	check(bts_goto(w, 65) == 1, 4);

	w[0] = 0;
	w[1] = 0;
	check(bts_goto(w, 65) == 0, 5);
	check(btr_goto(w, 65) == 1, 6);
	check(w[1] == 0, 7);
	check(btc_goto(w, 70) == 0, 8);
	check(w[1] == (1UL << 6), 9);
	check(btc_goto(w, 70) == 1, 10);
	check(w[1] == 0, 11);

	iv = 1;
	check(dec_test_goto(&iv) == 1 && iv == 0, 12);
	iv = 2;
	check(dec_test_goto(&iv) == 0 && iv == 1, 13);
	iv = 5;
	check(sub_test_goto(&iv, 5) == 1 && iv == 0, 14);
	iv = 7;
	check(sub_test_goto(&iv, 5) == 0 && iv == 2, 15);

	iv = 3;
	check(try_cmpxchg32(&iv, &(int){3}, 9) == 1 && iv == 9, 16);
	iv = 9;
	oval = 4;
	check(try_cmpxchg32(&iv, (int *)&oval, 11) == 0 && iv == 9 && (int)oval == 9, 17);
	v = 123;
	{
		long expect = 123;
		check(try_cmpxchg64(&v, &expect, 456) == 1 && v == 456, 18);
	}

	v = 0x1122334455667788L;
	check((long)load_zp(&v) == v, 19);
	check(runtime_ptr() == 0x1122334455667788UL, 20);
	check(runtime_shift32(0x00012345UL) == 0x246, 21);

	v = 0;
	check(put_user8(&v, 0x123456789abcdef0L) == 0, 22);
	check(v == 0x123456789abcdef0L, 23);
	v = 0;
	check(get_user8(&v, (long *)&rc_sym) == 0, 24);
	check(v == (long)0x1122334455667788UL, 25);

	iv = 0;
	check(put_user4(&iv, 0x11223344) == 0, 26);
	check(iv == 0x11223344, 27);
	iv = 0;
	check(get_user4(&iv, (int *)&rc_shift) == 0, 28);
	check(iv == 7, 29);

	asm volatile("" : : : "memory");

	return fail;
}
