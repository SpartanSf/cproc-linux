typedef __int128 s128;
typedef unsigned __int128 u128;

int *advance(int *p, s128 i)
{
	return p + i;
}

int index(int *p, u128 i)
{
	return p[i];
}

u128 shift_by(s128 n)
{
	return (u128)1 << n;
}

int nullpt(u128 z)
{
	int *p = (u128)0;

	return p == 0 && z == 0;
}
