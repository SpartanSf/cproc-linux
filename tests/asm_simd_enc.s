/* Assembler SIMD encoding regression input (see tests/asm_simd.c).
 *
 * One instruction per line, no alignment padding: the .text bytes must
 * match GNU as exactly, so the self-test can compare the replacement
 * assembler's output against the reference encoding.
 *
 * Covers the legacy SSE2/SSSE3/SSE4.1, SHA extension, BMI2 (VEX) and
 * AVX/AVX2 (VEX) and AVX-512VL (EVEX) forms used by the Linux kernel's
 * lib/crypto x86 SHA-256 and BLAKE2s primitives.
 */
	.text
	/* --- legacy SSE2 packed integer ALU --- */
	paddb %xmm1, %xmm2
	paddw %xmm3, %xmm4
	paddd %xmm1, %xmm2
	paddq %xmm15, %xmm14
	psubb %xmm5, %xmm6
	psubd %xmm3, %xmm4
	pand %xmm5, %xmm6
	pandn %xmm7, %xmm8
	por %xmm8, %xmm1
	pxor %xmm7, %xmm8
	punpcklbw %xmm1, %xmm2
	punpckldq %xmm5, %xmm4
	punpcklqdq %xmm6, %xmm4
	punpckhbw %xmm1, %xmm2
	punpckhqdq %xmm7, %xmm2
	pcmpeqd %xmm1, %xmm2
	pcmpgtd %xmm3, %xmm4
	pavgb %xmm5, %xmm6
	pmullw %xmm7, %xmm8
	pmuludq %xmm9, %xmm10
	pminub %xmm11, %xmm12
	pmaxub %xmm13, %xmm14
	psadbw %xmm1, %xmm2
	/* --- legacy moves and shuffles --- */
	movdqu (%rdi), %xmm1
	movdqu %xmm2, 16(%rdi)
	movdqa %xmm1, %xmm7
	movdqa simd_enc_data(%rip), %xmm8
	movdqa %xmm14, 32(%rsp)
	movdqa %xmm0, (%r12)
	movdqa -128(%rax), %xmm0
	pshufb %xmm12, %xmm4
	pshufb simd_enc_data(%rip), %xmm4
	palignr $4, %xmm6, %xmm0
	pshufd $0x1b, %xmm1, %xmm1
	pshufd $0b11111010, %xmm7, %xmm2
	pshufhw $0x40, %xmm1, %xmm2
	pshuflw $0x40, %xmm1, %xmm2
	/* --- legacy shifts (immediate and vector count) --- */
	pslld $25, %xmm1
	psrld $7, %xmm2
	psrlq $0x11, %xmm2
	pslldq $5, %xmm1
	psrldq $3, %xmm2
	psllq $32, %xmm3
	psrad $18, %xmm4
	psllw $9, %xmm5
	psrld %xmm8, %xmm9
	pslld %xmm10, %xmm11
	/* --- GP<->xmm moves --- */
	movd %ecx, %xmm15
	movd %xmm4, %eax
	movq %xmm4, 32(%rdi)
	movq %xmm5, %rax
	movq %rbx, %xmm6
	/* --- SHA extensions --- */
	sha256rnds2 %xmm1, %xmm2
	sha256msg1 %xmm4, %xmm3
	sha256msg2 %xmm6, %xmm3
	/* --- VEX (AVX) moves --- */
	vmovdqa %xmm0, %xmm10
	vmovdqa %xmm14, %xmm2
	vmovdqu (%rsi), %xmm4
	vmovdqu (%rsi), %ymm6
	vmovdqu %xmm0, (%rdi)
	vmovdqu %ymm8, 32(%rdi)
	vmovdqa %ymm8, %ymm6
	vmovd %ecx, %xmm5
	vmovq %xmm4, 32(%rdi)
	/* --- VEX (AVX/AVX2) packed integer --- */
	vpaddd %xmm1, %xmm0, %xmm0
	vpaddd %xmm8, %xmm0, %xmm0
	vpaddd (%r12), %xmm4, %xmm9
	vpaddd (%rsi,%rax,4), %ymm0, %ymm9
	vpaddq %xmm5, %xmm4, %xmm4
	vpxor %xmm15, %xmm4, %xmm3
	vpor %xmm2, %xmm3, %xmm3
	vpand %ymm1, %ymm2, %ymm3
	vpshufb %xmm13, %xmm4, %xmm4
	vpshufb simd_enc_data(%rip), %ymm4, %ymm4
	vpshufd $0xfa, %xmm7, %xmm2
	vpshufd $0b01010000, %ymm0, %ymm2
	vpsrld $7, %xmm1, %xmm2
	vpslld $25, %xmm1, %xmm3
	vpalignr $4, %xmm6, %xmm7, %xmm0
	vpalignr $4, %ymm6, %ymm7, %ymm0
	vperm2i128 $0x20, %ymm2, %ymm0, %ymm4
	vextracti128 $1, %ymm8, %xmm8
	vpmovzxbd (%rax), %ymm8
	vpmovzxbd 8(%rax), %ymm9
	vzeroupper
	/* --- BMI2 --- */
	rorx $25, %rdx, %r13
	rorx $13, %eax, %r8d
	bswap %r10
	bswap %ecx
	/* --- AVX-512VL (EVEX) --- */
	vprord $16, %xmm3, %xmm3
	vprord $7, %xmm1, %xmm1
	vprold $4, %xmm2, %xmm2
	vpternlogd $0x96, %xmm10, %xmm2, %xmm0
	vpternlogd $0x96, %xmm11, %xmm3, %xmm1
	vpermi2d %ymm7, %ymm6, %ymm8
	vpermi2d %ymm7, %ymm6, %ymm9

	.section .rodata
	.align 32
simd_enc_data:
	.byte 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	.byte 16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
