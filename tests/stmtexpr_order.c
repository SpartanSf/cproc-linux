/* Deferred statement-expression emission: sequencing across a comma of
 * statement expressions must preserve stores from the left operand before
 * evaluating the right operand (matches list_for_each_entry_safe macro). */
struct node { struct node *next; int v; };

static int
comma_order(void)
{
	int a, b;

	a = ({ int t = 5; t; }), b = ({ int u = a + 1; u; });
	return a == 5 && b == 6;
}

static int
loop_order(struct node *head)
{
	struct node *p, *n;
	int sum = 0;

	for (p = ({ void *m = (void *)head->next; (struct node *)((char *)m - 0); }),
	     n = ({ void *m = (void *)p->next; (struct node *)((char *)m - 0); });
	     p;
	     p = n, n = ({ void *m = (void *)(n ? n->next : 0); (struct node *)((char *)m - 0); })) {
		sum += p->v;
	}
	return sum;
}

int
main(void)
{
	struct node c = {0, 3}, b = {&c, 2}, a = {&b, 1}, head = {&a, 0};

	if (!comma_order())
		return 1;
	if (loop_order(&head) != 6)
		return 2;
	return 0;
}
