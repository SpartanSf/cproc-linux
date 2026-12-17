extern int ext_inline(int);
inline __attribute__((gnu_inline)) int ext_inline(int x) { return x + 1; }

static inline int zero_stub(int x)
{
	if (1)
		return 0;
	return x + 1;
}

static inline int bit_and_zero(unsigned long flags)
{
	return (int)(flags & 0) + (flags && 0);
}

int helper_zero(int x) { return zero_stub(x); }
int helper_flags(unsigned long f) { return bit_and_zero(f); }
