#include <stdio.h>

struct func;
struct block;
struct value;

enum tokenkind {
#define TOKEN(t, s) t,
#include "tokens.h"
#undef TOKEN

	TPPIDENT = TALIGNAS,
	TIDENT = TDEFINE
};

struct location {
	const char *file;
	size_t line, col;
};

struct token {
	enum tokenkind kind;
	/* whether or not the token is ineligible for expansion */
	bool hide;
	/* whether or not the token was preceeded by a space */
	bool space;
	/* cproc-linux: capture generation that already recorded this token */
	unsigned recgen;
	struct location loc;
	char *lit;
};

enum typequal {
	QUALNONE,

	QUALCONST    = 1<<1,
	QUALRESTRICT = 1<<2,
	QUALVOLATILE = 1<<3,
	QUALATOMIC   = 1<<4
};

enum typekind {
	TYPENONE,

	TYPEVOID,
	TYPEBOOL,
	TYPECHAR,
	TYPESHORT,
	TYPEINT,
	TYPEENUM,
	TYPELONG,
	TYPELLONG,
	TYPEINT128,
	TYPEFLOAT,
	TYPEDOUBLE,
	TYPELDOUBLE,
	TYPEPOINTER,
	TYPEARRAY,
	TYPEFUNC,
	TYPESTRUCT,
	TYPEUNION,
	TYPENULLPTR,
	TYPEBITINT,
};

enum typeprop {
	PROPNONE,

	PROPCHAR    = 1<<0,
	PROPINT     = 1<<1,
	PROPREAL    = 1<<2,
	PROPARITH   = 1<<3,
	PROPSCALAR  = 1<<4,
	PROPFLOAT   = 1<<5,
	PROPVM      = 1<<6, /* variably-modified type */
	PROPFLEX    = 1<<7, /* struct with flexible array member */
	PROPTRANSPARENT = 1<<8, /* transparent union */
	/*
	 * 128-bit integer (__int128).  Deliberately not PROPINT: the
	 * existing PROPINT paths (integer promotions, asm operand
	 * validation, switch cases, ...) all assume size <= 8, and a
	 * 128-bit value is represented as a 16-byte aggregate by the
	 * backend, not as a single QBE temporary.
	 */
	PROPINT128  = 1<<9,
};

struct bitfield {
	short before;  /* number of bits in the storage unit before the bit-field */
	short after;   /* number of bits in the storage unit after the bit-field */
};

struct member {
	char *name;
	struct type *type;
	enum typequal qual;
	unsigned long long offset;
	struct bitfield bits;
	int reqalign;              /* explicit align attribute, 0 if none */
	unsigned long long width;  /* bit-field width if isbitfield */
	bool isbitfield;
	struct member *next;
};

struct type {
	enum typekind kind;
	enum typeprop prop;
	int align;
	unsigned long long size;
	struct value *value;  /* used by the backend */
	struct type *base;
	/* For typedef alignment wrappers: type this copy aliases, so
	 * compatibility checks still consider it the same type. */
	struct type *origin;
	unsigned long long emin, emax; /* enum value range (packed enums) */
	struct list link;  /* used only during construction of type */
	/* qualifiers of the base type */
	enum typequal qual;
	bool incomplete;
	union {
		struct {
			bool issigned, iscomplex;
			int width;
		} arith;
		struct {
			struct expr *length;
			enum typequal ptrqual;
			struct value *size;
		} array;
		struct {
			bool isvararg;
			bool noproto;
			struct decl *params;
			size_t nparam;
		} func;
		struct {
			char *tag;
			struct member *members;
		} structunion;
	} u;
};

enum declkind {
	DECLTYPE,
	DECLOBJECT,
	DECLFUNC,
	DECLCONST,
	DECLBUILTIN,
};

enum linkage {
	LINKNONE,
	LINKINTERN,
	LINKEXTERN,
};

enum storageduration {
	SDSTATIC,
	SDTHREAD,
	SDAUTO,
};

enum builtinkind {
	BUILTINALLOCA,
	BUILTINCONSTANTP,
	BUILTINEXPECT,
	BUILTINFRAMEADDR,
	BUILTININFF,
	BUILTINNANF,
	BUILTINOFFSETOF,
	BUILTINTYPESCOMPATIBLEP,
	BUILTINUNREACHABLE,
	BUILTINVAARG,
	BUILTINVACOPY,
	BUILTINVAEND,
	BUILTINVALIST,
	BUILTINVASTART,
	BUILTINADDOVERFLOW,
	BUILTINSUBOF,
	BUILTINMULOF,
	BUILTINCHOOSEEXPR,
	BUILTINCLZ, BUILTINCLZL, BUILTINCLZLL,
	BUILTINCTZ, BUILTINCTZL, BUILTINCTZLL,
	BUILTINFFS, BUILTINFFSL, BUILTINFFSLL,
	BUILTINPOPCOUNT, BUILTINPOPCOUNTL, BUILTINPOPCOUNTLL,
	BUILTINBSWAP16, BUILTINBSWAP32, BUILTINBSWAP64,
	BUILTINOBJECTSIZE,
	BUILTINPREFETCH,
	BUILTINTRAP,
	BUILTINRETADDR,
	BUILTINMEMCMP,
	BUILTINMEMCPY,
	BUILTINMEMSET,
	BUILTINMEMMOVE,
	BUILTINMEMCHR,
	BUILTINSTRCPY,
	BUILTINSTRNCPY,
	BUILTINSTRCAT,
	BUILTINSTRNCAT,
	BUILTINSTRCMP,
	BUILTINSTRLEN,
	BUILTINALLOCAUNINIT,
	BUILTINEXTRACTRETADDR,
};

struct decl {
	char *name;
	enum declkind kind;
	enum linkage linkage;
	struct type *type;
	enum typequal qual;
	struct value *value;
	char *asmname;
	char *regname; /* GNU register variable binding (asm("reg")) */
	struct decl *cleanupfn; /* GNU cleanup attribute function */
	/* cproc-linux: GNU attribute state for so far supported semantics */
	char *section;
	char *aliasname;
	bool weak;
	bool hidden; /* visibility(hidden/internal): direct symbol refs, no GOT */
	bool used;   /* GNU used attribute: keep definition even if unreferenced */
	bool defined;
	bool tentative;
	struct decl *next;

	union {
		struct {
			/* alignment of object storage (may be stricter than type requires) */
			int align;
			enum storageduration storage;
			/*
			 * cproc-linux: automatic scalar objects whose initializer
			 * is an integer/pointer constant.  Used to satisfy asm "i"
			 * immediate operands that GCC folds after inlining (the
			 * kernel relies on this for WARN flag words).  A read is
			 * only folded while the object has never been assigned or
			 * has had its address taken; asmimmcheck() verifies that
			 * at the end of the function.
			 */
			bool constinit_valid;
			bool modified;
			bool addrtaken;
			/* an asm output operand wrote this object (see markasmdest) */
			bool asmoutmodified;
			/* materialised inline-call argument with an incoming
			 * constant; late assignments are still flow-checked by
			 * asmimm_resolve, but must not be rejected after the
			 * fact by asmimmcheck */
			bool inlconst;
			unsigned long long constinit;
			/* stable symbol address initializer (inline parameter binding) */
			char *constsym;
			long long constoff;
			/* substituted compile-time constant expression for an
			 * inlined parameter read */
			struct expr *inlsubst;
		} obj;
		struct {
			/* the function might have an "inline definition" (C11 6.7.4p7) */
			bool inlinedefn;
			bool inlineonly; /* cproc-linux: inline-only definition (capture/filter unused) */
			bool inlinefn;   /* declared with inline keyword */
			bool alwaysinline; /* __attribute__((always_inline)) */
			bool noinlineattr; /* __attribute__((noinline)) */
			bool gnuinline; /* saw __attribute__((gnu_inline)) */
			bool constret_valid; /* inline body is a pure constant/void return */
			bool constret_void;
			unsigned long long constret_val;
			bool isnoreturn;
			/* cproc-linux: captured body tokens and parameter
			 * constant requirements for frontend inlining */
			struct token *bodytoks;
			size_t nbodytoks;
			bool needsinline;
			unsigned long long needmask;
			unsigned long long parammod;
			unsigned long long paramasmout;
			/* where the body first needed a constant argument; used
			 * for the deferred diagnostic if the function is ever
			 * referenced out of line */
			bool inldiagset;
			struct location inldiag;
			/* forward-declared inline call: parse the body again once
			 * the whole translation unit has been seen */
			bool deferbody;
			struct token *replaytoks;
			size_t nreplaytoks;
			struct type *bodytype;
		} func;
		unsigned long long enumconst;
		enum builtinkind builtin;
	} u;
};

struct cleanup {
	struct decl *decl;
	struct cleanup *next;
};
struct scope {
	struct map tags;
	struct map decls;
	struct map labels; /* cproc-linux: GNU __label__ block-scoped labels */
	struct block *breaklabel;
	struct block *continuelabel;
	struct scope *breakscope;
	struct scope *continuescope;
	struct cleanup *cleanups;
	struct switchcases *switchcases;
	struct scope *parent;
};

enum exprkind {
	/* primary expression */
	EXPRIDENT,
	EXPRCONST,
	EXPRSTRING,

	/* postfix expression */
	EXPRCALL,
	/* member E.M gets transformed to *(typeof(E.M) *)((char *)E + offsetof(typeof(E), M)) */
	EXPRBITFIELD,
	EXPRINCDEC,
	EXPRCOMPOUND,
	/* subscript E1[E2] gets transformed to *((E1)+(E2)) */

	EXPRUNARY,
	EXPRCAST,
	EXPRBINARY,
	EXPRCOND,
	EXPRASSIGN,
	EXPRCOMMA,

	EXPRBUILTIN,
	EXPRTEMP,
	EXPRSIZEOF,
};

struct stringlit {
	size_t size;
	void *data;
};

struct expr {
	enum exprkind kind;
	/* whether this expression is an lvalue */
	bool lvalue;
	/* whether this expression is a pointer decayed from an array or function designator */
	bool decayed;
	/* the unqualified type of the expression */
	struct type *type;
	/* the type qualifiers of the object this expression refers to (ignored for non-lvalues) */
	enum typequal qual;
	enum tokenkind op;
	struct expr *base;
	struct expr *next;
	struct expr *toeval;
	struct func *subfn; /* deferred statement-expression code (EXPRTEMP) */
	union {
		struct {
			struct decl *decl;
		} ident;
		union {
			unsigned long long u;
			long long i;
			double f;
		} constant;
		struct stringlit string;
		struct {
			struct expr *args;
			size_t nargs;
		} call;
		struct {
			struct bitfield bits;
		} bitfield;
		struct {
			struct decl *decl;
			struct init *init;
		} compound;
		struct {
			bool post;
		} incdec;
		struct {
			struct expr *l, *r;
		} binary;
		struct {
			struct expr *t, *f;
		} cond;
		struct {
			struct expr *l, *r;
		} assign;
		struct {
			enum builtinkind kind;
			struct expr *arg[3];
		} builtin;
		struct {
			struct type *type;
		} szof;
		struct value *temp;
	} u;
	/* upper 64 bits of a PROPINT128 integer constant */
	unsigned long long consthi;
	/* cproc-linux: constant produced by substituting an inlined
	 * parameter, so __builtin_constant_p keeps its original value */
	bool inlparam;
};

struct init {
	unsigned long long start, end;
	struct expr *expr;
	struct bitfield bits;
	struct init *next;
};

/* token */

extern struct token tok;

void tokeninit(void);
int tokenget(const void *, size_t);
void tokenprint(const struct token *, FILE *);
char *tokenstr(enum tokenkind);
char *tokencheck(const struct token *, enum tokenkind, const char *);
void diagloc(const struct location *);
noreturn void error(const struct location *, const char *, ...);

/* scan */

void scanfrom(const char *, FILE *);
void scanopen(void);
void scansetloc(struct location loc);
void scan(struct token *);

/* preprocessor */

enum ppflags {
	/* preserve newlines in preprocessor output */
	PPNEWLINE   = 1 << 0,
};

extern enum ppflags ppflags;

void ppinit(void);

void next(void);
size_t pp_ctxmark(void);
void pp_ctxrewind(size_t);
void pp_pushtokens(struct token *, size_t);
void pp_record_begin(void);
struct token *pp_record_end(size_t *);
bool pp_record_pause(void);
void pp_record_resume(bool);
bool peek(enum tokenkind);
char *expect(enum tokenkind, const char *);
bool consume(enum tokenkind);

/* type */

struct type *mktype(enum typekind, enum typeprop);
struct type *mkpointertype(struct type *, enum typequal);
struct type *mkarraytype(struct type *, enum typequal, unsigned long long);
struct type *mkbitinttype(int width, bool sign);

bool typecompatible(struct type *, struct type *);
bool typesame(struct type *, struct type *);
struct type *typecomposite(struct type *, struct type *);
struct type *typeunqual(struct type *, enum typequal *);
struct type *typecommonreal(struct type *, unsigned, struct type *, unsigned);
struct type *typepromote(struct type *, unsigned);
struct type *typeadjust(struct type *, enum typequal *);
enum typeprop typeprop(struct type *);
struct member *typemember(struct type *, const char *, unsigned long long *);
bool typehasint(struct type *, unsigned long long, bool);

extern struct type typevoid;
extern struct type typebool;
extern struct type typechar, typeschar, typeuchar;
extern struct type typeshort, typeushort;
extern struct type typeint, typeuint;
extern struct type typelong, typeulong;
extern struct type typellong, typeullong;
extern struct type typeint128, typeuint128;
extern struct type typefloat, typedouble, typeldouble;
extern struct type typenullptr;
extern struct type *typeadjvalist;

/* targ */

struct target {
	const char *name;
	struct type *typevalist;
	struct type *typewchar;
	int signedchar;
};

extern const struct target *targ;
extern struct type *cproc_typewchar;
extern bool cproc_unsigned_char;
extern bool cproc_short_wchar;
/* cproc-linux: when true (selected by -std=c11/gnu11), C23-only keywords
 * lex as ordinary identifiers so Linux gnu11 headers (bool/true/false
 * typedefs/enums) parse. */
extern bool stdc11;

void targinit(const char *);

/* attr */

enum attrkind {
	ATTRNORETURN    = 1<<0,

	/* GNU attributes */
	ATTRALIGNED     = 1<<2,
	ATTRCONSTRUCTOR = 1<<3,
	ATTRDESTRUCTOR  = 1<<4,
	ATTRPACKED      = 1<<5,
	ATTRSECTION     = 1<<6,
	ATTRWEAK        = 1<<7,
	ATTRALIAS       = 1<<8,
	ATTRUSED        = 1<<9,
	ATTRUNUSED      = 1<<10,
	ATTRNOINLINE    = 1<<11,
	ATTRALWAYSINLINE= 1<<12,
	ATTRGNUINLINE   = 1<<15,
	ATTRHIDDEN      = 1<<16,
	ATTRCOLD        = 1<<13,
	ATTRTRANSPARENT = 1<<14,
	ATTRCLEANUP     = 1<<17,
};

struct attr {
	enum attrkind kind;
	int align;
	char *section;
	char *alias;
	char *cleanup;
};

bool attr(struct scope *, struct attr *, enum attrkind);
bool gnuattr(struct scope *, struct attr *, enum attrkind);

/* decl */

struct decl *mkdecl(char *name, enum declkind, struct type *, enum typequal, enum linkage);
bool decl(struct scope *, struct func *);
struct type *typename(struct scope *, enum typequal *, struct expr **);

struct decl *stringdecl(struct expr *);

void emittentativedefns(void);

/* scope */

void scopeinit(void);
struct scope *mkscope(struct scope *);
struct scope *delscope(struct scope *);

void scopeputdecl(struct scope *, struct decl *);
struct decl *scopegetdecl(struct scope *, const char *, bool);

void scopeputtag(struct scope *, const char *, struct type *);
struct type *scopegettag(struct scope *, const char *, bool);

extern struct scope filescope;

/* expr */

struct type *stringconcat(struct stringlit *, bool);

struct expr *mkexpr(enum exprkind, struct type *, struct expr *);
struct expr *expr(struct scope *);
struct expr *assignexpr(struct scope *);
void markobjmodified(struct expr *);
void markasmdest(struct expr *);
struct expr *copyexpr(struct expr *);
bool exprcontains_inlparam(struct expr *);
struct expr *condexpr(struct scope *);
unsigned long long intconstexpr(struct scope *, bool);
void delexpr(struct expr *);

struct expr *exprassign(struct expr *, struct type *);
struct expr *exprpromote(struct expr *);

/* eval */

struct expr *eval(struct expr *);
struct expr *evalcode(struct expr *);

/* init */

struct init *mkinit(unsigned long long, unsigned long long, struct bitfield, struct expr *);
struct init *parseinit(struct scope *, struct type *);

/* stmt */

void stmt(struct func *, struct scope *);
void declarelabel(struct func *, struct scope *, char *);
struct gotolabel *scopelabel(struct func *, struct scope *, char *);
struct inlctx {
	struct type *rettype;
	struct block *cont;
	struct value *slot;
	struct inlctx *prev;
	unsigned labelid;
};
extern struct inlctx *inlcur;
struct asmoperand {
	char *constraint;
	char *name;
	struct expr *expr;
};
struct asmlabel {
	char *name;
	struct gotolabel *go;
};
void parseasm(struct scope *, bool toplevel);
struct expr *stmtexpr(struct scope *);
extern struct func *curfunc;

/* backend */

struct gotolabel {
	struct block *label;
	bool defined;
	struct scope *scope;
};

struct switchrange {
	struct switchrange *next;
	unsigned long long lo, hi;
	struct block *body;
};
struct switchcases {
	void *root;
	struct switchrange *ranges, **rangestail;
	struct type *type;
	struct block *defaultlabel;
};

void switchcase(struct switchcases *, unsigned long long, struct block *);
void switchcaserange(struct switchcases *, unsigned long long, unsigned long long, struct block *);

struct block *mkblock(char *);
struct block *funcgetend(struct func *);
void funcsetend(struct func *, struct block *);
void funcappendchain(struct func *, struct block *, struct block *);

struct value *mkglobal(struct decl *);

struct value *mkintconst(unsigned long long);

struct func *mkfunc(struct decl *, char *, struct type *, struct scope *);
struct func *mkdummyfunc(void);
void delfunc(struct func *);
struct type *functype(struct func *);
void funclabel(struct func *, struct block *);
struct value *funcbranch(struct func *, struct expr *, struct block *, struct block *);
struct value *funcexpr(struct func *, struct expr *);
void funcjmp(struct func *, struct block *);
void funcjnz(struct func *, struct value *, struct type *, struct block *, struct block *);
void funcret(struct func *, struct value *);
void funcinlret(struct func *, struct value *);
void funchlt(struct func *);
struct gotolabel *funcgoto(struct func *, char *);
void funcswitch(struct func *, struct value *, struct switchcases *, struct block *);
void funcprealloc(struct func *, struct decl *);
void funcinit(struct func *, struct decl *, struct init *, bool);
void asmimmcheck(struct func *);
void asmimmpurge(void);
void funcnoteinline(struct func *);
void emitdeferredfuncs(void);
void funcasm(struct func *, const char *, struct asmoperand *, size_t, size_t,
             char **, size_t, struct asmlabel *, size_t, bool, bool,
             struct location);
struct func *mkstmtfunc(struct func *);
void funcemitsub(struct func *, struct func *);
void funcruncleanup(struct func *, struct scope *);
void funcgotoscope(struct func *, struct gotolabel *, struct scope *);
void funcresolvegotos(struct func *);

void qbeout_begin(void);
int qbeout_finish(void);
void emitfunc(struct func *, bool);
void emitdata(struct decl *, struct init *);
void emitalias(struct decl *);
void emitrawasmif(const char *, const void *, size_t);
void emitrawasm(const void *, size_t);
