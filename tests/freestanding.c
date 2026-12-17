/* Freestanding x86_64 Linux smoke test: no libc, inline asm syscalls.
 * Compiled with cproc -c, linked with `gcc -nostdlib -static -no-pie`,
 * and run by tests/self-test.sh (prints "hello cproc" and exits 0). */
typedef unsigned long u64;

static long
syscall3(long n, long a, long b, long c)
{
	register long rax __asm__("rax") = n;
	register long rdi __asm__("rdi") = a;
	register long rsi __asm__("rsi") = b;
	register long rdx __asm__("rdx") = c;

	__asm__ volatile("syscall"
	                 : "+r"(rax)
	                 : "r"(rdi), "r"(rsi), "r"(rdx)
	                 : "rcx", "r11", "memory");
	return rax;
}

static void
puts_(const char *s, u64 n)
{
	(void)syscall3(1, 1, (long)s, (long)n);
}

void
_start(void)
{
	puts_("hello cproc\n", 12);
	(void)syscall3(60, 0, 0, 0);
	for (;;)
		;
}
