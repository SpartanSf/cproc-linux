/*
 * __builtin_strlen of a string literal folds to the length up to the first
 * NUL.  The kernel uses this in a static assertion that rejects embedded
 * NUL bytes in MODULE_INFO strings (include/linux/moduleparam.h), so the
 * fold must happen at translation time and must stop at the first NUL.
 */
#define MSG "kernel"

_Static_assert(sizeof(MSG) - 1 == __builtin_strlen(MSG), "no embedded NUL");
_Static_assert(__builtin_strlen("") == 0, "empty literal");
_Static_assert(__builtin_strlen("abc") == 3, "plain literal");
_Static_assert(__builtin_strlen("a\0bc") == 1, "embedded NUL stops the count");

static int runtime(const char *s)
{
	return __builtin_strlen(s);
}

int main(void)
{
	if (__builtin_strlen("hello") != 5)
		return 1;
	if (runtime("world") != 5)
		return 2;
	if (runtime("") != 0)
		return 3;
	return 0;
}
