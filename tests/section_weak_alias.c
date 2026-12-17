__attribute__((section(".mytest_data"))) int insection = 42;
__attribute__((weak)) int weakvar = 7;
__attribute__((weak)) int weakfn(void) { return 3; }
int alias_target(void) { return 9; }
int alias_fn(void) __attribute__((alias("alias_target")));
__attribute__((section(".mytest_text"))) int sectionfn(void) { return 11; }

int main(void)
{
	if (insection != 42)
		return 1;
	if (weakvar != 7 || weakfn() != 3)
		return 2;
	if (alias_target() != 9 || alias_fn() != 9)
		return 3;
	if (sectionfn() != 11)
		return 4;
	return 0;
}
