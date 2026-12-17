#include "all.h"
#include <ctype.h>

enum {
	SecText,
	SecData,
	SecBss,
};

void
emitlnk(char *n, Lnk *l, int s, FILE *f)
{
	static char *sec[2][3] = {
		[0][SecText] = ".text",
		[0][SecData] = ".data",
		[0][SecBss] = ".bss",
		[1][SecText] = ".abort \"unreachable\"",
		[1][SecData] = ".section .tdata,\"awT\"",
		[1][SecBss] = ".section .tbss,\"awT\"",
	};
	char *pfx, *sfx;

	pfx = n[0] == '"' ? "" : T.assym;
	sfx = "";
	if (T.apple && l->thread) {
		l->sec = "__DATA";
		l->secf = "__thread_data,thread_local_regular";
		sfx = "$tlv$init";
		fputs(
			".section __DATA,__thread_vars,"
			"thread_local_variables\n",
			f
		);
		fprintf(f, "%s%s:\n", pfx, n);
		fprintf(f,
			"\t.quad __tlv_bootstrap\n"
			"\t.quad 0\n"
			"\t.quad %s%s%s\n\n",
			pfx, n, sfx
		);
	}
	if (l->sec) {
		fprintf(f, ".section %s", l->sec);
		if (l->secf && strcmp(l->secf, "\"aMS\"") == 0)
			fputs(",\"aMS\",@progbits,1", f);
		else if (l->secf)
			fprintf(f, ",%s", l->secf);
	} else
		fputs(sec[l->thread != 0][s], f);
	fputc('\n', f);
	if (l->align)
		fprintf(f, ".balign %d\n", l->align);
	if (l->hidden)
		fprintf(f, ".hidden %s%s\n", pfx, n);
	if (l->weak)
		fprintf(f, ".weak %s%s\n", pfx, n);
	else if (l->export)
		fprintf(f, ".globl %s%s\n", pfx, n);
	fprintf(f, "%s%s%s:\n", pfx, n, sfx);
}

void
emitfnlnk(char *n, Lnk *l, FILE *f)
{
	emitlnk(n, l, SecText, f);
}

void
emitdat(Dat *d, FILE *f)
{
	static struct {
		char decl[8];
		int64_t mask;
	} di[] = {
		[DB] = {"\t.byte", 0xffL},
		[DH] = {"\t.short", 0xffffL},
		[DW] = {"\t.int", 0xffffffffL},
		[DL] = {"\t.quad", -1L},
	};
	static int64_t zero;
	char *p;

	switch (d->type) {
	case DStart:
		zero = 0;
		break;
	case DEnd:
		p = d->name[0] == '"' ? "" : T.assym;
		if (d->lnk->common) {
			if (zero == -1)
				die("invalid common data definition");
			fprintf(f, ".comm %s%s,%"PRId64,
				p, d->name, zero);
			if (d->lnk->align)
				fprintf(f, ",%d", d->lnk->align);
			fputc('\n', f);
		}
		else {
			if (zero != -1) {
				emitlnk(d->name, d->lnk, SecBss, f);
				if (!T.apple)
					fprintf(f, "\t.type %s%s, @object\n", p, d->name);
				fprintf(f, "\t.fill %"PRId64",1,0\n", zero);
			}
			/* Object symbol size (needed by Linux 7.4 modpost). */
			if (!T.apple)
				fprintf(f, "\t.size %s%s, .-%s%s\n",
					p, d->name, p, d->name);
		}
		break;
	case DZ:
		if (zero != -1)
			zero += d->u.num;
		else
			fprintf(f, "\t.fill %"PRId64",1,0\n", d->u.num);
		break;
	default:
		if (zero != -1) {
			emitlnk(d->name, d->lnk, SecData, f);
			if (!T.apple) {
				p = d->name[0] == '"' ? "" : T.assym;
				fprintf(f, "\t.type %s%s, @object\n", p, d->name);
			}
			if (zero > 0)
				fprintf(f, "\t.fill %"PRId64",1,0\n", zero);
			zero = -1;
		}
		if (d->isstr) {
			if (d->type != DB)
				err("strings only supported for 'b' currently");
			fprintf(f, "\t.ascii %s\n", d->u.str);
		}
		else if (d->isref) {
			p = d->u.ref.name[0] == '"' ? "" : T.assym;
			fprintf(f, "%s %s%s%+"PRId64"\n",
				di[d->type].decl, p, d->u.ref.name,
				d->u.ref.off);
		}
		else {
			fprintf(f, "%s %"PRId64"\n",
				di[d->type].decl,
				d->u.num & di[d->type].mask);
		}
		break;
	}
}

typedef struct Asmbits Asmbits;

struct Asmbits {
	bits n;
	int size;
	Asmbits *link;
};

static Asmbits *stash;

int
stashbits(bits n, int size)
{
	Asmbits **pb, *b;
	int i;

	assert(size == 4 || size == 8 || size == 16);
	for (pb=&stash, i=0; (b=*pb); pb=&b->link, i++)
		if (size <= b->size && b->n == n)
			return i;
	b = emalloc(sizeof *b);
	b->n = n;
	b->size = size;
	b->link = 0;
	*pb = b;
	return i;
}

struct RawAsm {
	char *text;
	uint32_t symid;
	int conditional;
	struct RawAsm *next;
};
static struct RawAsm *rawasms, **rawasmtail = &rawasms;
static uchar *rawused;
static uint32_t rawusedlen;

static void
addrawasm0(char *text, uint32_t symid, int conditional)
{
	struct RawAsm *r = emalloc(sizeof *r);
	r->text = text;
	r->symid = symid;
	r->conditional = conditional;
	r->next = NULL;
	*rawasmtail = r;
	rawasmtail = &r->next;
}

void
addrawasm(char *text)
{
	addrawasm0(text, 0, 0);
}

void
addrawasmif(uint32_t symid, char *text)
{
	addrawasm0(text, symid, 1);
}

void
rawasm_markuse(uint32_t id)
{
	if (id >= rawusedlen) {
		uint32_t n = id + 256;
		rawused = realloc(rawused, n);
		if (!rawused)
			die("out of memory");
		memset(rawused + rawusedlen, 0, n - rawusedlen);
		rawusedlen = n;
	}
	rawused[id] = 1;
}

/* Record symbols called by a function after optimization so conditional
 * rawasm blocks whose thunk is unreachable/unused are not emitted. */
void
rawasm_scanfn(Fn *fn)
{
	Blk *b;
	Ins *i;
	Con *c;

	for (b = fn->start; b; b = b->link)
		for (i = b->ins; i < &b->ins[b->nins]; i++)
			if (i->op == Ocall && rtype(i->arg[0]) == RCon) {
				c = &fn->con[i->arg[0].val];
				if (c->type == CAddr)
					rawasm_markuse(c->sym.id);
			}
}

void
rawasm_walk(void cb(const char *, size_t))
{
	struct RawAsm *r;
	const char *s, *p;
	size_t n;

	for (r = rawasms; r; r = r->next) {
		s = r->text;
		for (p = s; *p;) {
			if (*p == '"' || *p == '\'') {
				char q = *p++;
				s = p;
				while (*p && *p != q) {
					if (*p == '\\' && p[1])
						p += 2;
					else
						p++;
				}
				n = p - s;
				if (n)
					cb(s, n);
				if (*p)
					p++;
				continue;
			}
			if (!((*p >= 'a' && *p <= 'z') ||
			      (*p >= 'A' && *p <= 'Z') ||
			      (*p >= '0' && *p <= '9') ||
			      *p == '_' || *p == '.' || *p == '$')) {
				p++;
				continue;
			}
			s = p;
			while ((*p >= 'a' && *p <= 'z') ||
			       (*p >= 'A' && *p <= 'Z') ||
			       (*p >= '0' && *p <= '9') ||
			       *p == '_' || *p == '.' || *p == '$')
				p++;
			n = p - s;
			cb(s, n);
		}
	}
}

static int
rawasm_scansec(const char *s, int cur)
{
	int stack[16], sp = 0;
	const char *p, *q;
	size_t n;

	while (*s) {
		p = s;
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '.') {
			if (strncmp(p, ".text", 5) == 0
			&& !(isalnum((uchar)p[5]) || p[5] == '_'))
				cur = 0;
			else if (strncmp(p, ".data", 5) == 0
			|| strncmp(p, ".bss", 4) == 0
			|| strncmp(p, ".rodata", 7) == 0
			|| strncmp(p, ".previous", 9) == 0)
				cur = 1;
			else if (strncmp(p, ".section", 8) == 0
			|| strncmp(p, ".pushsection", 12) == 0) {
				int push = p[1] == 'p';
				int was = cur;
				q = p + (push ? 12 : 8);
				while (*q == ' ' || *q == '\t')
					q++;
				if (*q == '"')
					q++;
				n = 0;
				while (q[n] && q[n] != '"'
				&& q[n] != ',' && q[n] != ' '
				&& q[n] != '\t' && q[n] != '\n')
					n++;
				cur = n == 5 && memcmp(q, ".text", 5) == 0
					? 0 : 1;
				if (push && sp < 16)
					stack[sp++] = was;
			} else if (strncmp(p, ".popsection", 11) == 0) {
				if (sp)
					cur = stack[--sp];
			}
		}
		while (*s && *s != '\n')
			s++;
		if (*s == '\n')
			s++;
	}
	return cur;
}

static void
emit_rawasms(FILE *f)
{
	struct RawAsm *r;
	size_t n;
	int cur = -1; /* unknown section state after preceding output */

	for (r = rawasms; r; r = r->next) {
		if (r->conditional &&
		    (r->symid >= rawusedlen || !rawused[r->symid]))
			continue;
		/* Top-level asm defaults to .text, and generated thunks are
		 * code; restore .text if preceding output left another
		 * section active.  Consecutive unconditional asm blocks keep
		 * any explicit section changes made by their own text. */
		if ((r->conditional || cur == -1) && cur != 0) {
			fputs("\t.text\n", f);
			cur = 0;
		}
		fputs(r->text, f);
		cur = rawasm_scansec(r->text, cur);
		n = strlen(r->text);
		if (n == 0 || r->text[n-1] != '\n')
			fputc('\n', f);
	}
}

static void
emitfin(FILE *f, char *sec[3])
{
	emit_aliases(f);
	emit_rawasms(f);
	Asmbits *b;
	int lg, i;
#ifndef ZEHNIX_NO_FLOAT
	union { int32_t i; float f; } u;
#endif

	if (!stash)
		return;
	fprintf(f, "/* floating point constants */\n");
	for (lg=4; lg>=2; lg--)
		for (b=stash, i=0; b; b=b->link, i++) {
			if (b->size == (1<<lg)) {
				fprintf(f,
					".section %s\n"
					".p2align %d\n"
					"%sfp%d:",
					sec[lg-2], lg, T.asloc, i
				);
				if (lg == 4)
					fprintf(f,
						"\n\t.quad %"PRId64
						"\n\t.quad 0\n\n",
						(int64_t)b->n);
				else if (lg == 3)
#ifndef ZEHNIX_NO_FLOAT
					{ double dv; memcpy(&dv, &b->n, sizeof dv);
					fprintf(f,
						"\n\t.quad %"PRId64
						" /* %f */\n\n",
						(int64_t)b->n, dv); }
#else
					fprintf(f,
						"\n\t.quad %"PRId64"\n\n",
						(int64_t)b->n);
#endif
				else if (lg == 2) {
#ifndef ZEHNIX_NO_FLOAT
					u.i = b->n;
					fprintf(f,
						"\n\t.int %"PRId32
						" /* %f */\n\n",
						u.i, (double)u.f);
#else
					fprintf(f,
						"\n\t.int %"PRId32"\n\n",
						(int32_t)b->n);
#endif
				}
			}
		}
	while ((b=stash)) {
		stash = b->link;
		free(b);
	}
}

void
elf_emitfin(FILE *f)
{
	static char *sec[3] = { ".rodata", ".rodata", ".rodata" };

	emitfin(f ,sec);
	fprintf(f, ".section .note.GNU-stack,\"\",@progbits\n");
}

void
elf_emitfnfin(char *fn, FILE *f)
{
	fprintf(f, ".type %s, @function\n", fn);
	fprintf(f, ".size %s, .-%s\n", fn, fn);
}

void
macho_emitfin(FILE *f)
{
	static char *sec[3] = {
		"__TEXT,__literal4,4byte_literals",
		"__TEXT,__literal8,8byte_literals",
		"__TEXT,__literal16,16byte_literals",
	};

	emitfin(f, sec);
}

void
pe_emitfin(FILE *f)
{
	static char *sec[3] = { ".rodata", ".rodata", ".rodata" };

	emitfin(f, sec);
}

static uint32_t *file;
static uint nfile;
static uint curfile;

uint
emitdbgfile(char *fn, FILE *f)
{
	uint32_t id;
	uint n;

	id = intern(fn);
	for (n=0; n<nfile; n++)
		if (file[n] == id) {
			/* gas requires positive
			 * file numbers */
			curfile = n + 1;
			return curfile;
		}
	if (!file)
		file = vnew(0, sizeof *file, PHeap);
	vgrow(&file, ++nfile);
	file[nfile-1] = id;
	curfile = nfile;
	fprintf(f, ".file %u %s\n", curfile, fn);
	return curfile;
}

void
emitdbgset(uint id)
{
	curfile = id;
}

void
emitdbgloc(uint line, uint col, FILE *f)
{
	if (col != 0)
		fprintf(f, "\t.loc %u %u %u\n", curfile, line, col);
	else
		fprintf(f, "\t.loc %u %u\n", curfile, line);
}
