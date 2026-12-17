typedef unsigned __int128 u128;

int selector(u128 x)
{
	switch (x) {
	case 0:
		return 1;
	}
	return 0;
}
