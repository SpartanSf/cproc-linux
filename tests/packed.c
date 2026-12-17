struct __attribute__((packed)) P {
	char c;
	int x;
	short s;
};

struct BF {
	unsigned a : 3;
	unsigned b : 5;
	unsigned c : 8;
};

int main(void)
{
	struct P p;
	if (sizeof(struct P) != 7) return 1;
	if (__builtin_offsetof(struct P, c) != 0) return 2;
	if (__builtin_offsetof(struct P, x) != 1) return 3;
	if (__builtin_offsetof(struct P, s) != 5) return 4;
	p.c = 1; p.x = 0x12345678; p.s = 9;
	if (p.c != 1 || p.x != 0x12345678 || p.s != 9) return 5;
	if (sizeof(struct BF) != 4) return 6;
	{ struct BF bf; bf.a = 5; bf.b = 17; bf.c = 200; if (bf.a != 5 || bf.b != 17 || bf.c != 200) return 7; }
	return 0;
}
