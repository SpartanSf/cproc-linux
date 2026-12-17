/* asm goto: named and numbered labels, multiple labels, outputs, local
 * numeric labels, %= uniqueness and asm-goto-style fixup jumps. */
static int fail;

static void
check(int cond, int line)
{
	if (!cond)
		fail = line;
}

static int
one(int x)
{
	int r = 0;

	asm goto("testl %0, %0\n\tjnz %l[nz]" : : "r"(x) : "cc" : nz);
	r = 1;
	goto done;
nz:
	r = 2;
done:
	return r;
}

static int
numbered(int x)
{
	int r = 0;

	/* one input operand, so the label is operand number 1 */
	asm goto("testl %0, %0\n\tjz %l1" : : "r"(x) : "cc" : yes);
	r = 1;
	goto done;
yes:
	r = 2;
done:
	return r;
}

static int
choose(int x)
{
	asm goto("cmpl $0, %0\n\tje %l[zero]\n\tjl %l[neg]\n\tjmp %l[pos]"
	         : : "r"(x) : "cc" : zero, neg, pos);
	return 100;
zero:
	return 0;
neg:
	return -1;
pos:
	return 1;
}

static int
without(int x)
{
	int out = 0;

	asm goto("movl %1, %0\n\ttestl %0, %0\n\tjz %l[z]"
	         : "=r"(out) : "r"(x) : "cc" : z);
	return out + 1000;
z:
	return out;
}

/* Exception-table-like fixup: a local label in the template jumps to a
 * goto label stub, and different statements use the same numeric labels. */
static int
fixup(int x)
{
	int r;

	asm goto("1:\n\tmovl %1, %0\n\tjmp 2f\n2:\n\tjmp %l[ok]"
	         : "=r"(r) : "r"(x) : "cc" : ok);
	return -1;
ok:
	return r;
}

static int
unique(void)
{
	int a = 1;

	/* local numeric labels are local to each thunk */
	asm volatile("jmp 1f\n1:" : : : "cc");
	asm volatile("jmp 1f\n1:" : : : "cc");
	/* %= must expand to a number unique per asm statement */
	asm volatile(".L%=:\n\tnop" : : : "cc");
	asm volatile(".L%=:\n\tnop" : : : "cc");
	asm volatile("subl $1, %0\n\tjnz 1f\n1:" : "+r"(a) : : "cc");
	return a;
}

int
main(void)
{
	check(one(0) == 1, 1);
	check(one(5) == 2, 2);
	check(numbered(0) == 2, 3);
	check(numbered(5) == 1, 4);
	check(choose(0) == 0, 5);
	check(choose(-3) == -1, 6);
	check(choose(7) == 1, 7);
	check(without(0) == 0, 8);
	check(without(9) == 1009, 9);
	check(fixup(33) == 33, 10);
	check(unique() == 0, 11);
	return fail;
}
