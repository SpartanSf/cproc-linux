/* musl userland test: argc/argv, environment, malloc, qsort. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char **environ;

static int
cmp_int(const void *a, const void *b)
{
	int x = *(const int *)a;
	int y = *(const int *)b;
	return x < y ? -1 : x > y;
}

int
main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "argc=%d (expected 3)\n", argc);
		return 1;
	}
	if (strcmp(argv[1], "alpha") != 0 || strcmp(argv[2], "beta") != 0) {
		fprintf(stderr, "argv mismatch: %s %s\n", argv[1], argv[2]);
		return 2;
	}

	const char *env = getenv("CPROC_MUSL_ENV");
	if (!env || strcmp(env, "ok") != 0)
		return 3;
	int found = 0;
	for (char **p = environ; p && *p; p++)
		if (strcmp(*p, "CPROC_MUSL_ENV=ok") == 0)
			found = 1;
	if (!found)
		return 4;

	char *p = malloc(32);
	if (!p)
		return 5;
	memset(p, 'a', 31);
	p[31] = 0;
	char *q = realloc(p, 4096);
	if (!q)
		return 6;
	if (q[0] != 'a' || q[31] != 0)
		return 7;
	memset(q, 'b', 4095);
	q[4095] = 0;
	if (q[0] != 'b' || strlen(q) != 4095)
		return 8;
	free(q);

	int v[5] = {5, 1, 4, 2, 3};
	qsort(v, 5, sizeof v[0], cmp_int);
	for (int i = 0; i < 5; i++)
		if (v[i] != i + 1)
			return 8;

	printf("args-env ok\n");
	return 0;
}
