/* An object-like expansion that ends in a function-like macro name
 * takes its '(' from the next source line (wave-3 C-8). */
#define F(x) ((x) + 1)
#define M F
int m = M
(41);
