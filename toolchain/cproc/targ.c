#include <stdbool.h>
#include <string.h>
#include "util.h"
#include "cc.h"

const struct target *targ;
bool stdc11;
struct type *cproc_typewchar;
bool cproc_unsigned_char;
bool cproc_short_wchar;

/* pointer size for mkpointertype (defined in type.c,
 * default 8 = LP64; set to 4 by targinit for the i386 target). */
extern int cproc_target_ptrsize;

static const struct target alltargs[] = {
	{
		.name = "x86_64-sysv",
		.typewchar = &typeint,
		.typevalist = &(struct type){
			.kind = TYPEARRAY,
			.align = 8, .size = 24,
			.base = &(struct type){
				.kind = TYPESTRUCT,
				.align = 8, .size = 24,
			},
		},
		.signedchar = 1,
	},
	{
		.name = "aarch64",
		.typevalist = &(struct type){
			.kind = TYPESTRUCT,
			.align = 8, .size = 32,
			.u.structunion.tag = "va_list",
		},
		.typewchar = &typeuint,
	},
	{
		.name = "riscv64",
		.typevalist = &(struct type){
			.kind = TYPEPOINTER, .prop = PROPSCALAR,
			.align = 8, .size = 8,
			.base = &typevoid,
		},
		.typewchar = &typeint,
	},
	{
		/* i386 SysV (ILP32).  va_list is a plain char*
		 * (QBE i386 abi: "the va_list object is just a pointer");
		 * wchar_t is int; char is signed.  Pointer/long sizes are
		 * NOT in this table (see targinit below): the sized builtin
		 * types are globals in type.c, mutated there at startup. */
		.name = "i386",
		.typevalist = &(struct type){
			.kind = TYPEPOINTER, .prop = PROPSCALAR,
			.align = 4, .size = 4,
			.base = &typechar,
		},
		.typewchar = &typeint,
		.signedchar = 1,
	},
};

void
targinit(const char *name)
{
	size_t i;
	enum typequal qual;

	if (!name) {
		/* TODO: provide a way to set this default */
		targ = &alltargs[0];
	}
	for (i = 0; i < countof(alltargs) && !targ; ++i) {
		if (strcmp(alltargs[i].name, name) == 0)
			targ = &alltargs[i];
	}
	if (!targ)
		fatal("unknown target '%s'", name);
	/* cproc's builtin types carry their size in globals (type.c
	 * hardcodes LP64).  targinit() runs before parsing, so shrink them
	 * here for i386: typelong/typeulong (also sizeof/size_t) and
	 * typenullptr directly, pointers through cproc_target_ptrsize,
	 * which mkpointertype() consults.  long double is 12 bytes/align 4
	 * on i386 SysV; it is still rejected as a scalar, but struct
	 * layouts stay correct. */
	if (strcmp(targ->name, "i386") == 0) {
		cproc_target_ptrsize = 4;
		typelong.u.arith.width = 32;
		typelong.size = 4;
		typelong.align = 4;
		typeulong.u.arith.width = 32;
		typeulong.size = 4;
		typeulong.align = 4;
		typenullptr.size = 4;
		typenullptr.align = 4;
		typeldouble.size = 12;
		typeldouble.align = 4;
		/* i386 SysV: 64-bit scalars are 8 bytes but only 4-byte
		 * aligned, so shrink long long/double alignment (not size)
		 * to match gcc -m32 struct layout (e.g. p_es at 1108,
		 * sizeof 1492).  Packed structs are unaffected. */
		typellong.align = 4;
		typeullong.align = 4;
		typedouble.align = 4;
	}
	typechar.u.arith.issigned = cproc_unsigned_char ? false : targ->signedchar;
	cproc_typewchar = cproc_short_wchar ? &typeushort : targ->typewchar;
	qual = QUALNONE;
	typeadjvalist = typeadjust(targ->typevalist, &qual);
}
