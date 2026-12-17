/* Negative test: a range designator exceeding a complete array must be
 * diagnosed and must not resize the array.  Expected: compile error
 * "index designator is larger than array length". */
int a[4] = { [3 ... 5] = 1 };
int f(void) { return sizeof(a); }
