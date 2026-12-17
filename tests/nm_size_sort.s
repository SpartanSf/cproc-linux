/* nm --size-sort fixture for tests/self-test.sh: symbol sizes are fixed by
 * the .size directives, so the expected output is the same for every
 * assembler.  Sizes: nm_a = 8, nm_b = 1, nm_big = 16.
 */
	.text
	.globl	nm_a
	.type	nm_a, @function
nm_a:
	.rept 8
	nop
	.endr
	.size	nm_a, .-nm_a
	.globl	nm_b
	.type	nm_b, @function
nm_b:
	nop
	.size	nm_b, .-nm_b
	.data
	.globl	nm_big
	.type	nm_big, @object
nm_big:
	.space 16
	.size	nm_big, .-nm_big
