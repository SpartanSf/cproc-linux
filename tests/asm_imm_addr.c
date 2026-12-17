/*
 * asm "i" immediate operands whose value is the address of another symbol:
 * a const pointer initialised with an address constant must yield the
 * pointed-to symbol (not the address of the pointer object), and a bare
 * array designator must yield its address.  Non-const bare objects are
 * values, not addresses, and are covered by the negative tests.
 */
extern int printf(const char *, ...);

static int target;
static int other;
static int arr[8];
static const char text[] = "text";
int *const cp = &target;
static int *const cap = &arr[2];
const char *const ctext = text;

#define CHECK(c) do { if (!(c)) { printf("asm_imm_addr: line %d: %s\n", __LINE__, #c); ++errors; } } while (0)

static int errors;

static unsigned long imm_cp(void)
{
	unsigned long r;

	__asm__ volatile("movq %1, %0" : "=r"(r) : "i"(cp));
	return r;
}

static unsigned long imm_cap(void)
{
	unsigned long r;

	__asm__ volatile("movq %1, %0" : "=r"(r) : "i"(cap));
	return r;
}

static unsigned long imm_text(void)
{
	unsigned long r;

	__asm__ volatile("movq %1, %0" : "=r"(r) : "i"(text));
	return r;
}

static unsigned long imm_local(void)
{
	int *const lp = &other;
	unsigned long r;

	__asm__ volatile("movq %1, %0" : "=r"(r) : "i"(lp));
	return r;
}

static unsigned long imm_ptr_param(void)
{
	unsigned long r;

	__asm__ volatile("movq %1, %0" : "=r"(r) : "i"(ctext));
	return r;
}

int main(void)
{
	CHECK(imm_cp() == (unsigned long)&target);
	CHECK(imm_cap() == (unsigned long)&arr[2]);
	CHECK(imm_text() == (unsigned long)text);
	CHECK(imm_local() == (unsigned long)&other);
	CHECK(imm_ptr_param() == (unsigned long)text);
	CHECK(cp == &target);
	CHECK(cap == &arr[2]);

	if (errors) {
		printf("asm_imm_addr: %d failure(s)\n", errors);
		return 1;
	}
	return 0;
}
