static int side;
static int bump(int x) { side += x; return x; }

#define MDELAY_STYLE(n) \
	((__builtin_constant_p(n) && (n) <= 5) ? \
		({ int y = (n) * 1000; bump(100); y; }) : \
		({ int z = (n); int s = 0; while (z--) { s += 1; bump(1); } s; }))

int main(void)
{
	int val = ({ int a = 3; int b = 4; a * b + bump(1); });
	if (val != 13 || side != 1) return 1;
	side = 0;
	if (MDELAY_STYLE(2) != 2000 || side != 100) return 2;
	side = 0;
	if (MDELAY_STYLE(10) != 10 || side != 10) return 3;
	side = 0;
	if ((1 ? ({ side = 5; 10; }) : ({ side = 99; 20; })) != 10) return 4;
	if (side != 5) return 5;
	side = 0;
	if ((0 ? ({ side = 99; 20; }) : ({ side = 7; 30; })) != 30) return 6;
	if (side != 7) return 7;
	return 0;
}
