__asm__(
	".pushsection .myraw,\"a\",@progbits\n"
	".globl raw_marker\n"
	".type raw_marker, @object\n"
	"raw_marker:\n"
	".long 0x12345678\n"
	".size raw_marker, 4\n"
	".popsection\n"
);

int main(void) { return 0; }
