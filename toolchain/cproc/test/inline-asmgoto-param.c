/*
 * Regression test: a static inline function whose asm goto has
 * parameter-dependent immediate operands must be expanded at the call site.
 * Its out-of-line body is captured with that asm statement skipped, so it
 * must not be summarised as "always returns 1" and folded to a constant
 * (which silently dropped the asm, including its goto targets).
 */
extern unsigned char cap[16];

static inline __attribute__((always_inline)) int has(unsigned bit)
{
	asm goto("testb %[bitnum], %a[cap_byte]\n\t"
	         "jnz %l[yes]\n\t"
	         "jmp %l[no]\n"
		 : : [bitnum] "i"(1 << (bit & 7)),
		     [cap_byte] "i"(&cap[bit >> 3])
		 : : yes, no);
yes:
	return 1;
no:
	return 0;
}

int probe(void)
{
	if (has(3))
		return 1;
	return 2;
}
