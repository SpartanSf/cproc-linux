/* Ordinary variables named `string` must not be treated as string literals. */
static int f(void)
{
	static int string = 5;
	string = 7;
	return string;
}

static int string = 5;
static int g(void)
{
	string += 2;
	return string;
}

static int literal(void)
{
	const char *s = "hello";
	return s[0] + s[4];
}

int main(void)
{
	if (f() != 7) return 1;
	if (g() != 7) return 2;
	if (g() != 9) return 3;
	if (literal() != 'h' + 'o') return 4;
	return 0;
}
