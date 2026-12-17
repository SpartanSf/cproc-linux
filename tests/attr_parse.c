/* Attribute parser syntax: C2x dummy attributes in many positions and GNU
 * packed/attribute placement. */
[[dummy]] int a, b;
int c, d [[dummy]];
int [[dummy]] x;
int array[8] [[dummy]];
struct [[dummy]] s { [[dummy]] int i; };
union [[dummy]] u { [[dummy]] int i; float [[dummy]] f; };
enum [[dummy]] e { E1 [[dummy]], E2 [[dummy]] = 123 };
[[dummy(attribute with parameters [123 456 ({+ -} if else)])]];
[[dummy1, dummy2, , dummy3]];
[[]];
[[dummy1]] [[dummy2]];

union [[gnu::packed]] up {
	int x;
	char y[5];
};
struct __attribute__((packed)) sp {
	char a;
	long long b;
	short c;
};

_Static_assert(sizeof(union up) == 5, "packed union");
_Static_assert(sizeof(struct sp) == 11, "packed struct");

int main(void)
{
	return (a + b + c + d + x == 0 && sizeof(array) == 32) ? 0 : 1;
}
