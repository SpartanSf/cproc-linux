/* dlsym check for tests/self-test.sh: objcopy --prefix-symbols must leave
 * the dynamic symbol table of a shared object alone, so the exported names
 * still resolve at run time.  Built with the host compiler and run against
 * a .so that the replacement objcopy rewrote. */
#include <dlfcn.h>
#include <stdio.h>

int main(int argc, char **argv)
{
	if (argc != 2) return 2;
	void *h = dlopen(argv[1], RTLD_NOW);
	if (!h) {
		printf("dlopen: %s\n", dlerror());
		return 1;
	}
	int (*fn)(int) = (int (*)(int))dlsym(h, "exported_fn");
	int *var = (int *)dlsym(h, "exported_var");
	if (!fn || !var) {
		printf("dlsym failed\n");
		return 1;
	}
	printf("ok %d %d\n", fn(1), *var);
	return 0;
}
