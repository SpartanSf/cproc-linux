#ifndef _ZEHNIX_CPP_H
#define _ZEHNIX_CPP_H

#include <stdint.h>
#include <stdio.h>

extern int opt_64;
extern int opt_signed_char;

/* Include search classes, parallel to cpp_opts.inc_dirs.  They are
 * applied in GCC order (see cpp.c), not command-line order. */
enum {
    CPP_INC_QUOTE = 0,  /* -iquote: "..." only */
    CPP_INC_I,          /* -I */
    CPP_INC_ISYSTEM,    /* -isystem */
    CPP_INC_BUILTIN,    /* default system dirs; dropped by -nostdinc */
    CPP_INC_IDIRAFTER   /* -idirafter: after the system directories */
};

struct cpp_opts {
    const char **inc_dirs;
    int         ninc_dirs;
    /* Parallel to inc_dirs: nonzero when the search directory is a
     * system include directory (excluded from -MM/-MMD dependency
     * output).  May be NULL when no directories are present. */
    const int  *inc_system;
    /* Parallel to inc_dirs: one of CPP_INC_*.  NULL means every entry
     * is an -I (or -isystem when inc_system[i] is set). */
    const int  *inc_kind;
    const char **defs;
    int         ndefs;
    const char **undefs;
    int         nundefs;
    /* Command-line -D/-U in the order they were given: each entry is
     * "dNAME[=value]" or "uNAME" ('d'/'u' in the first byte).  When
     * present it is applied instead of defs/undefs, which cannot
     * express interleaving. */
    const char **def_order;
    int         ndef_order;
    /* cproc-linux additions */
    const char **preincludes;
    int         npreincludes;
    int         nostdinc;
    /* Dependency generation (-M/-MM/-MD/-MMD and friends). */
    int         dep_enabled;
    int         dep_include_system;  /* -M/-MD: list system headers too */
    int         dep_only;            /* -M/-MM: do not emit preprocessed text */
    int         dep_phony;           /* -MP: emit phony header targets */
    int         dep_missing;         /* -MG: tolerate missing headers */
    int         dump_macros;         /* -dM: return macro dump text */
    const char *dep_file;            /* -MF; NULL means stdout for -M/-MM */
    const char **dep_targets;        /* -MT/-MQ target names */
    const int  *dep_target_quote;    /* parallel: 1 for -MQ make escaping */
    int         ndep_targets;
};

char *cpp_preprocess(const char *path, const struct cpp_opts *opts);

#endif /* _ZEHNIX_CPP_H */
