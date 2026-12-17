#ifndef _ZEHNIX_CPP_H
#define _ZEHNIX_CPP_H

#include <stdint.h>
#include <stdio.h>

extern int opt_64;
extern int opt_signed_char;

struct cpp_opts {
    const char **inc_dirs;
    int         ninc_dirs;
    /* Parallel to inc_dirs: nonzero when the search directory is a
     * system include directory (excluded from -MM/-MMD dependency
     * output).  May be NULL when no directories are present. */
    const int  *inc_system;
    const char **defs;
    int         ndefs;
    const char **undefs;
    int         nundefs;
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
