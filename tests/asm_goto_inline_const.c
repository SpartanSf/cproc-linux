/* Regression: an always_inline helper whose asm goto has parameter-dependent
 * immediate operands must be expanded at each call site.  Its captured
 * out-of-line body has that asm statement skipped, so it used to be summarised
 * as "always returns 1" and folded to a constant, dropping the bit test.
 *
 * The checks use bits that are clear in cap[] so a wrongly folded constant
 * call is visible at run time. */
static unsigned char cap[16];

static inline __attribute__((always_inline)) int
has(unsigned bit)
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

int
main(void)
{
	int fail = 0;

	cap[0] = 0x08;			/* bit 3 set, bits 2 and 4..7 clear */
	if (!has(3))
		fail |= 1;
	if (has(2))
		fail |= 2;
	if (has(4))
		fail |= 4;
	cap[1] = 0x01;			/* bit 8 set, bit 9 clear */
	if (!has(8))
		fail |= 8;
	if (has(9))
		fail |= 16;
	return fail;
}
