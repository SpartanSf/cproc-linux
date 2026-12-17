/* Statement-expression side effects under folded identities and `return'
 * from inside a statement expression. */
static int sidec;

static int side(void)
{
	sidec++;
	return 1;
}

static int a(void) { return ({ side(); 1; }) * 0; }
static int b(void) { return ({ side(); 1; }) & 0; }
static int c(void) { return ({ side(); 1; }) && 0; }
static int d(void) { return ({ side(); 1; }) || 1; }
static int e(int x) { return x * ({ side(); 1; }) * 0; }
static int f(int x)
{
	int y = ({ if (x) return 7; 3; });
	return y + 1;
}
static int g(int x)
{
	return ({ if (x) return 9; 4; });
}
static int h(void) { return ({ return 5; 1; }); }
static int vf(int x)
{
	({ if (x) return 2; });
	return 3;
}

int main(void)
{
	if (a() != 0 || b() != 0 || c() != 0 || d() != 1 || e(3) != 0)
		return 1;
	if (sidec != 5)
		return 2;
	if (f(1) != 7 || f(0) != 4)
		return 3;
	if (g(1) != 9 || g(0) != 4)
		return 4;
	if (h() != 5)
		return 5;
	if (vf(1) != 2 || vf(0) != 3)
		return 6;
	return 0;
}
