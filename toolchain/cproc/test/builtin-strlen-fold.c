#define MSG "abc"

_Static_assert(sizeof(MSG) - 1 == __builtin_strlen(MSG), "no NUL");
_Static_assert(__builtin_strlen("a\0b") == 1, "stops at NUL");

int f(void)
{
	return __builtin_strlen("hello");
}
