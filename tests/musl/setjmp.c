/* musl userland test: setjmp/longjmp. */
#include <setjmp.h>
#include <stdio.h>

static jmp_buf env;

static void
jump(int value)
{
	longjmp(env, value);
}

int
main(void)
{
	volatile int marker = 7;
	volatile int r = setjmp(env);
	if (r == 0) {
		jump(42);
		return 1;
	}
	if (r != 42)
		return 2;
	if (marker != 7)
		return 3;
	printf("setjmp ok\n");
	return 0;
}
