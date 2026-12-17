int main(void)
{
	int r;
	unsigned ur;
	unsigned long long ullr;
	long long lr;

	if (__builtin_add_overflow(10, 20, &r) || r != 30) return 1;
	if (!__builtin_add_overflow(2147483647, 1, &r)) return 2;
	if (__builtin_sub_overflow(10, 3, &r) || r != 7) return 3;
	if (!__builtin_sub_overflow(-2147483647 - 1, 1, &r)) return 4;
	if (__builtin_mul_overflow(6, 7, &r) || r != 42) return 5;
	if (!__builtin_mul_overflow(65536, 65536, &r)) return 6;
	if (!__builtin_add_overflow(4294967295u, 1u, &ur) || ur != 0u) return 7;
	if (__builtin_add_overflow(4294967295u, 0u, &ur) || ur != 4294967295u) return 8;
	if (__builtin_mul_overflow(4000000000ULL, 2ULL, &ullr) || ullr != 8000000000ULL) return 9;
	if (!__builtin_mul_overflow(4000000000000000000ULL, 8ULL, &ullr)) return 10;
	if (__builtin_add_overflow(-5LL, 3LL, &lr) || lr != -2LL) return 11;
	return 0;
}
