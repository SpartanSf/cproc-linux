/* Kernel-cmodel huge folded symbol offsets must be materialized with a
 * 64-bit absolute relocation, not split into a base + offset add. */
extern char kcaddr_var[8];

char *
kcaddr_fold(void)
{
	return kcaddr_var + 0x80000000UL;
}

char *
kcaddr_fold_sub(void)
{
	return kcaddr_var - 0xffffffff80000000UL;
}
