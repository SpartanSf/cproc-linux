/* Replacement-assembler encoding regressions (wave 3 fixes).
 *
 * One instruction per line, no alignment padding: the .text bytes must
 * match GNU as exactly, so tests/self-test.sh can compare the
 * replacement assembler's output against the pinned encoding and against
 * the host assembler when one is installed.
 *
 * Covers: tzcnt/lzcnt opcode selection, VEX immediate shifts with a
 * memory source (GNU as uses EVEX there), segment overrides on the
 * SSE/VEX/EVEX/BMI/POPCNT/TZCNT paths, the AVX2 variable-shift group,
 * rdpid, movd/movq width rules, rorx operand widths, jecxz/jrcxz/loop
 * prefix and displacement forms and the sha256rnds2 3-operand form.
 */
	.text
	.globl	fix_enc_start
fix_enc_start:
	/* --- tzcnt / lzcnt opcode selection --- */
	lzcnt %eax, %ebx
	lzcnt %rax, %rbx
	lzcntw %ax, %bx
	tzcnt %eax, %ebx
	tzcnt %r9d, %r10d
	tzcnt (%rax), %eax
	lzcnt (%rax), %rbx
	/* --- VEX immediate shifts with a memory source (EVEX in GNU as) --- */
	vpslld $3, (%rax), %xmm1
	vpsllq $3, (%rax), %xmm1
	vpsrlw $3, (%rax), %xmm1
	vpsraw $3, (%rax), %xmm1
	vpslldq $3, (%rax), %xmm1
	vpsrldq $3, (%rax), %xmm1
	vpsrad $5, (%r8), %ymm9
	vpsllw $1, (%rsp), %xmm2
	vpsllq $3, 64(%rax), %xmm1
	vpslld $3, 8(%rax), %xmm1
	vpsrldq $3, 32(%r8), %ymm9
	vpsllq $3, %ymm3, %ymm1
	vpsrlq $3, %ymm3, %ymm1
	/* --- variable-count shifts take an xmm count, even for ymm data --- */
	vpsllq %xmm2, %ymm3, %ymm1
	vpsllw %xmm3, %ymm2, %ymm1
	vpsrad %xmm3, %ymm2, %ymm1
	vpsrlq 16(%r8), %ymm2, %ymm9
	psllq %xmm2, %xmm1
	/* --- segment overrides for SSE / VEX / EVEX / scalar paths --- */
	movss %fs:(%rax), %xmm1
	movdqa %gs:(%rax), %xmm1
	movdqa (%eax), %xmm1
	movdqa %fs:(%r8), %xmm1
	movdqa %xmm1, %fs:(%r8)
	movups %fs:(%rax), %xmm1
	vpshufd $1, %fs:(%eax), %xmm1
	vpshufd $1, %fs:(%r8), %xmm9
	vpaddd %fs:(%rax), %xmm2, %xmm3
	vmovdqa %fs:(%rax), %xmm1
	tzcnt %fs:(%rax), %eax
	tzcntw %fs:(%eax), %ax
	popcnt %gs:(%rax), %eax
	lzcnt %gs:(%rax), %rbx
	movq %fs:(%r8), %xmm1
	vmovd %fs:(%rax), %xmm1
	invpcid %fs:(%eax), %rbx
	cmpxchg8b %fs:(%rax)
	vpslld $3, %fs:(%rax), %xmm1
	vprord $7, %fs:(%rax), %xmm1
	sha256rnds2 %xmm0, %fs:(%rax), %xmm2
	/* --- AVX2 variable-count shifts (0F38 45/46/47) --- */
	vpsllvd %xmm1, %xmm2, %xmm3
	vpsllvd %ymm1, %ymm2, %ymm3
	vpsllvq %ymm1, %ymm2, %ymm3
	vpsllvq %xmm9, %xmm10, %xmm11
	vpsravd %xmm5, %xmm6, %xmm7
	vpsravd (%rax), %xmm2, %xmm3
	vpsravd 64(%rax), %ymm2, %ymm3
	vpsrlvd %xmm1, %xmm2, %xmm3
	vpsrlvd %ymm1, %ymm2, %ymm3
	vpsrlvq %ymm1, %ymm2, %ymm3
	vpsllvq %fs:(%rax), %xmm2, %xmm3
	/* --- rdpid --- */
	rdpid %rax
	rdpid %r8
	/* --- movd / movq width rules (movd %rax promotes to movq) --- */
	movd %rax, %xmm1
	movd %eax, %xmm1
	movq %rax, %xmm1
	movd %xmm1, %rax
	movd %xmm1, %eax
	movq %xmm1, %rax
	movq (%rax), %xmm1
	movq %xmm1, (%rax)
	movd (%rax), %xmm1
	movd %xmm1, (%rax)
	vmovd %rax, %xmm1
	vmovd %eax, %xmm1
	vmovq %rax, %xmm1
	vmovd %xmm1, %rax
	vmovq %xmm1, %rax
	vmovq (%rax), %xmm1
	vmovq %xmm1, (%rax)
	vmovd (%rax), %xmm1
	vmovd %xmm1, (%rax)
	/* --- rorx (BMI2, VEX encoded) --- */
	rorx $1, %eax, %ebx
	rorx $7, %rax, %rbx
	rorx $5, (%rax), %rbx
	rorx $0, %r9, %r10
	/* --- jecxz / jrcxz / loop* displacement forms --- */
	jecxz 1f
	nop
1:	jrcxz 2f
	nop
2:	loop 3f
	nop
3:	loopne 4f
	nop
4:	loope 5f
	nop
5:	nop
	/* --- sha256rnds2 2- and 3-operand forms --- */
	sha256rnds2 %xmm1, %xmm2
	sha256rnds2 %xmm0, %xmm1, %xmm2
	sha256rnds2 %xmm0, (%rax), %xmm2
	sha256rnds2 %xmm0, %xmm9, %xmm10
	.globl	fix_enc_end
fix_enc_end:
