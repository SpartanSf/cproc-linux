/*
 * Stack locals over-aligned beyond 16 bytes (the kernel uses
 * __aligned(64) buffers on the stack).  QBE only offers alloc16, so the
 * frontend reserves align-1 extra bytes and rounds the pointer up; the
 * result must be aligned regardless of the function's frame alignment.
 */
struct big {
	char bytes[9];
};

static int check64(void)
{
	alignas(64) char buf[8];

	buf[0] = 1;
	buf[7] = 2;
	return (unsigned long)buf % 64 == 0 && buf[0] == 1 && buf[7] == 2;
}

static int check128(void)
{
	alignas(128) struct big b;

	b.bytes[0] = 3;
	b.bytes[8] = 4;
	return (unsigned long)&b % 128 == 0 && b.bytes[0] == 3 &&
	       b.bytes[8] == 4;
}

static int check_mixed(int n)
{
	alignas(64) int a[3];
	char pad = 1;
	alignas(32) long b = 5;

	a[n & 1] = 6;
	return (unsigned long)a % 64 == 0 && (unsigned long)&b % 32 == 0 &&
	       a[n & 1] == 6 && b == 5 && pad == 1;
}

int main(void)
{
	if (!check64())
		return 1;
	if (!check128())
		return 2;
	if (!check_mixed(1))
		return 3;
	if (!check_mixed(0))
		return 4;
	return 0;
}
