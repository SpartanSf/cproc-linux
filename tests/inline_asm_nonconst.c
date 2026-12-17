/* Negative case: an asm "i" operand from an __always_inline parameter
 * must still be rejected when the call site argument is not constant. */
static __attribute__((always_inline)) int imm(unsigned bit)
{
	int r;

	asm("movl %1, %0" : "=r"(r) : "i"(bit));
	return r;
}

int bad(unsigned x)
{
	return imm(x);
}
