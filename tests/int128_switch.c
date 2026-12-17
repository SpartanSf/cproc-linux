/* Negative: a switch controlling expression cannot have __int128 type. */
typedef unsigned __int128 u128;

int selector(u128 x)
{
	switch (x) {
	case 0:
		return 1;
	case 1:
		return 2;
	}
	return 0;
}

int main(void)
{
	return selector(0);
}
