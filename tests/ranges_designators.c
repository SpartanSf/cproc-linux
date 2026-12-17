/* GNU range designators: struct arrays, member chains, nested ranges,
 * implicit continuation, and incomplete/complete arrays. */
struct P { int x; int y; };

static struct P arr1[3] = { [0 ... 2] = { 1, 2 } };
static struct P arr2[3] = { [1 ... 2].y = 7 };
static int nested[2][3] = { [0 ... 1][0 ... 2] = 5 };
static int cont[6] = { [0 ... 2] = 1, 4 };
static int mixed[6] = { 9, [1 ... 2] = 3, 8 };
static struct P mat[2][2] = { [0 ... 1][0 ... 1] = { 4, 5 } };
static int neg[10] = { [0 ... 9] = -1 };
static int row[2][3] = { [1][0 ... 2] = 6 };

int main(void)
{
	int i, j;

	for (i = 0; i < 3; i++)
		if (arr1[i].x != 1 || arr1[i].y != 2)
			return 1;
	if (arr2[0].y != 0 || arr2[1].y != 7 || arr2[2].y != 7)
		return 2;
	for (i = 0; i < 2; i++)
		for (j = 0; j < 3; j++)
			if (nested[i][j] != 5)
				return 3;
	if (cont[0] != 1 || cont[1] != 1 || cont[2] != 1 ||
	    cont[3] != 4 || cont[4] != 0)
		return 4;
	if (mixed[0] != 9 || mixed[1] != 3 || mixed[2] != 3 ||
	    mixed[3] != 8 || mixed[4] != 0)
		return 5;
	for (i = 0; i < 2; i++)
		for (j = 0; j < 2; j++)
			if (mat[i][j].x != 4 || mat[i][j].y != 5)
				return 6;
	for (i = 0; i < 10; i++)
		if (neg[i] != -1)
			return 7;
	for (i = 0; i < 3; i++)
		if (row[0][i] != 0 || row[1][i] != 6)
			return 8;
	return 0;
}
