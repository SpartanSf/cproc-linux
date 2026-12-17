/* musl userland test: stdio formatting and file streams. */
#include <stdio.h>
#include <string.h>

int
main(void)
{
	char buf[64];
	if (snprintf(buf, sizeof buf, "%s-%d", "x", 42) != 4 ||
	    strcmp(buf, "x-42") != 0)
		return 1;

	FILE *f = fopen("stdio.tmp", "w");
	if (!f)
		return 2;
	if (fprintf(f, "hello %d\n", 7) < 0)
		return 3;
	if (fclose(f) != 0)
		return 4;

	f = fopen("stdio.tmp", "r");
	if (!f)
		return 5;
	if (!fgets(buf, sizeof buf, f) || strcmp(buf, "hello 7\n") != 0)
		return 6;
	if (fseek(f, 0, SEEK_END) != 0 || ftell(f) != 8)
		return 7;
	if (fseek(f, 6, SEEK_SET) != 0)
		return 8;
	if (fread(buf, 1, 1, f) != 1 || buf[0] != '7')
		return 9;
	if (fclose(f) != 0)
		return 10;
	if (remove("stdio.tmp") != 0)
		return 11;

	/* stdout is checked by the runner. */
	printf("stdio ok\n");
	return 0;
}
