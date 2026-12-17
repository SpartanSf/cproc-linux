typedef unsigned long long u64;
typedef unsigned __int128 u128;
typedef __int128 s128;

/* 128-bit constant expressions fold in the frontend, including static
 * initialisers, which are emitted as two 64-bit data items. */

u128 zero;
u128 one = 1;
u128 signedinit = -1;
u128 big = ((u128)1 << 64) + 2;
u128 shifted = (u128)1 << 100;
static const u128 table[] = { 0, 1, ((u128)0x8000000000000000ull << 64) | 0xffffffffffffffffull };

u128 fromconst(void)
{
	return ((u128)1 << 100) + 7;
}

u64 consthi(void)
{
	return (u64)((((u128)0x1122334455667788ull << 64) | 0x99aabbccddeeff00ull) >> 64);
}

int constcmp(void)
{
	return ((u128)1 << 64) > ((u128)1 << 63);
}

u128 constops(void)
{
	return (((u128)7 << 65) ^ ((u128)3 << 64)) + ((u128)~0ull >> 60);
}
