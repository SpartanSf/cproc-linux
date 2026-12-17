/* SIMD instruction execution test (assembled by the replacement `as`).
 *
 * Each function is the semantic counterpart of a snippet from the Linux
 * kernel's lib/crypto x86 SHA-256 / BLAKE2s primitives: legacy SSE2
 * packed-integer ops, SSSE3 byte shuffle, SSE4.1 palignr, BMI2 rorx and
 * AVX2 ymm arithmetic.  tests/asm_simd.c checks the results in C.
 */

	.text

	.globl simd_ssse3_rot
	.type simd_ssse3_rot, @function
/* void simd_ssse3_rot(const uint32_t in[4], uint32_t out[4]);
   out[i] = ror32(bswap32(in[i]) + in[i], 4) */
simd_ssse3_rot:
	movdqu (%rdi), %xmm0
	movdqu (%rdi), %xmm2
	movdqa simd_byteflip(%rip), %xmm3
	pshufb %xmm3, %xmm0
	paddd %xmm2, %xmm0
	movdqa %xmm0, %xmm1
	psrld $4, %xmm1
	pslld $28, %xmm0
	por %xmm1, %xmm0
	movdqu %xmm0, (%rsi)
	ret
	.size simd_ssse3_rot, .-simd_ssse3_rot

	.globl simd_align
	.type simd_align, @function
/* void simd_align(const uint32_t in[8], uint32_t out[4]);
   out = { in[5], in[6], in[7], in[0] } via palignr
   (concat(src in[4..7] low, dst in[0..3] high) shifted right 4 bytes) */
simd_align:
	movdqu (%rdi), %xmm0
	movdqu 16(%rdi), %xmm6
	palignr $4, %xmm6, %xmm0
	movdqu %xmm0, (%rsi)
	ret
	.size simd_align, .-simd_align

	.globl simd_unpack
	.type simd_unpack, @function
/* void simd_unpack(const uint32_t in[4], uint32_t out[4]);
   out = { in[0], in[2], in[1], in[3] } via pshufd + punpckldq */
simd_unpack:
	movdqu (%rdi), %xmm0
	pshufd $0x4e, %xmm0, %xmm1
	punpckldq %xmm1, %xmm0
	movdqu %xmm0, (%rsi)
	ret
	.size simd_unpack, .-simd_unpack

	.globl simd_rorx
	.type simd_rorx, @function
/* uint64_t simd_rorx(uint64_t x); returns ror64(x, 13) */
simd_rorx:
	rorx $13, %rdi, %rax
	ret
	.size simd_rorx, .-simd_rorx

	.globl simd_bswap
	.type simd_bswap, @function
/* uint64_t simd_bswap(uint64_t x); returns bswap64(x) */
simd_bswap:
	mov %rdi, %rax
	bswap %rax
	ret
	.size simd_bswap, .-simd_bswap

	.globl simd_avx2_add
	.type simd_avx2_add, @function
/* void simd_avx2_add(const uint32_t a[8], const uint32_t b[8],
                      uint32_t out[16]);
   out[0..7]  = a[i] + b[i]
   out[8..15] = lane-swapped copy (vperm2i128) */
simd_avx2_add:
	vmovdqu (%rdi), %ymm0
	vmovdqu (%rsi), %ymm1
	vpaddd %ymm1, %ymm0, %ymm0
	vperm2i128 $0x01, %ymm0, %ymm0, %ymm1
	vmovdqu %ymm0, (%rdx)
	vmovdqu %ymm1, 32(%rdx)
	vzeroupper
	ret
	.size simd_avx2_add, .-simd_avx2_add

	.section .rodata
	.align 16
simd_byteflip:
	.byte 3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12
