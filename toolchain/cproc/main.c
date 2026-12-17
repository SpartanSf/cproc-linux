#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "arg.h"
#include "cc.h"

static void
usage(void)
{
	fprintf(stderr, "usage: %s [input]\n", argv0);
	exit(2);
}

int
main(int argc, char *argv[])
{
	bool pponly = false;
	char *output = NULL, *target = NULL;

	argv0 = progname(argv[0], "cproc-qbe");
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--version") == 0) {
			puts("cproc-qbe (Cproc-Linux) 0.3.6");
			return 0;
		}
	}
	ARGBEGIN {
	case 'E':
		pponly = true;
		break;
	case 't':
		target = EARGF(usage());
		break;
	case 'o':
		output = EARGF(usage());
		break;
	case 's': {
		char *v = EARGF(usage());
		if (strstr(v, "11") || strstr(v, "17") || strstr(v, "99"))
			stdc11 = true;
		break;
	}
	case 'u':
		cproc_unsigned_char = true;
		break;
	case 'w':
		cproc_short_wchar = true;
		break;
	default:
		usage();
	} ARGEND

	targinit(target);
	/* cproc-linux musl builds (musl float.h defines LDBL_* as double):
	 * the shared driver selects this via CPROC_LONG_DOUBLE_64 when
	 * CPROC_MUSL_PREFIX is set.  Default stays reject-at-codegen. */
	if (getenv("CPROC_LONG_DOUBLE_64") && *getenv("CPROC_LONG_DOUBLE_64") &&
	    strcmp(getenv("CPROC_LONG_DOUBLE_64"), "0") != 0) {
		typeldouble.size = 8;
		typeldouble.align = 8;
	}

	if (output && !freopen(output, "w", stdout))
		fatal("open %s:", output);

	if (argc) {
		while (argc--)
			scanfrom(argv[argc], NULL);
		scanopen();
	} else {
		scanfrom("<stdin>", stdin);
	}

	tokeninit();
	ppinit();
	qbeout_begin();
	if (pponly) {
		ppflags |= PPNEWLINE;
		while (tok.kind != TEOF) {
			tokenprint(&tok, stdout);
			next();
		}
	} else {
		scopeinit();
		while (tok.kind != TEOF) {
			if (!decl(&filescope, NULL)) {
				if (tok.kind == TSEMICOLON)
					error(&tok.loc, "unexpected ';' at top-level");
				error(&tok.loc, "expected declaration or function definition");
			}
		}
		emitdeferredfuncs();
		emittentativedefns();
	}

	if (qbeout_finish())
		fatal("write failed");
	return 0;
}
