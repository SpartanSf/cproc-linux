/* Calls call_f from deadarg_interpose_lib.c; the LD_PRELOADed f returns
 * its argument, so a successful exit proves the argument was not elided. */
extern int call_f(void);

int
main(void)
{
	return call_f() == 42 ? 0 : 1;
}
