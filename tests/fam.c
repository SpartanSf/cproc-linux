struct F {
	int n;
	int a[];
};

static struct F gf = { .n = 3, .a = { 10, 20, 30 } };
static struct F gz = { .n = 0 };

int main(void)
{
	struct F lf = { .n = 2, .a = { 4, 5 } };
	if (sizeof(struct F) != 4) return 1;
	if (gf.n != 3 || gf.a[0] != 10 || gf.a[1] != 20 || gf.a[2] != 30) return 2;
	if (gz.n != 0) return 3;
	if (lf.n != 2 || lf.a[0] != 4 || lf.a[1] != 5) return 4;
	return 0;
}
