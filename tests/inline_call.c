extern int ext_inline(int);
extern int helper_zero(int);
extern int helper_flags(unsigned long);

int main(void)
{
	if (ext_inline(4) != 5) return 1;
	if (helper_zero(9) != 0) return 2;
	if (helper_flags(0xffff) != 0) return 3;
	return 0;
}
