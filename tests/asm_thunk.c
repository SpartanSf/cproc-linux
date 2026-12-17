/* Safe inline-asm handling: hardcoded-register reads, flags/segment reads,
 * and locked asm-goto RMW must be lowered without corrupting the caller. */
struct regs {
	unsigned long bx, cx, dx, si, di, bp, ax, sp;
	unsigned long r8, r9, r10, r11, r12, r13, r14, r15;
	unsigned long ss, cs, flags, ip;
};

__attribute__((noinline)) static void crash_setup_regs(struct regs *newregs)
{
	asm volatile("movq %%rbx,%0" : "=m"(newregs->bx));
	asm volatile("movq %%rcx,%0" : "=m"(newregs->cx));
	asm volatile("movq %%rdx,%0" : "=m"(newregs->dx));
	asm volatile("movq %%rsi,%0" : "=m"(newregs->si));
	asm volatile("movq %%rdi,%0" : "=m"(newregs->di));
	asm volatile("movq %%rbp,%0" : "=m"(newregs->bp));
	asm volatile("movq %%rax,%0" : "=m"(newregs->ax));
	asm volatile("movq %%rsp,%0" : "=m"(newregs->sp));
	asm volatile("movq %%r8,%0" : "=m"(newregs->r8));
	asm volatile("movq %%r9,%0" : "=m"(newregs->r9));
	asm volatile("movq %%r10,%0" : "=m"(newregs->r10));
	asm volatile("movq %%r11,%0" : "=m"(newregs->r11));
	asm volatile("movq %%r12,%0" : "=m"(newregs->r12));
	asm volatile("movq %%r13,%0" : "=m"(newregs->r13));
	asm volatile("movq %%r14,%0" : "=m"(newregs->r14));
	asm volatile("movq %%r15,%0" : "=m"(newregs->r15));
	asm volatile("movl %%ss, %%eax;" : "=a"(newregs->ss));
	asm volatile("movl %%cs, %%eax;" : "=a"(newregs->cs));
	asm volatile("pushfq; popq %0" : "=m"(newregs->flags));
}

static int fail;
static void chk(int cond, int line) { if (!cond) fail = line; }

static int bts_goto(unsigned long *p, long nr)
{
	asm goto("btsq %[val], %[var]; jc %l[old]"
	         : : [var] "m"(*p), [val] "Ir"(nr) : "memory" : old);
	return 0;
old:
	return 1;
}

static int lock_bts_goto(unsigned long *p, long nr)
{
	asm goto("lock btsq %[val], %[var]; jc %l[old]"
	         : : [var] "m"(*p), [val] "Ir"(nr) : "memory" : old);
	return 0;
old:
	return 1;
}

int main(void)
{
	struct regs r;
	unsigned char *bytes = (unsigned char *)&r;
	unsigned long local = 0;
	unsigned long sp;

	for (unsigned long i = 0; i < sizeof r; i++)
		bytes[i] = 0x5a;
	crash_setup_regs(&r);
	sp = (unsigned long)&local;
	chk(r.sp != 0, 1);
	chk(r.sp <= sp + 8192 && r.sp + 8192 >= sp, 2);
	chk((r.flags & 2) == 2, 3);
	chk((r.ss & 0xffff) != 0 && (r.ss & ~0xffffUL) == 0, 4);
	chk((r.cs & 0xffff) != 0 && (r.cs & ~0xffffUL) == 0, 5);

	{
		unsigned long w[2] = {0, 0};

		chk(bts_goto(&w[0], 3) == 0 && w[0] == 8, 6);
		chk(bts_goto(&w[0], 3) == 1, 7);
		chk(bts_goto(&w[0], 65) == 0 && (w[1] & 2), 8);

		w[0] = 0;
		chk(lock_bts_goto(&w[0], 5) == 0 && w[0] == 32, 9);
		chk(lock_bts_goto(&w[0], 5) == 1, 10);
	}
	return fail;
}
