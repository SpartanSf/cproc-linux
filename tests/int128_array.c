/* Negative: an array length cannot have __int128 type. */
typedef unsigned __int128 u128;

int table[(u128)4];

int main(void)
{
	return (int)(sizeof table / sizeof table[0]);
}
