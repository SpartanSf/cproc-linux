/* Signed, unsigned, cross-zero, nested-promoted and >256 case ranges. */
static int f(int x)
{
	switch (x) {
	case -2 ... 2: return 20;
	case 5 ... 7: return 30;
	case -10 ... -5: return 40;
	default: return 50;
	}
}

static int g(unsigned x)
{
	switch (x) {
	case 0 ... 500: return 1;
	case 600 ... 1000: return 2;
	default: return 3;
	}
}

static long h(long x)
{
	switch (x) {
	case -1000 ... 1000: return 1;
	case 1001: return 2;
	default: return 3;
	}
}

static int k(unsigned char x)
{
	switch (x) {
	case 250 ... 255: return 1;
	case 0 ... 3: return 2;
	default: return 3;
	}
}

int main(void)
{
	if (f(-2) != 20 || f(-1) != 20 || f(0) != 20 || f(2) != 20) return 1;
	if (f(3) != 50 || f(-3) != 50) return 2;
	if (f(5) != 30 || f(7) != 30 || f(8) != 50) return 3;
	if (f(-10) != 40 || f(-5) != 40 || f(-4) != 50) return 4;
	if (g(0) != 1 || g(500) != 1 || g(501) != 3 || g(1000) != 2 ||
	    g(1001) != 3) return 5;
	if (h(-1000) != 1 || h(1000) != 1 || h(-1001) != 3 || h(1001) != 2)
		return 6;
	if (k(250) != 1 || k(255) != 1 || k(0) != 2 || k(3) != 2 ||
	    k(100) != 3) return 7;
	return 0;
}
