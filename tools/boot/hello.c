/* Second binary for the boot smoke test: proves execve + ELF loading. */
#include <stdio.h>
#include <unistd.h>

int
main(void)
{
	static const char msg[] = "CPROC_BOOT: exec hello ok\n";

	(void)!write(1, msg, sizeof msg - 1);
	return 0;
}
