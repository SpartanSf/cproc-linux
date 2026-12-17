/* GNU ", ## __VA_ARGS__" elision only when the argument is omitted
 * (wave-3 C-7). */
#define EMPTY
#define M(x, ...) [x, ## __VA_ARGS__]
#define N(x, ...) [x ,##__VA_ARGS__]
A M(a)
B M(a,)
C M(a, )
D M(a, EMPTY)
E M(a, 1)
F N(a)
G N(a,)
H N(a, EMPTY)
I M(a,b,c)
J M(a,/**/)
