/*
 * asm "i" operands folded from a const object through an explicit cast must
 * apply the target type's width and signedness: (unsigned char)256 is 0,
 * (unsigned short)0x1234 is 0x1234 and (signed char)0x180 is -128.
 */
extern int printf(const char *, ...);

#define CHECK(c) do { if (!(c)) { printf("asm_imm_cast: line %d: %s\n", __LINE__, #c); ++errors; } } while (0)

static int errors;

static const int k256 = 256;
static const int k1234 = 0x1234;
static const int kneg = 0x180;
static const int kbig = -1;

static int add_uchar(void)
{
	int z = 0;

	__asm__ volatile("addl %1, %0" : "+r"(z) : "i"((unsigned char)k256));
	return z;
}

static int add_ushort(void)
{
	int z = 0;

	__asm__ volatile("addl %1, %0" : "+r"(z) : "i"((unsigned short)k1234));
	return z;
}

static int add_schar(void)
{
	int z = 0;

	__asm__ volatile("addl %1, %0" : "+r"(z) : "i"((signed char)kneg));
	return z;
}

static int add_uint(void)
{
	int z = 0;

	__asm__ volatile("addl %1, %0" : "+r"(z) : "i"((unsigned int)kbig));
	return z;
}

int main(void)
{
	CHECK(add_uchar() == 0);
	CHECK(add_ushort() == 0x1234);
	CHECK(add_schar() == -128);
	CHECK(add_uint() == -1);

	if (errors) {
		printf("asm_imm_cast: %d failure(s)\n", errors);
		return 1;
	}
	return 0;
}
