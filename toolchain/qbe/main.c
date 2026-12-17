#include "all.h"
#include <string.h>
#include "config.h"
#include <ctype.h>
#ifdef _USERLAND
/* Cproc-Linux patch: Cproc-Linux libc has getopt.c but no <getopt.h> */
extern char *optarg;
extern int optind;
int getopt(int, char *const *, const char *);
#else
#include <getopt.h>
#endif

Target T;

char debug['Z'+1] = {
	['P'] = 0, /* parsing */
	['M'] = 0, /* memory optimization */
	['N'] = 0, /* ssa construction */
	['C'] = 0, /* copy elimination */
	['G'] = 0, /* gvn/gcm */
	['K'] = 0, /* if-conversion */
	['A'] = 0, /* abi lowering */
	['I'] = 0, /* instruction selection */
	['L'] = 0, /* liveness */
	['S'] = 0, /* spilling */
	['R'] = 0, /* reg. allocation */
};

extern Target T_amd64_sysv;
extern Target T_amd64_apple;
extern Target T_amd64_win;
extern Target T_arm64;
extern Target T_arm64_apple;
extern Target T_rv64;
extern Target T_i386; /* Cproc-Linux patch */
extern int amd64_nosse; /* Cproc-Linux patch: -no-sse (amd64/targ.c) */
int qbe_kernel_cmodel;
int qbe_code16;
int i386_regparm3;
int qbe_no_endbr;
extern void amd64_nosse_init(Target *); /* Cproc-Linux patch */

static Target *tlist[] = {
	&T_amd64_sysv,
	&T_amd64_apple,
	&T_amd64_win,
	&T_arm64,
	&T_arm64_apple,
	&T_rv64,
	&T_i386, /* Cproc-Linux patch */
	0
};
static FILE *outf;
static int dbg;
static Fn **fns;
static int nfns, capfns;

typedef struct Dbuf Dbuf;
struct Dbuf {
	char *name;
	Lnk lnk;
	Dat *ev;
	int nev, cap;
	int keep;
	unsigned char *cbytes;
	size_t csize;
	int cstate;
	Dbuf *next;
};
static Dbuf *dbufs, **dbuftail = &dbufs, *curdbuf;

static void
data(Dat *d)
{
	Dat ev;

	if (d->isref)
		qbe_inline_ref(d->u.ref.name);
	if (dbg)
		return;
	if (d->type == DStart) {
		curdbuf = emalloc(sizeof *curdbuf);
		*curdbuf = (Dbuf){0};
		curdbuf->name = d->name;
		curdbuf->lnk = *d->lnk;
		*dbuftail = curdbuf;
		dbuftail = &curdbuf->next;
	}
	if (!curdbuf)
		die("data event outside definition");
	if (curdbuf->nev >= curdbuf->cap) {
		curdbuf->cap = curdbuf->cap ? curdbuf->cap * 2 : 16;
		curdbuf->ev = realloc(curdbuf->ev, curdbuf->cap * sizeof curdbuf->ev[0]);
		if (!curdbuf->ev)
			die("out of memory");
	}
	ev = *d;
	ev.name = curdbuf->name;
	ev.lnk = &curdbuf->lnk;
	curdbuf->ev[curdbuf->nev++] = ev;
	if (d->type == DEnd)
		curdbuf = 0;
}

static void
symcanon(const char *s, size_t len, const char **p, size_t *n)
{
	if (len >= 2 && s[0] == '"' && s[len-1] == '"') {
		s++;
		len -= 2;
	}
	*p = s;
	*n = len;
}

static uint32_t
dbhashn(const char *s, size_t n)
{
	uint32_t h = 2166136261u;
	size_t i;
	for (i = 0; i < n; i++) {
		h ^= (unsigned char)s[i];
		h *= 16777619u;
	}
	return h;
}

typedef struct Dmap Dmap;
struct Dmap {
	Dbuf **tab;
	uint cap;
};

static Dbuf *
dmap_findn(Dmap *m, const char *name, size_t len)
{
	const char *p;
	size_t n;
	uint32_t h;

	symcanon(name, len, &p, &n);
	h = dbhashn(p, n) & (m->cap - 1);
	while (m->tab[h]) {
		const char *q;
		size_t qn;
		symcanon(m->tab[h]->name, strlen(m->tab[h]->name), &q, &qn);
		if (qn == n && memcmp(q, p, n) == 0)
			return m->tab[h];
		h = (h + 1) & (m->cap - 1);
	}
	return 0;
}

static Dbuf *
dmap_find(Dmap *m, const char *name)
{
	return dmap_findn(m, name, strlen(name));
}

static void
dmap_put(Dmap *m, Dbuf *db)
{
	const char *p;
	size_t n;
	uint32_t h;

	symcanon(db->name, strlen(db->name), &p, &n);
	h = dbhashn(p, n) & (m->cap - 1);
	while (m->tab[h])
		h = (h + 1) & (m->cap - 1);
	m->tab[h] = db;
}

struct Drawalk { Dmap *m; Dbuf **q; int *qt; };
static struct Drawalk *drawalk_cur;
static int keep_all_data;

static void
dtok(const char *s, size_t n)
{
	Dbuf *db;
	extern struct Drawalk *drawalk_cur;
	if (!drawalk_cur || !drawalk_cur->m)
		return;
	db = dmap_findn(drawalk_cur->m, s, n);
	if (db && !db->keep) {
		db->keep = 1;
		drawalk_cur->q[(*drawalk_cur->qt)++] = db;
	}
}
static void
emitkeptdata(Fn **fns, int nfns)
{
	Dbuf *db, **q;
	Dmap map;
	int i, qt, qh, changed;
	uint n, j;
	Con *c;
	Blk *b;
	Ins *ins;
	Phi *p;
	Ref r;
	int k;

	if (dbg || !dbufs)
		return;
	n = 0;
	for (db = dbufs; db; db = db->next)
		n++;
	map.cap = 16;
	while (map.cap < 2 * n + 8)
		map.cap *= 2;
	map.tab = emalloc(map.cap * sizeof map.tab[0]);
	memset(map.tab, 0, map.cap * sizeof map.tab[0]);
	for (db = dbufs; db; db = db->next)
		dmap_put(&map, db);
	q = emalloc((n + 1) * sizeof q[0]);
	qt = 0;
	/* Globals and symbols referenced by aliases are always kept.
	 * With multiple input files, a later file can reference data
	 * from this one, so keep all data conservatively. */
	for (db = dbufs; db; db = db->next) {
		if (keep_all_data || db->lnk.export || db->lnk.weak
		|| db->lnk.hidden || db->lnk.used || db->lnk.thread
		|| db->lnk.common || alias_mentions(db->name)) {
			db->keep = 1;
			q[qt++] = db;
		}
	}
	/* References from kept functions: inspect constants pool and refs. */
	for (i = 0; i < nfns; i++) {
		Fn *fn = fns[i];
		for (j = 1; j < (uint)fn->ncon; j++) {
			c = &fn->con[j];
			if (c->type != CAddr)
				continue;
			db = dmap_find(&map, str(c->sym.id));
			if (db && !db->keep) {
				db->keep = 1;
				q[qt++] = db;
			}
		}
		(void)b; (void)ins; (void)p; (void)r; (void)k;
	}
	/* References from raw asm (including compiler-emitted thunks). */
	drawalk_cur = emalloc(sizeof *drawalk_cur);
	drawalk_cur->m = &map;
	drawalk_cur->q = q;
	drawalk_cur->qt = &qt;
	rawasm_walk(dtok);
	drawalk_cur = 0;
	/* Transitive closure over data initializer references. */
	for (qh = 0; qh < qt; qh++) {
		db = q[qh];
		for (k = 0; k < db->nev; k++) {
			if (!db->ev[k].isref)
				continue;
			{
				Dbuf *t = dmap_find(&map, db->ev[k].u.ref.name);
				if (t && !t->keep) {
					t->keep = 1;
					q[qt++] = t;
				}
			}
		}
	}
	for (db = dbufs; db; db = db->next) {
		if (!db->keep)
			continue;
		for (k = 0; k < db->nev; k++) {
			emitdat(&db->ev[k], outf);
			if (db->ev[k].type == DEnd)
				fputs("/* end data */\n\n", outf);
		}
	}
	free(q);
	free(map.tab);
	(void)changed;
}

/* cproc-linux: fold integer loads from immutable local data definitions.
 *
 * cproc emits constant global arrays in QBE data blocks and lowers indexed
 * accesses to a computed address plus a load; QBE otherwise has no view of
 * the initializer bytes.  Folding these reads (only for non-exported symbols
 * in allocated read-only sections without relocations or string runs) turns
 * common lookup tables such as blake2s_sigma into immediates and lets the
 * dead address arithmetic disappear before SSA/selection. */
static Dmap constmap;
static int constmap_ready;

static int
constdata_section(Dbuf *db)
{
	const char *sec = db->lnk.sec;
	const char *fl = db->lnk.secf;

	if (db->lnk.export || db->lnk.weak || db->lnk.common
	|| db->lnk.thread || !sec || !fl)
		return 0;
	if (!strstr(sec, ".rodata") && !strstr(sec, ".srodata")
	&& !strstr(sec, "read_only"))
		return 0;
	if (!strchr(fl, 'a') || strchr(fl, 'w'))
		return 0;
	return 1;
}

static void
constmap_init(void)
{
	Dbuf *db;
	uint cap;
	int n = 0;

	if (constmap_ready)
		return;
	for (db = dbufs; db; db = db->next)
		n++;
	cap = 16;
	while (cap < 2u * (uint)n + 8)
		cap *= 2;
	constmap.cap = cap;
	constmap.tab = emalloc(cap * sizeof constmap.tab[0]);
	memset(constmap.tab, 0, cap * sizeof constmap.tab[0]);
	for (db = dbufs; db; db = db->next)
		dmap_put(&constmap, db);
	constmap_ready = 1;
}

static void
constmap_free(void)
{
	if (!constmap_ready)
		return;
	free(constmap.tab);
	constmap.tab = 0;
	constmap_ready = 0;
}

static int
constdata_bytes(Dbuf *db, const unsigned char **datap, size_t *sizep)
{
	Dat *e;
	unsigned char *buf;
	uint64_t sz = 0, off = 0;
	const uint64_t maxsz = 1u << 24;
	int k, w;

	if (db->cstate == 1) {
		*datap = db->cbytes;
		*sizep = db->csize;
		return 1;
	}
	if (db->cstate == 2)
		return 0;
	db->cstate = 2;
	if (!constdata_section(db) || db->nev < 2)
		return 0;
	for (k = 0; k < db->nev; k++) {
		e = &db->ev[k];
		if (e->isref || e->isstr)
			return 0;
		switch (e->type) {
		case DStart:
		case DEnd:
			break;
		case DB: w = 1; goto add;
		case DH: w = 2; goto add;
		case DW: w = 4; goto add;
		case DL: w = 8; goto add;
		case DZ:
			if (e->u.num < 0)
				return 0;
			if ((uint64_t)e->u.num > maxsz - sz)
				return 0;
			sz += (uint64_t)e->u.num;
			break;
		default:
			return 0;
		add:
			if ((uint64_t)w > maxsz - sz)
				return 0;
			sz += (uint64_t)w;
			break;
		}
	}
	buf = emalloc(sz ? (size_t)sz : 1);
	memset(buf, 0, sz ? (size_t)sz : 1);
	for (k = 0; k < db->nev; k++) {
		e = &db->ev[k];
		switch (e->type) {
		case DStart:
		case DEnd:
			break;
		case DB:
		case DH:
		case DW:
		case DL:
			w = e->type == DB ? 1 : e->type == DH ? 2
			  : e->type == DW ? 4 : 8;
			if (off > sz || (uint64_t)w > sz - off) {
				free(buf);
				return 0;
			}
			for (int b = 0; b < w; b++)
				buf[off + b] = (unsigned char)((uint64_t)e->u.num >> (8 * b));
			off += (uint64_t)w;
			break;
		case DZ:
			if (e->u.num < 0
			|| (uint64_t)e->u.num > sz - off) {
				free(buf);
				return 0;
			}
			off += (uint64_t)e->u.num;
			break;
		default:
			free(buf);
			return 0;
		}
	}
	if (off != sz) {
		free(buf);
		return 0;
	}
	db->cbytes = buf;
	db->csize = (size_t)sz;
	db->cstate = 1;
	*datap = buf;
	*sizep = (size_t)sz;
	return 1;
}

static int
foldbits(Fn *fn, Ref r, int64_t *v, int depth)
{
	Tmp *t;
	Con *c;

	if (depth > 4)
		return 0;
	if (rtype(r) == RCon) {
		if (r.val >= (uint)fn->ncon)
			return 0;
		c = &fn->con[r.val];
		if (c->type != CBits)
			return 0;
		*v = c->bits.i;
		return 1;
	}
	if (rtype(r) != RTmp || r.val < Tmp0 || r.val >= (uint)fn->ntmp)
		return 0;
	t = &fn->tmp[r.val];
	if (t->ndef != 1 || !t->def)
		return 0;
	if (t->def->op != Ocopy || t->def->cls != Kl)
		return 0;
	return foldbits(fn, t->def->arg[0], v, depth + 1);
}

static int
foldaddr(Fn *fn, Ref r, uint32_t *sid, int64_t *off, int depth)
{
	Tmp *t;
	Ins *i;
	Con *c;
	int64_t cv;
	int m;

	if (depth > 6)
		return 0;
	if (rtype(r) == RCon) {
		if (r.val >= (uint)fn->ncon)
			return 0;
		c = &fn->con[r.val];
		if (c->type == CAddr && c->sym.type == SGlo) {
			*sid = c->sym.id;
			*off = c->bits.i;
			return 1;
		}
		return 0;
	}
	if (rtype(r) != RTmp || r.val < Tmp0 || r.val >= (uint)fn->ntmp)
		return 0;
	t = &fn->tmp[r.val];
	if (t->ndef != 1 || !t->def)
		return 0;
	i = t->def;
	if (i->cls != Kl)
		return 0;
	if (i->op == Ocopy)
		return foldaddr(fn, i->arg[0], sid, off, depth + 1);
	if (i->op == Oadd) {
		for (m = 0; m < 2; m++) {
			if (!foldbits(fn, i->arg[m], &cv, 0))
				continue;
			if (!foldaddr(fn, i->arg[1-m], sid, off, depth + 1))
				continue;
			if ((cv > 0 && *off > INT64_MAX - cv)
			|| (cv < 0 && *off < INT64_MIN - cv))
				return 0;
			*off += cv;
			return 1;
		}
		return 0;
	}
	if (i->op == Osub && foldbits(fn, i->arg[1], &cv, 0)) {
		if (!foldaddr(fn, i->arg[0], sid, off, depth + 1))
			return 0;
		if (cv == INT64_MIN)
			return 0;
		if ((cv > 0 && *off < INT64_MIN + cv)
		|| (cv < 0 && *off > INT64_MAX + cv))
			return 0;
		*off -= cv;
		return 1;
	}
	return 0;
}

static int
foldconstload(Fn *fn, Ins *i)
{
	uint32_t sid;
	int64_t off, val;
	const unsigned char *data;
	size_t len;
	int w, sign, k;
	uint64_t raw;
	Dbuf *db;

	if (!isload(i->op) || i->vol)
		return 0;
	if (i->cls != Kw && i->cls != Kl)
		return 0;
	switch (i->op) {
	case Oloadsb: w = 1; sign = 1; break;
	case Oloadub: w = 1; sign = 0; break;
	case Oloadsh: w = 2; sign = 1; break;
	case Oloaduh: w = 2; sign = 0; break;
	case Oloadsw: w = 4; sign = 1; break;
	case Oloaduw: w = 4; sign = 0; break;
	case Oload:   w = i->cls == Kw ? 4 : 8; sign = 0; break;
	default: return 0;
	}
	if (!foldaddr(fn, i->arg[0], &sid, &off, 0))
		return 0;
	constmap_init();
	db = dmap_find(&constmap, str(sid));
	if (!db || !constdata_bytes(db, &data, &len))
		return 0;
	if (off < 0 || (uint64_t)off > len || (uint64_t)w > len - (uint64_t)off)
		return 0;
	raw = 0;
	for (k = 0; k < w; k++)
		raw |= (uint64_t)data[off + k] << (8 * k);
	if (sign) {
		switch (w) {
		case 1: val = (int8_t)raw; break;
		case 2: val = (int16_t)raw; break;
		case 4: val = (int32_t)raw; break;
		default: val = (int64_t)raw; break;
		}
	} else {
		if (w < 8)
			raw &= ((uint64_t)1 << (8 * w)) - 1;
		val = (int64_t)raw;
	}
	chuse(i->arg[0], -1, fn);
	i->op = Ocopy;
	i->arg[0] = getcon(val, fn);
	i->arg[1] = R;
	return 1;
}

static void
foldconst(Fn *fn)
{
	Blk *b;
	Ins *i;

	for (b = fn->start; b; b = b->link)
		for (i = b->ins; i < &b->ins[b->nins]; i++)
			foldconstload(fn, i);
}

static uint curdbgfileno;

static void
collect(Fn *fn)
{
	if (nfns >= capfns) {
		capfns = capfns ? capfns * 2 : 64;
		fns = realloc(fns, capfns * sizeof(fns[0]));
		if (!fns)
			die("out of memory");
	}
	fn->dbgfileno = curdbgfileno;
	fns[nfns++] = fn;
}

static void
func(Fn *fn)
{
	uint n;

	emitdbgset(fn->dbgfileno);
	if (dbg)
		fprintf(stderr, "**** Function %s ****", fn->name);
	if (debug['P']) {
		fprintf(stderr, "\n> After parsing:\n");
		printfn(fn, stderr);
	}
	fn->rglob = T.rglob;
	fn->nrglob = T.nrglob;
	fn->use_fp = 0;
	T.abi0(fn);
	qbe_rotate(fn);
	fillcfg(fn);
	filluse(fn);
	foldconst(fn);
	promote(fn);
	filluse(fn);
	ssa(fn);
	filluse(fn);
	ssacheck(fn);
	fillalias(fn);
	loadopt(fn);
	filluse(fn);
	fillalias(fn);
	coalesce(fn);
	filluse(fn);
	filldom(fn);
	ssacheck(fn);
	gvn(fn);
	fillcfg(fn);
	simplcfg(fn);
	filluse(fn);
	filldom(fn);
	qbe_splitaddr(fn);
	filluse(fn);
	qbe_peephole(fn);
	filluse(fn);
	gcm(fn);
	qbe_sched(fn);
	filluse(fn);
	ssacheck(fn);
	if (T.cansel) {
		ifconvert(fn);
		fillcfg(fn);
		filluse(fn);
		filldom(fn);
		ssacheck(fn);
	}
	T.abi1(fn);
	simpl(fn);
	fillcfg(fn);
	filluse(fn);
	T.isel(fn);
	fillcfg(fn);
	filllive(fn);
	fillloop(fn);
	fillcost(fn);
	spill(fn);
	rega(fn);
	fillcfg(fn);
	simpljmp(fn);
	fillcfg(fn);
	assert(fn->rpo[0] == fn->start);
	for (n=0;; n++)
		if (n == fn->nblk-1) {
			fn->rpo[n]->link = 0;
			break;
		} else
			fn->rpo[n]->link = fn->rpo[n+1];
	if (!dbg) {
		amd64_swtab(fn);
		amd64_jccfuse(fn);
		rawasm_scanfn(fn);
		T.emitfn(fn, outf);
		fprintf(outf, "/* end function %s */\n\n", fn->name);
	} else
		fprintf(stderr, "\n");
}

static void
dbgfile(char *fn)
{
	curdbgfileno = emitdbgfile(fn, outf);
}

int
main(int ac, char *av[])
{
	Target **t;
	FILE *inf, *hf;
	char *f, *sep;
	int c;

	T = Deftgt;
	outf = stdout;
	if (getenv("QBE_CMODEL_KERNEL") && atoi(getenv("QBE_CMODEL_KERNEL")))
		qbe_kernel_cmodel = 1;
	if (getenv("QBE_CODE16") && atoi(getenv("QBE_CODE16")))
		qbe_code16 = 1;
	if (getenv("QBE_REGPARM3") && atoi(getenv("QBE_REGPARM3")))
		i386_regparm3 = 1;
	if (getenv("QBE_NO_ENDBR") && atoi(getenv("QBE_NO_ENDBR")))
		qbe_no_endbr = 1;
	/* Cproc-Linux identity probe for the backend binary. */
	{
		int i;

		for (i = 1; i < ac; i++) {
			if (strcmp(av[i], "--version") == 0) {
				puts("qbe (Cproc-Linux) 0.3.6");
				return 0;
			}
		}
	}
	/* Cproc-Linux patch: -no-sse/--no-sse pre-scan (getopt below has
	 * no long options and the guest libc lacks getopt_long).
	 * Exact-match tokens are removed before getopt so the
	 * flag works in any position relative to -t. */
	{
		int i;

		for (i = 1; i < ac; i++) {
			if (strcmp(av[i], "-no-sse") == 0
			|| strcmp(av[i], "--no-sse") == 0) {
				amd64_nosse = 1;
				memmove(&av[i], &av[i+1],
					(ac - i - 1) * sizeof av[0]);
				ac--;
				i--;
			}
		}
	}
	while ((c = getopt(ac, av, "hd:o:t:")) != -1)
		switch (c) {
		case 'd':
			for (; *optarg; optarg++)
				if (isalpha(*optarg)) {
					debug[toupper(*optarg)] = 1;
					dbg = 1;
				}
			break;
		case 'o':
			if (strcmp(optarg, "-") != 0) {
				outf = fopen(optarg, "w");
				if (!outf) {
					fprintf(stderr, "cannot open '%s'\n", optarg);
					exit(1);
				}
			}
			break;
		case 't':
			if (strcmp(optarg, "?") == 0) {
				puts(T.name);
				exit(0);
			}
			for (t=tlist;; t++) {
				if (!*t) {
					fprintf(stderr, "unknown target '%s'\n", optarg);
					exit(1);
				}
				if (strcmp(optarg, (*t)->name) == 0) {
					T = **t;
					break;
				}
			}
			break;
		case 'h':
		default:
			hf = c != 'h' ? stderr : stdout;
			fprintf(hf, "%s [OPTIONS] {file.ssa, -}\n", av[0]);
			fprintf(hf, "\t%-11s prints this help\n", "-h");
			fprintf(hf, "\t%-11s output to file\n", "-o file");
			fprintf(hf, "\t%-11s generate for a target among:\n", "-t <target>");
			fprintf(hf, "\t%-11s ", "");
			for (t=tlist, sep=""; *t; t++, sep=", ") {
				fprintf(hf, "%s%s", sep, (*t)->name);
				if (*t == &Deftgt)
					fputs(" (default)", hf);
			}
			fprintf(hf, "\n");
			fprintf(hf, "\t%-11s dump debug information\n", "-d <flags>");
			fprintf(hf, "\t%-11s reject floating-point IL; emit no SSE (amd64 only)\n", "-no-sse");
			exit(c != 'h');
		}

	/* Cproc-Linux patch: validate/reserve after target selection
	 * so -no-sse dies loudly on non-amd64/-t win targets
	 * regardless of flag position. */
	if (amd64_nosse)
		amd64_nosse_init(&T);
	if (qbe_code16)
		fputs("\t.code16gcc\n", outf);

	keep_all_data = (ac - optind) > 1;
	do {
		int i;

		f = av[optind];
		if (!f || strcmp(f, "-") == 0) {
			inf = stdin;
			f = "-";
		} else {
			inf = fopen(f, "r");
			if (!inf) {
				fprintf(stderr, "cannot open '%s'\n", f);
				exit(1);
			}
		}
		nfns = 0;
		dbufs = 0;
		dbuftail = &dbufs;
		curdbuf = 0;
		curdbgfileno = 0;
		qbe_inline_reset();
		parse(inf, f, dbgfile, data, collect);
		fclose(inf);
		nfns = qbe_inline(fns, nfns);
		emitkeptdata(fns, nfns);
		pooldetach();
		for (i = 0; i < nfns; i++) {
			func(fns[i]);
			freeall();
		}
		constmap_free();
		free_types();
		poolrelease();
		{
			Dbuf *db, *next;
			for (db = dbufs; db; db = next) {
				next = db->next;
				free(db->ev);
				free(db->cbytes);
				free(db);
			}
			dbufs = 0;
			dbuftail = &dbufs;
			curdbuf = 0;
		}
	} while (++optind < ac);

	if (!dbg)
		T.emitfin(outf);

	exit(0);
}
