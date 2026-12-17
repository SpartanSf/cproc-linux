/* Runtime check for tests/asm_simd.S: exercises instructions the
 * replacement assembler gained for the kernel's SIMD crypto code and
 * verifies the results against plain C.  Freestanding on purpose (no
 * <stdio.h>): glibc's floatn headers are outside what cproc supports, and
 * the existing regression tests only report through exit codes anyway.
 *
 * usage: asm_simd [features]
 *   features is a comma-separated list of CPU features the caller found in
 *   /proc/cpuinfo ("bmi2", "avx2"); missing features skip those checks.
 *
 * exit codes: 1 pshufb/paddd/psrld/pslld, 2 palignr, 3 pshufd/punpckldq,
 *             4 rorx, 5 bswap, 6 AVX2 vpaddd/vperm2i128.
 */

typedef unsigned int u32;
typedef unsigned long long u64;

extern void simd_ssse3_rot(const u32 in[4], u32 out[4]);
extern void simd_align(const u32 in[8], u32 out[4]);
extern void simd_unpack(const u32 in[4], u32 out[4]);
extern u64 simd_rorx(u64 x);
extern u64 simd_bswap(u64 x);
extern void simd_avx2_add(const u32 a[8], const u32 b[8], u32 out[16]);

static int has_feature(const char *list, const char *want)
{
	while (*list != '\0') {
		const char *a = list;
		const char *b = want;
		while (*a == *b && *b != '\0') {
			a++;
			b++;
		}
		if (*b == '\0' && (*a == '\0' || *a == ','))
			return 1;
		while (*list != '\0' && *list != ',')
			list++;
		if (*list == ',')
			list++;
	}
	return 0;
}

static u32 bswap32(u32 v)
{
	return (v >> 24) | ((v >> 8) & 0xff00U) |
	       ((v << 8) & 0xff0000U) | (v << 24);
}

static u32 ror32(u32 v, unsigned n)
{
	return (v >> n) | (v << (32 - n));
}

static u64 ror64(u64 v, unsigned n)
{
	return (v >> n) | (v << (64 - n));
}

static u64 bswap64(u64 v)
{
	u64 r = 0;
	int i;

	for (i = 0; i < 8; i++)
		r |= ((v >> (8 * i)) & 0xffU) << (8 * (7 - i));
	return r;
}

int main(int argc, char **argv)
{
	const u32 in4[4] = { 0x11223344U, 0x01020304U, 0xdeadbeefU, 7U };
	const u32 in8[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	const char *feat = argc > 1 ? argv[1] : "";
	u32 out[16];
	int i;

	simd_ssse3_rot(in4, out);
	for (i = 0; i < 4; i++)
		if (out[i] != ror32(bswap32(in4[i]) + in4[i], 4))
			return 1;

	/* palignr: concat(src low, dst high) >> 4 bytes */
	simd_align(in8, out);
	if (out[0] != in8[5] || out[1] != in8[6] ||
	    out[2] != in8[7] || out[3] != in8[0])
		return 2;

	simd_unpack(in4, out);
	if (out[0] != in4[0] || out[1] != in4[2] ||
	    out[2] != in4[1] || out[3] != in4[3])
		return 3;

	if (has_feature(feat, "bmi2") &&
	    simd_rorx(0x0123456789abcdefULL) != ror64(0x0123456789abcdefULL, 13))
		return 4;

	if (simd_bswap(0x0123456789abcdefULL) != 0xefcdab8967452301ULL ||
	    simd_bswap(0x0123456789abcdefULL) !=
		    bswap64(0x0123456789abcdefULL))
		return 5;

	if (has_feature(feat, "avx2")) {
		u32 a[8], b[8], want[16];

		for (i = 0; i < 8; i++) {
			a[i] = 1000U * (u32)(i + 1);
			b[i] = 7U * (u32)i;
		}
		simd_avx2_add(a, b, out);
		for (i = 0; i < 8; i++)
			want[i] = a[i] + b[i];
		for (i = 0; i < 4; i++) {
			want[8 + i] = want[4 + i];
			want[12 + i] = want[i];
		}
		for (i = 0; i < 16; i++)
			if (out[i] != want[i])
				return 6;
	}
	return 0;
}
