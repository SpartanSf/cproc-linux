typedef union {
	int *ip;
	unsigned int *up;
} __attribute__((transparent_union)) arg_t;

static int read_ip(arg_t a) { return *a.ip; }
static unsigned int read_up(arg_t a) { return *a.up; }

int main(void)
{
	int i = 7;
	unsigned int u = 9;
	if (read_ip(&i) != 7) return 1;
	if (read_up(&u) != 9) return 2;
	return 0;
}
