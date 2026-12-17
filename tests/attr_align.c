/* GNU aligned attribute semantics: typedefs do not mutate shared types,
 * per-declarator state is reset across commas, and type-first struct member
 * attributes are honored. */
typedef int I16 __attribute__((aligned(16)));
typedef int __attribute__((aligned(16))) pre_t;
typedef long long LL4 __attribute__((aligned(4)));

struct S { int x; };
typedef struct S S16 __attribute__((aligned(16)));

struct A { int __attribute__((aligned(16))) x; };
struct B { int x __attribute__((aligned(16))); };
struct C { char c; struct A a; };
struct D { char c; struct B b; };

struct S __attribute__((aligned(32))) v;
struct S arr[2];

int a __attribute__((aligned(16))), b;
int c __attribute__((aligned(32))), d __attribute__((aligned(8)));
int __attribute__((aligned(16))) a1, a2;

_Static_assert(_Alignof(I16) == 16, "I16 align");
_Static_assert(_Alignof(pre_t) == 16, "pre_t align");
_Static_assert(_Alignof(LL4) == 4, "LL4 lower align");
_Static_assert(_Alignof(int) == 4, "int align unchanged");
_Static_assert(_Alignof(struct S) == 4, "struct S align unchanged");
_Static_assert(sizeof(struct S) == 4, "struct S size unchanged");
_Static_assert(_Alignof(S16) == 16, "S16 align");
_Static_assert(sizeof(S16) == 4, "S16 size unchanged");
_Static_assert(sizeof(struct A) == 16, "A size");
_Static_assert(sizeof(struct B) == 16, "B size");
_Static_assert(sizeof(struct C) == 32, "C size");
_Static_assert(sizeof(struct D) == 32, "D size");
_Static_assert(sizeof(arr) == 8, "arr size unchanged");

int main(void)
{
	if ((unsigned long)&a % 16 != 0) return 1;
	if (((unsigned long)&b - (unsigned long)&a) != 4) return 2;
	if (((unsigned long)&d - (unsigned long)&c) != 8) return 3;
	if ((unsigned long)&a1 % 16 != 0 || (unsigned long)&a2 % 16 != 0) return 4;
	if ((unsigned long)&v % 32 != 0) return 5;
	if (sizeof(struct S) != 4 || _Alignof(struct S) != 4) return 6;
	return 0;
}
