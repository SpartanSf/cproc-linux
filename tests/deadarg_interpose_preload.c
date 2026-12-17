/* LD_PRELOAD interposer for deadarg_interpose_lib.c: reads the parameter
 * the local definition ignores. */
int
f(int x)
{
	return x;
}
