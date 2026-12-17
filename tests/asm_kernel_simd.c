/* Functional check for the Linux kernel's x86 SIMD crypto primitives.
 *
 * The objects are the ones the kernel build produced with the replacement
 * assembler (build/src/linux-7.4-rc7/lib/crypto/x86/*.o), so this links the
 * real sha256-ssse3/avx/avx2/ni and blake2s-core code against a host
 * reference implementation of SHA-256 and BLAKE2s and compares digests for
 * 1..40 blocks.
 *
 * Run through tests/asm_kernel_simd.sh (needs a completed 7.4 kernel
 * verifier build); the host CPU must support the instructions it executes.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct sha256_block_state { uint32_t h[8]; };
struct blake2s_ctx { uint32_t h[8]; uint32_t t[2]; uint32_t f[2]; };

extern void sha256_transform_ssse3(struct sha256_block_state *, const uint8_t *, size_t);
extern void sha256_transform_avx(struct sha256_block_state *, const uint8_t *, size_t);
extern void sha256_transform_rorx(struct sha256_block_state *, const uint8_t *, size_t);
extern void sha256_ni_transform(struct sha256_block_state *, const uint8_t *, size_t);
extern void blake2s_compress_ssse3(struct blake2s_ctx *, const uint8_t *, size_t, uint32_t);

static const uint32_t K[64] = {
0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};

static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha_compress(uint32_t h[8], const uint8_t *p, size_t n)
{
	while (n--) {
		uint32_t w[64], a,b,c,d,e,f,g,hh;
		for (int i = 0; i < 16; i++)
			w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 |
			       (uint32_t)p[4*i+2] << 8 | p[4*i+3];
		for (int i = 16; i < 64; i++) {
			uint32_t s0 = ror(w[i-15],7) ^ ror(w[i-15],18) ^ (w[i-15] >> 3);
			uint32_t s1 = ror(w[i-2],17) ^ ror(w[i-2],19) ^ (w[i-2] >> 10);
			w[i] = w[i-16] + s0 + w[i-7] + s1;
		}
		a=h[0];b=h[1];c=h[2];d=h[3];e=h[4];f=h[5];g=h[6];hh=h[7];
		for (int i = 0; i < 64; i++) {
			uint32_t S1 = ror(e,6) ^ ror(e,11) ^ ror(e,25);
			uint32_t ch = (e & f) ^ (~e & g);
			uint32_t t1 = hh + S1 + ch + K[i] + w[i];
			uint32_t S0 = ror(a,2) ^ ror(a,13) ^ ror(a,22);
			uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
			uint32_t t2 = S0 + mj;
			hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
		}
		h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
		p += 64;
	}
}

static const uint32_t BIV[8] = {0x6A09E667,0xBB67AE85,0x3C6EF372,0xA54FF53A,
                                0x510E527F,0x9B05688C,0x1F83D9AB,0x5BE0CD19};
static const uint8_t SIGMA[10][16] = {
{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},{14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3},
{11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4},{7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8},
{9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13},{2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9},
{12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11},{13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10},
{6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5},{10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0}};

static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void blake2s_compress_c(struct blake2s_ctx *ctx, const uint8_t *data,
			       size_t nblocks, uint32_t inc)
{
	while (nblocks--) {
		uint32_t v[16], m[16];
		for (int i = 0; i < 16; i++)
			m[i] = (uint32_t)data[4*i] | (uint32_t)data[4*i+1] << 8 |
			       (uint32_t)data[4*i+2] << 16 | (uint32_t)data[4*i+3] << 24;
		for (int i = 0; i < 8; i++) v[i] = ctx->h[i];
		for (int i = 0; i < 8; i++) v[i+8] = BIV[i];
		ctx->t[0] += inc;
		if (ctx->t[0] < inc) ctx->t[1]++;
		v[12] ^= ctx->t[0]; v[13] ^= ctx->t[1];
		v[14] ^= ctx->f[0]; v[15] ^= ctx->f[1];
#define G(a,b,c,d,x,y) do { \
	v[a] = v[a] + v[b] + x; v[d] = rotr32(v[d] ^ v[a], 16); \
	v[c] = v[c] + v[d];     v[b] = rotr32(v[b] ^ v[c], 12); \
	v[a] = v[a] + v[b] + y; v[d] = rotr32(v[d] ^ v[a], 8);  \
	v[c] = v[c] + v[d];     v[b] = rotr32(v[b] ^ v[c], 7);  } while (0)
		for (int r = 0; r < 10; r++) {
			G(0,4,8,12,m[SIGMA[r][0]],m[SIGMA[r][1]]);
			G(1,5,9,13,m[SIGMA[r][2]],m[SIGMA[r][3]]);
			G(2,6,10,14,m[SIGMA[r][4]],m[SIGMA[r][5]]);
			G(3,7,11,15,m[SIGMA[r][6]],m[SIGMA[r][7]]);
			G(0,5,10,15,m[SIGMA[r][8]],m[SIGMA[r][9]]);
			G(1,6,11,12,m[SIGMA[r][10]],m[SIGMA[r][11]]);
			G(2,7,8,13,m[SIGMA[r][12]],m[SIGMA[r][13]]);
			G(3,4,9,14,m[SIGMA[r][14]],m[SIGMA[r][15]]);
		}
		for (int i = 0; i < 8; i++)
			ctx->h[i] ^= v[i] ^ v[i+8];
		data += 64;
	}
}

int main(void)
{
	uint8_t data[64 * 40];
	for (size_t i = 0; i < sizeof data; i++)
		data[i] = (uint8_t)(i * 37 + 11);
	int bad = 0;
	for (size_t blocks = 1; blocks <= 40; blocks++) {
		struct sha256_block_state ref, t;
		uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
				 0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
		sha_compress(h, data, blocks);
		memcpy(ref.h, h, sizeof h);
		struct { const char *name; void (*fn)(struct sha256_block_state *, const uint8_t *, size_t); } fns[] = {
			{"ssse3", sha256_transform_ssse3}, {"avx", sha256_transform_avx},
			{"rorx", sha256_transform_rorx}, {"ni", sha256_ni_transform},
		};
		for (int i = 0; i < 4; i++) {
			t = (struct sha256_block_state){{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
				0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}};
			fns[i].fn(&t, data, blocks);
			if (memcmp(&t, &ref, 32) != 0) {
				printf("sha256 %s MISMATCH at %zu blocks\n", fns[i].name, blocks);
				bad = 1;
			}
		}
	}
	for (size_t blocks = 1; blocks <= 40; blocks++) {
		struct blake2s_ctx c1, c2;
		memset(&c1, 0, sizeof c1); memset(&c2, 0, sizeof c2);
		memcpy(c1.h, BIV, sizeof BIV); memcpy(c2.h, BIV, sizeof BIV);
		c1.t[0] = c2.t[0] = 128; c1.t[1] = c2.t[1] = 0;
		c1.f[0] = c2.f[0] = 0; c1.f[1] = c2.f[1] = 0;
		blake2s_compress_c(&c1, data, blocks, 64);
		blake2s_compress_ssse3(&c2, data, blocks, 64);
		if (memcmp(c1.h, c2.h, 32) != 0 || c1.t[0] != c2.t[0] || c1.t[1] != c2.t[1]) {
			printf("blake2s MISMATCH at %zu blocks\n", blocks);
			bad = 1;
		}
	}
	printf(bad ? "kernel SIMD crypto: FAIL\n" : "kernel SIMD crypto: ok\n");
	return bad;
}
