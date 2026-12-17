__attribute__((visibility("hidden"))) int hiddenfn(void) { return 1; }
__attribute__((visibility("internal"))) int internalfn(void) { return 2; }

int main(void)
{
	return hiddenfn() + internalfn() == 3 ? 0 : 1;
}
