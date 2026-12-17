/* Negative test: unsafe inline asm templates that cannot be represented by
 * the out-of-line thunk must fail loudly at assembly/compile time. */
void f(void) { asm volatile("ret"); }
void g(void) { asm volatile("pushq %rbx; popq %rbx"); }
void h(void) { unsigned long x; asm volatile("movq %%rsp, %0" : "=m"(x)); }
void i(void) { asm volatile("jmp outside"); }
