typedef unsigned long long u64;
typedef unsigned __int128 u128;
typedef __int128 s128;

u128 add(u128 a, u128 b) { return a + b; }
u128 sub(u128 a, u128 b) { return a - b; }
u128 mul(u128 a, u64 b) { return a * b; }
u128 mul64(u64 a, u64 b) { return (u128)a * b; }
u64 mulhi(u64 a, u64 b) { return (u64)(((u128)a * b) >> 64); }
u64 mulshr(u64 a, u64 b, unsigned int s) { return (u64)(((u128)a * b) >> s); }
u128 shl(u128 a, unsigned n) { return a << n; }
u128 shr(u128 a, unsigned n) { return a >> n; }
s128 sshr(s128 a, unsigned n) { return a >> n; }
u128 bit(u128 a, u128 b) { return (a & b) | (a ^ b); }
u128 neg(u128 a) { return -a; }
u128 not(u128 a) { return ~a; }
u128 preinc(u128 a) { return ++a; }
u128 postdec(u128 a) { return a--; }
int lt(u128 a, u128 b) { return a < b; }
int eq(u128 a, u128 b) { return a == b; }
int slt(s128 a, s128 b) { return a < b; }
u64 trunc(u128 a) { return (u64)a; }
u128 widen(s128 a) { return (u128)a; }
u128 fromint(int a) { return a; }
int truthy(u128 a) { return a ? 1 : 0; }
