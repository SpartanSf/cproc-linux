/* Regression tests for float constant codegen, IEEE reassociation,
 * zero identities, and portable cproc_strtod parsing. */
static int is_nan(double x) { return x != x; }

static double add_sub(double x) { return (x + 1.0) - 2.0; }
static double add_add(double x) { return (x + 1.0) + 2.0; }
static double mul_zero(double x) { return x * 0.0; }
static int int_mul_zero(int x) { return x * 0; }
static int int_and_zero(int x) { return x & 0; }

int main(void)
{
	double big = 1e16;
	double inf = 1e309;
	double nanv = 0.0 / 0.0;
	double frac = 1.2345678901234567890123456789;

	if (add_sub(big) != 9999999999999998.0) return 1;
	if (add_add(big) != 10000000000000002.0) return 2;
	if (!is_nan(mul_zero(inf))) return 3;
	if (!is_nan(mul_zero(nanv))) return 4;
	if (!(inf > 1e308)) return 5;
	if (0x1p4 != 16.0) return 6;
	if (!(0x1p1024 > 1e308)) return 7;
	if (1e-400 != 0.0) return 8;
	if (!(frac > 1.2345 && frac < 1.2346)) return 9;
	if (int_mul_zero(7) != 0) return 10;
	if (int_and_zero(7) != 0) return 11;
	return 0;
}
