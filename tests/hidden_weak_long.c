/*
 * A weak hidden extern with a long name needs both assembler directives.
 * The directive buffer used to be sized for only one of them, truncating
 * the .hidden line for names longer than a few characters (or emitting a
 * partial directive).
 */
extern int aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
	__attribute__((weak, visibility("hidden")));
extern int bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
	__attribute__((weak, visibility("hidden")));
extern int c __attribute__((weak, visibility("hidden")));

int readall(void)
{
	return aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa +
	       bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb + c;
}

int main(void)
{
	return 0;
}
