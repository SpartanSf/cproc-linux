/* GNU __attribute__((cleanup(fn))) semantics: reverse declaration order,
 * block end, return, break/continue, for-init scope, goto scope exit and
 * same-scope goto (no premature cleanup). */
static int trace;

static void
clean_int(int *p)
{
	trace = trace * 10 + *p;
}

static int
block_order(void)
{
	int a __attribute__((cleanup(clean_int))) = 1;

	{
		int b __attribute__((cleanup(clean_int))) = 2;

		(void)b;
	}
	{
		int c __attribute__((cleanup(clean_int))) = 3;

		(void)c;
	}
	return 0;
}

static int
goto_out(int x)
{
	{
		int a __attribute__((cleanup(clean_int))) = 4;

		if (x)
			goto out;
		(void)a;
	}
out:
	return 0;
}

static int
goto_same_scope(void)
{
	int a __attribute__((cleanup(clean_int))) = 5;

	goto skip;
skip:
	return trace;
}

static void
loop_breaks(void)
{
	for (int i = 0; i < 3; i++) {
		int x __attribute__((cleanup(clean_int))) = i + 1;

		if (i == 1)
			continue;
		if (i == 2)
			break;
		(void)x;
	}
}

static void
for_init_scope(void)
{
	for (int i __attribute__((cleanup(clean_int))) = 9, j = 0; j < 1; j++) {
		(void)i;
	}
}

int
main(void)
{
	int r;

	trace = 0;
	block_order();
	if (trace != 231)
		return 1;

	trace = 0;
	goto_out(0);
	if (trace != 4)
		return 2;
	trace = 0;
	goto_out(1);
	if (trace != 4)
		return 3;

	trace = 0;
	r = goto_same_scope();
	if (r != 0 || trace != 5)
		return 4;

	trace = 0;
	loop_breaks();
	if (trace != 123)
		return 5;

	trace = 0;
	for_init_scope();
	if (trace != 9)
		return 6;
	return 0;
}
