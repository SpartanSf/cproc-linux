#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "cc.h"

struct func *curfunc;
static bool label(struct func *, struct scope *);

/* cproc-linux: block-scoped GNU labels (__label__).  A declaration in a
 * scope allocates a fresh label block; lookups walk enclosing scopes and
 * fall back to function-scoped labels. */
void
declarelabel(struct func *f, struct scope *s, char *name)
{
	struct mapkey k;
	struct gotolabel *g;
	static unsigned id;
	char *uname;
	size_t idx;

	if (!f)
		error(&tok.loc, "__label__ declaration outside function");
	if (!s->labels.len) {
		/* check if already declared in this scope */
		mapinit(&s->labels, 16);
	} else {
		mapkey(&k, name, strlen(name));
		if (mapget(&s->labels, &k, NULL))
			return;
	}
	uname = xmalloc(strlen(name) + 32);
	snprintf(uname, strlen(name) + 32, "%s.__lbl%u", name, ++id);
	g = funcgoto(f, uname);
	mapkey(&k, name, strlen(name));
	mapput(&s->labels, &k, &idx);
	s->labels.vals[idx].p = g;
}

static char *
inllabelname(char *name)
{
	char *p;
	size_t n;

	if (!inlcur)
		return name;
	n = strlen(name) + 32;
	p = xmalloc(n);
	snprintf(p, n, "__inl%u_%s", inlcur->labelid, name);
	return p;
}

struct gotolabel *
scopelabel(struct func *f, struct scope *s, char *name)
{
	struct mapkey k;
	struct gotolabel *g;

	mapkey(&k, name, strlen(name));
	for (; s; s = s->parent) {
		if (s->labels.len) {
			g = mapget(&s->labels, &k, NULL);
			if (g)
				return g;
		}
	}
	return funcgoto(f, inllabelname(name));
}

/* Emit GNU cleanup attribute calls for all declarations in a scope. */
static void
runcleanup(struct func *f, struct scope *s)
{
	if (f && s)
		funcruncleanup(f, s);
}

static void
runcleanups_to(struct func *f, struct scope *s, struct scope *target)
{
	for (struct scope *t = s; t && t != target; t = t->parent)
		runcleanup(f, t);
}

/* GNU inline assembler syntax.  Top-level asm is emitted verbatim as QBE
 * rawasm.  Function-scope asm is lowered by funcasm() into a call to a
 * generated out-of-line thunk (rawasm) that carries the template with
 * operands bound to fixed registers/memory; see the comment in qbe.c. */
void
parseasm(struct scope *s, bool toplevel)
{
	struct stringlit lit;
	struct expr *e;
	struct asmoperand *ops = NULL;
	size_t nops = 0, nout = 0;
	char **clobs = NULL;
	size_t nclobs = 0;
	struct asmlabel *labels = NULL;
	size_t nlabels = 0;
	bool extended = false;
	bool isvolatile = false;
	char *tmpl;
	struct location asmkwloc = tok.loc;

	next(); /* consume asm */
	for (;;) {
		if (consume(TVOLATILE)) {
			isvolatile = true;
			continue;
		}
		if (consume(TINLINE))
			continue;
		if (consume(TGOTO))
			continue;
		break;
	}
	expect(TLPAREN, "after 'asm'");
	tokencheck(&tok, TSTRINGLIT, "for asm template");
	stringconcat(&lit, true);
	tmpl = lit.data;
	if (toplevel)
		emitrawasm(lit.data, lit.size ? lit.size - 1 : 0);
	for (int section = 0; section <= 4; ) {
		if (consume(TCOLON)) {
			section++;
			extended = true;
		} else if (consume(TCOLONCOLON)) {
			section += 2;
			extended = true;
		} else
			break;
		if (section > 4)
			error(&tok.loc, "too many ':' in asm statement");
		if (tok.kind == TRPAREN)
			break;
		if (tok.kind == TCOLON || tok.kind == TCOLONCOLON)
			continue;
		if (section <= 2) {
			do {
				char *name = NULL;
				char *cons;
				if (consume(TLBRACK)) {
					name = expect(TIDENT, "for asm operand name");
					expect(TRBRACK, "after asm operand name");
				}
				tokencheck(&tok, TSTRINGLIT, "for asm constraint");
				stringconcat(&lit, true);
				cons = lit.data;
				expect(TLPAREN, "after asm constraint");
				e = expr(s);
				expect(TRPAREN, "after asm operand");
				ops = xreallocarray(ops, nops + 1, sizeof *ops);
				ops[nops].constraint = cons;
				ops[nops].name = name;
				ops[nops].expr = e;
				nops++;
			} while (consume(TCOMMA));
			if (section == 1)
				nout = nops;
		} else if (section == 3) {
			do {
				tokencheck(&tok, TSTRINGLIT, "for asm clobber");
				stringconcat(&lit, true);
				clobs = xreallocarray(clobs, nclobs + 1, sizeof *clobs);
				clobs[nclobs++] = lit.data;
			} while (consume(TCOMMA));
		} else {
			do {
				char *name = expect(TIDENT, "for asm goto label");
				labels = xreallocarray(labels, nlabels + 1, sizeof *labels);
				labels[nlabels].name = name;
				labels[nlabels].go = NULL;
				nlabels++;
			} while (consume(TCOMMA));
		}
	}
	expect(TRPAREN, "after asm operands");
	if (tok.kind == TSEMICOLON)
		next();
	else if (!toplevel)
		expect(TSEMICOLON, "after asm statement");
	if (!toplevel) {
		for (size_t i = 0; i < nlabels; i++)
			labels[i].go = scopelabel(curfunc, s, labels[i].name);
		funcasm(curfunc, tmpl, ops, nops, nout,
		        clobs, nclobs, labels, nlabels, extended,
		        isvolatile, asmkwloc);
		for (size_t i = 0; i < nops; i++)
			delexpr(ops[i].expr);
	}
}

/* GNU statement expression: ({ ... }).  Lowers the compound statement
 * immediately into curfunc and returns the value of the last expression
 * statement (or void). */
struct expr *
stmtexpr(struct scope *s)
{
	struct func *outer = curfunc;
	struct func *f;
	struct scope *s2;
	struct type *lasttype = NULL;
	struct value *lastval = NULL;
	struct expr *e;
	bool isvoid;

	if (!outer)
		error(&tok.loc, "statement expression outside function");
	expect(TLBRACE, "to begin statement expression");
	s2 = mkscope(s);
	/* Parse the body into a separate function context; funcemitsub()
	 * splices its blocks at the point the expression is evaluated, so
	 * surrounding expression side effects are sequenced correctly. */
	f = mkstmtfunc(outer);
	curfunc = f;
	while (tok.kind != TRBRACE) {
		if (label(f, s2)) {
			lasttype = NULL;
			lastval = NULL;
			continue;
		}
		if (decl(s2, f)) {
			lasttype = NULL;
			lastval = NULL;
			continue;
		}
		switch (tok.kind) {
		case TLBRACE:
		case TIF:
		case TSWITCH:
		case TWHILE:
		case TDO:
		case TFOR:
		case TRETURN:
		case TBREAK:
		case TCONTINUE:
		case TGOTO:
		case T__ASM__:
		case TSEMICOLON:
			stmt(f, s2);
			lasttype = NULL;
			lastval = NULL;
			break;
		default:
			e = expr(s2);
			lastval = funcexpr(f, e);
			lasttype = e->type;
			delexpr(e);
			expect(TSEMICOLON, "after expression statement");
			break;
		}
	}
	runcleanup(f, s2);
	s2 = delscope(s2);
	next(); /* } */
	curfunc = outer;
	isvoid = !lasttype || lasttype == &typevoid || !lastval;
	e = mkexpr(EXPRTEMP, isvoid ? &typevoid : lasttype, NULL);
	e->u.temp = isvoid ? NULL : lastval;
	e->subfn = f;
	return e;
}

/* 6.8.1 Labeled statements */
static bool
label(struct func *f, struct scope *s)
{
	char *name;
	struct gotolabel *g;
	struct block *b;
	unsigned long long i;

	attr(s, NULL, 0);
	switch (tok.kind) {
	case TCASE:
		next();
		if (!s->switchcases)
			error(&tok.loc, "'case' label must be in switch");
		b = mkblock("switch_case");
		funclabel(f, b);
		i = intconstexpr(s, true);
		if (consume(TELLIPSIS)) {
			unsigned long long j, lo, hi, mask, umax;
			struct type *swt = s->switchcases->type;
			int bits = swt->u.arith.width ? swt->u.arith.width : (int)swt->size * 8;
			bool sgn = swt->u.arith.issigned;

			j = intconstexpr(s, true);
			expect(TCOLON, "after case range");
			if (bits <= 0 || bits > 64)
				bits = 64;
			mask = bits == 64 ? ~0ULL : (1ULL << bits) - 1;
			umax = mask;
			if (sgn) {
				long long si, sj, v;

				si = (long long)(i & mask);
				if (bits < 64 && (si & (1LL << (bits - 1))))
					si |= ~(long long)mask;
				sj = (long long)(j & mask);
				if (bits < 64 && (sj & (1LL << (bits - 1))))
					sj |= ~(long long)mask;
				if (sj < si)
					error(&tok.loc, "empty case range");
				if (sj - si > 256) {
					lo = (unsigned long long)si & mask;
					hi = (unsigned long long)sj & mask;
					if (si < 0 && sj >= 0) {
						/* Split a signed range crossing zero
						 * into its unsigned-ordered halves. */
						switchcaserange(s->switchcases, lo, umax, b);
						switchcaserange(s->switchcases, 0, hi, b);
					} else {
						switchcaserange(s->switchcases, lo, hi, b);
					}
				} else {
					for (v = si; ; v++) {
						switchcase(s->switchcases,
						           (unsigned long long)v & mask, b);
						if (v == sj)
							break;
					}
				}
			} else {
				lo = i & mask;
				hi = j & mask;
				if (hi < lo)
					error(&tok.loc, "empty case range");
				if (hi - lo > 256) {
					switchcaserange(s->switchcases, lo, hi, b);
				} else {
					for (unsigned long long v = lo; ; v++) {
						switchcase(s->switchcases, v, b);
						if (v == hi)
							break;
					}
				}
			}
		} else {
			struct type *swt = s->switchcases->type;
			int bits = swt->u.arith.width ? swt->u.arith.width : (int)swt->size * 8;

			if (bits <= 0 || bits > 64)
				bits = 64;
			if (bits < 64)
				i &= (1ULL << bits) - 1;
			switchcase(s->switchcases, i, b);
			expect(TCOLON, "after case expression");
		}
		break;
	case TDEFAULT:
		next();
		if (!s->switchcases)
			error(&tok.loc, "'default' label must be in switch");
		if (s->switchcases->defaultlabel)
			error(&tok.loc, "multiple 'default' labels");
		expect(TCOLON, "after 'default'");
		s->switchcases->defaultlabel = mkblock("switch_default");
		funclabel(f, s->switchcases->defaultlabel);
		break;
	default:
		if (tok.kind < TIDENT)
			return false;
		name = tokenstr(tok.kind);
		if (!peek(TCOLON))
			return false;
		g = scopelabel(f, s, name);
		g->defined = true;
		g->scope = s;
		funclabel(f, g->label);
		break;
	}
	return true;
}

static void
labelstmt(struct func *f, struct scope *s)
{
	while (label(f, s))
		;
	stmt(f, s);
}

/* 6.8 Statements and blocks */
void
stmt(struct func *f, struct scope *s)
{
	char *name;
	struct expr *e;
	struct type *t;
	struct value *v;
	struct block *b[4];
	struct switchcases swtch;

	attr(s, NULL, 0);
	switch (tok.kind) {
	/* 6.8.2 Compound statement */
	case TLBRACE:
		next();
		s = mkscope(s);
		while (tok.kind != TRBRACE) {
			if (!label(f, s) && !decl(s, f))
				stmt(f, s);
		}
		runcleanup(f, s);
		s = delscope(s);
		next();
		break;

	/* 6.8.3 Expression statement */
	case TSEMICOLON:
		next();
		break;
	default:
		e = expr(s);
		v = funcexpr(f, e);
		delexpr(e);
		expect(TSEMICOLON, "after expression statement");
		break;

	/* 6.8.4 Selection statement */
	case TIF:
		next();
		s = mkscope(s);
		expect(TLPAREN, "after 'if'");
		e = expr(s);
		t = e->type;
		if (!(t->prop & PROPSCALAR))
			error(&tok.loc, "controlling expression of if statement must have scalar type");
		b[0] = mkblock("if_true");
		b[1] = mkblock("if_false");
		funcbranch(f, e, b[0], b[1]);
		delexpr(e);
		expect(TRPAREN, "after expression");

		funclabel(f, b[0]);
		s = mkscope(s);
		labelstmt(f, s);
		s = delscope(s);

		if (consume(TELSE)) {
			b[2] = mkblock("if_join");
			funcjmp(f, b[2]);
			funclabel(f, b[1]);
			s = mkscope(s);
			labelstmt(f, s);
			s = delscope(s);
			funclabel(f, b[2]);
		} else {
			funclabel(f, b[1]);
		}
		s = delscope(s);
		break;
	case TSWITCH:
		next();

		s = mkscope(s);
		expect(TLPAREN, "after 'switch'");
		e = expr(s);
		expect(TRPAREN, "after expression");

		if (e->type->kind == TYPEINT128)
			error(&tok.loc, "switch statement controlling expression cannot have __int128 type");
		if (!(e->type->prop & PROPINT))
			error(&tok.loc, "controlling expression of switch statement must have integer type");
		e = exprpromote(e);

		swtch.root = NULL;
		swtch.ranges = NULL;
		swtch.rangestail = &swtch.ranges;
		swtch.type = e->type;
		swtch.defaultlabel = NULL;

		b[0] = mkblock("switch_cond");
		b[1] = mkblock("switch_join");

		v = funcexpr(f, e);
		funcjmp(f, b[0]);
		s = mkscope(s);
		s->breaklabel = b[1];
		s->breakscope = s;
		s->switchcases = &swtch;
		labelstmt(f, s);
		funcjmp(f, b[1]);

		funclabel(f, b[0]);
		funcswitch(f, v, &swtch, swtch.defaultlabel ? swtch.defaultlabel : b[1]);
		s = delscope(s);

		funclabel(f, b[1]);
		s = delscope(s);
		break;

	/* 6.8.5 Iteration statements */
	case TWHILE:
		next();
		s = mkscope(s);
		expect(TLPAREN, "after 'while'");
		e = expr(s);
		t = e->type;
		if (!(t->prop & PROPSCALAR))
			error(&tok.loc, "controlling expression of loop must have scalar type");
		expect(TRPAREN, "after expression");

		b[0] = mkblock("while_cond");
		b[1] = mkblock("while_body");
		b[2] = mkblock("while_join");

		funclabel(f, b[0]);
		funcbranch(f, e, b[1], b[2]);
		funclabel(f, b[1]);
		s = mkscope(s);
		s->continuelabel = b[0];
		s->continuescope = s;
		s->breaklabel = b[2];
		s->breakscope = s;
		labelstmt(f, s);
		s = delscope(s);
		funcjmp(f, b[0]);
		funclabel(f, b[2]);
		s = delscope(s);
		break;
	case TDO:
		next();

		b[0] = mkblock("do_body");
		b[1] = mkblock("do_cond");
		b[2] = mkblock("do_join");

		s = mkscope(s);
		s = mkscope(s);
		s->continuelabel = b[1];
		s->continuescope = s;
		s->breaklabel = b[2];
		s->breakscope = s;
		funclabel(f, b[0]);
		labelstmt(f, s);
		s = delscope(s);

		expect(TWHILE, "after 'do' statement");
		expect(TLPAREN, "after 'while'");
		funclabel(f, b[1]);
		e = expr(s);
		t = e->type;
		if (!(t->prop & PROPSCALAR))
			error(&tok.loc, "controlling expression of loop must have scalar type");
		expect(TRPAREN, "after expression");

		funcbranch(f, e, b[0], b[2]);
		funclabel(f, b[2]);
		s = delscope(s);
		expect(TSEMICOLON, "after 'do' statement");
		break;
	case TFOR: {
		struct block *inc_tail = NULL, *saved = NULL;
		next();
		expect(TLPAREN, "after 'for'");
		s = mkscope(s);
		if (!decl(s, f)) {
			if (tok.kind != TSEMICOLON) {
				e = expr(s);
				funcexpr(f, e);
				delexpr(e);
			}
			expect(TSEMICOLON, NULL);
		}

		b[0] = mkblock("for_cond");
		b[1] = mkblock("for_body");
		b[2] = mkblock("for_cont");
		b[3] = mkblock("for_join");

		funclabel(f, b[0]);
		if (tok.kind != TSEMICOLON) {
			e = expr(s);
			t = e->type;
			if (!(t->prop & PROPSCALAR))
				error(&tok.loc, "controlling expression of loop must have scalar type");
			funcbranch(f, e, b[1], b[3]);
			delexpr(e);
		}
		expect(TSEMICOLON, NULL);
		saved = funcgetend(f);
		if (tok.kind != TRPAREN) {
			/* Parse the increment expression now but direct any
			 * statement-expression IR straight into the not-yet-linked
			 * for_cont block, then restore. */
			funcsetend(f, b[2]);
			e = expr(s);
			inc_tail = funcgetend(f);
			funcsetend(f, saved);
		} else {
			e = NULL;
		}
		expect(TRPAREN, NULL);

		funclabel(f, b[1]);
		s = mkscope(s);
		s->breaklabel = b[3];
		s->breakscope = s;
		s->continuelabel = b[2];
		s->continuescope = s;
		labelstmt(f, s);
		s = delscope(s);

		if (e) {
			funcappendchain(f, b[2], inc_tail);
			funcexpr(f, e);
			delexpr(e);
		} else {
			funclabel(f, b[2]);
		}
		funcjmp(f, b[0]);
		funclabel(f, b[3]);
		runcleanup(f, s);
		s = delscope(s);
		break;
	}

	/* 6.8.6 Jump statements */
	case TGOTO:
		next();
		name = expect(TIDENT, "after 'goto'");
		funcgotoscope(f, scopelabel(f, s, name), s);
		expect(TSEMICOLON, "after 'goto' statement");
		break;
	case TCONTINUE:
		next();
		if (!s->continuelabel)
			error(&tok.loc, "'continue' statement must be in loop");
		runcleanups_to(f, s, s->continuescope);
		funcjmp(f, s->continuelabel);
		expect(TSEMICOLON, "after 'continue' statement");
		break;
	case TBREAK:
		next();
		if (!s->breaklabel)
			error(&tok.loc, "'break' statement must be in loop or switch");
		runcleanups_to(f, s, s->breakscope);
		funcjmp(f, s->breaklabel);
		expect(TSEMICOLON, "after 'break' statement");
		break;
	case TRETURN:
		next();
		t = functype(f);
		if (inlcur ? inlcur->rettype != &typevoid : t->base != &typevoid) {
			e = exprassign(expr(s), inlcur ? inlcur->rettype : t->base);
			v = funcexpr(f, e);
			delexpr(e);
		} else if (tok.kind != TSEMICOLON) {
			/* GNU extension: return <void expression>; in a void
			 * function, e.g. kernel ratelimit_default_init(). */
			e = expr(s);
			if (e->type != &typevoid)
				error(&tok.loc, "returning value from void function");
			funcexpr(f, e);
			delexpr(e);
			v = NULL;
		} else {
			v = NULL;
		}
		runcleanups_to(f, s, NULL);
		if (inlcur)
			funcinlret(f, v);
		else
			funcret(f, v);
		expect(TSEMICOLON, "after 'return' statement");
		break;

	case T__ASM__:
		parseasm(s, false);
		break;
	}
}
