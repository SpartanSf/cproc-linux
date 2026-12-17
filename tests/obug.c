/* Kernel-style BUG/WARN inline asm metadata: cproc emits the ud2 and
 * __bug_table entry at the call site instead of an out-of-line thunk. */
static const char obug_file[] = "obug.c";

int
obug_warn(int x)
{
	if (x) {
		asm volatile(
			"1:\t.byte 0x0f, 0x0b\n"
			".pushsection __bug_table,\"aw\"\n"
			"2:\t.long 1b - .\n"
			"\t.long %c0 - .\n"
			"\t.word %c1\n"
			"\t.word %c2\n"
			"\t.org 2b+%c3\n"
			".popsection\n"
			"998:\n"
			".pushsection .discard.reachable\n"
			".long 998b\n"
			".popsection\n"
			: : "i"(obug_file), "i"(42), "i"(1), "i"(12));
	}
	return x + 1;
}
