#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "cc.h"

struct scope filescope;

void
scopeinit(void)
{
	static struct decl builtins[] = {
		{.name = "__builtin_alloca",      .kind = DECLBUILTIN, .u.builtin = BUILTINALLOCA},
		{.name = "__builtin_add_overflow", .kind = DECLBUILTIN, .u.builtin = BUILTINADDOVERFLOW},
		{.name = "__builtin_sub_overflow", .kind = DECLBUILTIN, .u.builtin = BUILTINSUBOF},
		{.name = "__builtin_mul_overflow", .kind = DECLBUILTIN, .u.builtin = BUILTINMULOF},
		{.name = "__builtin_choose_expr",  .kind = DECLBUILTIN, .u.builtin = BUILTINCHOOSEEXPR},
		{.name = "__builtin_clz",         .kind = DECLBUILTIN, .u.builtin = BUILTINCLZ},
		{.name = "__builtin_clzl",        .kind = DECLBUILTIN, .u.builtin = BUILTINCLZL},
		{.name = "__builtin_clzll",       .kind = DECLBUILTIN, .u.builtin = BUILTINCLZLL},
		{.name = "__builtin_ctz",         .kind = DECLBUILTIN, .u.builtin = BUILTINCTZ},
		{.name = "__builtin_ctzl",        .kind = DECLBUILTIN, .u.builtin = BUILTINCTZL},
		{.name = "__builtin_ctzll",       .kind = DECLBUILTIN, .u.builtin = BUILTINCTZLL},
		{.name = "__builtin_ffs",         .kind = DECLBUILTIN, .u.builtin = BUILTINFFS},
		{.name = "__builtin_ffsl",        .kind = DECLBUILTIN, .u.builtin = BUILTINFFSL},
		{.name = "__builtin_ffsll",       .kind = DECLBUILTIN, .u.builtin = BUILTINFFSLL},
		{.name = "__builtin_popcount",    .kind = DECLBUILTIN, .u.builtin = BUILTINPOPCOUNT},
		{.name = "__builtin_popcountl",   .kind = DECLBUILTIN, .u.builtin = BUILTINPOPCOUNTL},
		{.name = "__builtin_popcountll",  .kind = DECLBUILTIN, .u.builtin = BUILTINPOPCOUNTLL},
		{.name = "__builtin_bswap16",     .kind = DECLBUILTIN, .u.builtin = BUILTINBSWAP16},
		{.name = "__builtin_bswap32",     .kind = DECLBUILTIN, .u.builtin = BUILTINBSWAP32},
		{.name = "__builtin_bswap64",     .kind = DECLBUILTIN, .u.builtin = BUILTINBSWAP64},
		{.name = "__builtin_object_size", .kind = DECLBUILTIN, .u.builtin = BUILTINOBJECTSIZE},
		{.name = "__builtin_dynamic_object_size", .kind = DECLBUILTIN, .u.builtin = BUILTINOBJECTSIZE},
		{.name = "__builtin_prefetch",    .kind = DECLBUILTIN, .u.builtin = BUILTINPREFETCH},
		{.name = "__builtin_trap",        .kind = DECLBUILTIN, .u.builtin = BUILTINTRAP},
		{.name = "__builtin_return_address", .kind = DECLBUILTIN, .u.builtin = BUILTINRETADDR},
		{.name = "__builtin_memcmp",      .kind = DECLBUILTIN, .u.builtin = BUILTINMEMCMP},
		{.name = "__builtin_memcpy",      .kind = DECLBUILTIN, .u.builtin = BUILTINMEMCPY},
		{.name = "__builtin_memset",      .kind = DECLBUILTIN, .u.builtin = BUILTINMEMSET},
		{.name = "__builtin_memmove",     .kind = DECLBUILTIN, .u.builtin = BUILTINMEMMOVE},
		{.name = "__builtin_memchr",      .kind = DECLBUILTIN, .u.builtin = BUILTINMEMCHR},
		{.name = "__builtin_strcpy",      .kind = DECLBUILTIN, .u.builtin = BUILTINSTRCPY},
		{.name = "__builtin_strncpy",     .kind = DECLBUILTIN, .u.builtin = BUILTINSTRNCPY},
		{.name = "__builtin_strcat",      .kind = DECLBUILTIN, .u.builtin = BUILTINSTRCAT},
		{.name = "__builtin_strncat",     .kind = DECLBUILTIN, .u.builtin = BUILTINSTRNCAT},
		{.name = "__builtin_strcmp",      .kind = DECLBUILTIN, .u.builtin = BUILTINSTRCMP},
		{.name = "__builtin_strlen",      .kind = DECLBUILTIN, .u.builtin = BUILTINSTRLEN},
		{.name = "__builtin_alloca_uninitialized", .kind = DECLBUILTIN, .u.builtin = BUILTINALLOCAUNINIT},
		{.name = "__builtin_extract_return_addr", .kind = DECLBUILTIN, .u.builtin = BUILTINEXTRACTRETADDR},
		{.name = "__builtin_constant_p",  .kind = DECLBUILTIN, .u.builtin = BUILTINCONSTANTP},
		{.name = "__builtin_expect",      .kind = DECLBUILTIN, .u.builtin = BUILTINEXPECT},
		{.name = "__builtin_frame_address", .kind = DECLBUILTIN, .u.builtin = BUILTINFRAMEADDR},
		{.name = "__builtin_inff",        .kind = DECLBUILTIN, .u.builtin = BUILTININFF},
		{.name = "__builtin_nanf",        .kind = DECLBUILTIN, .u.builtin = BUILTINNANF},
		{.name = "__builtin_offsetof",    .kind = DECLBUILTIN, .u.builtin = BUILTINOFFSETOF},
		{.name = "__builtin_types_compatible_p", .kind = DECLBUILTIN, .u.builtin = BUILTINTYPESCOMPATIBLEP},
		{.name = "__builtin_unreachable", .kind = DECLBUILTIN, .u.builtin = BUILTINUNREACHABLE},
		{.name = "__builtin_va_arg",      .kind = DECLBUILTIN, .u.builtin = BUILTINVAARG},
		{.name = "__builtin_va_copy",     .kind = DECLBUILTIN, .u.builtin = BUILTINVACOPY},
		{.name = "__builtin_va_end",      .kind = DECLBUILTIN, .u.builtin = BUILTINVAEND},
		{.name = "__builtin_va_start",    .kind = DECLBUILTIN, .u.builtin = BUILTINVASTART},
		{.name = "__builtin_c23_va_start", .kind = DECLBUILTIN, .u.builtin = BUILTINVASTART},
	};
	static struct decl valist;
	struct decl *d;

	for (d = builtins; d < builtins + countof(builtins); ++d)
		scopeputdecl(&filescope, d);
	valist.name = "__builtin_va_list";
	valist.kind = DECLTYPE;
	valist.type = targ->typevalist;
	scopeputdecl(&filescope, &valist);
}

struct scope *
mkscope(struct scope *parent)
{
	struct scope *s;

	s = xalloc(sizeof(*s));
	s->decls.len = 0;
	s->tags.len = 0;
	s->labels.len = 0;
	s->breaklabel = parent->breaklabel;
	s->continuelabel = parent->continuelabel;
	s->breakscope = parent->breakscope;
	s->continuescope = parent->continuescope;
	s->cleanups = NULL;
	s->switchcases = parent->switchcases;
	s->parent = parent;

	return s;
}

struct scope *
delscope(struct scope *s)
{
	struct scope *parent = s->parent;

	if (s->decls.len)
		mapfree(&s->decls, NULL);
	if (s->tags.len)
		mapfree(&s->tags, NULL);
	if (s->labels.len)
		mapfree(&s->labels, NULL);
	/* Keep the scope node allocated: goto targets record their defining
	 * scope for cleanup analysis (resolved at function end). */
	(void)s;

	return parent;
}

struct decl *
scopegetdecl(struct scope *s, const char *name, bool recurse)
{
	struct decl *d;
	struct mapkey k;

	mapkey(&k, name, strlen(name));
	do {
		d = s->decls.len ? mapget(&s->decls, &k, NULL) : NULL;
		s = s->parent;
	} while (!d && s && recurse);

	return d;
}

struct type *
scopegettag(struct scope *s, const char *name, bool recurse)
{
	struct type *t;
	struct mapkey k;

	mapkey(&k, name, strlen(name));
	do {
		t = s->tags.len ? mapget(&s->tags, &k, NULL) : NULL;
		s = s->parent;
	} while (!t && s && recurse);

	return t;
}

void
scopeputdecl(struct scope *s, struct decl *d)
{
	struct mapkey k;
	size_t i;

	if (!s->decls.len)
		mapinit(&s->decls, 16);
	mapkey(&k, d->name, strlen(d->name));
	mapput(&s->decls, &k, &i);
	s->decls.vals[i].p = d;
}

void
scopeputtag(struct scope *s, const char *name, struct type *t)
{
	struct mapkey k;
	size_t i;

	if (!s->tags.len)
		mapinit(&s->tags, 16);
	mapkey(&k, name, strlen(name));
	mapput(&s->tags, &k, &i);
	s->tags.vals[i].p = t;
}
