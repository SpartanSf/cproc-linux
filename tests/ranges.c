static int classify(int x)
{
	switch (x) {
	case -5 ... -2: return 1;
	case 0: return 2;
	case 3 ... 7: return 3;
	default: return 4;
	}
}


static int big(unsigned int x)
{
	switch (x) {
	case 0x70000000u ... 0x7fffffffu: return 1;
	case 0x10u ... 0x20u: return 2;
	default: return 0;
	}
}

int main(void)
{
	if (classify(-5) != 1 || classify(-3) != 1 || classify(-2) != 1) return 1;
	if (classify(-1) != 4) return 2;
	if (classify(0) != 2) return 3;
	if (classify(3) != 3 || classify(5) != 3 || classify(7) != 3) return 4;
	if (classify(2) != 4 || classify(8) != 4) return 5;
	if (big(0x6fffffffu) != 0 || big(0x70000000u) != 1 ||
	    big(0x7fffffffu) != 1 || big(0x80000000u) != 0) return 6;
	if (big(0x10u) != 2 || big(0x20u) != 2 || big(0x21u) != 0) return 7;
	return 0;
}
