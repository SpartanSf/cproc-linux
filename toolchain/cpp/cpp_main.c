/*
 * Standalone `cpp` driver: a tiny main() around Cproc-Linux's cpp.c
 * (cpp_preprocess) so the cproc driver (usr/toolchain/cproc/),
 * whose config.h names /bin/cpp as its preprocesscmd, can
 * preprocess C to stdout (or -o file).
 *
 * cpp.c itself has no main(); it expects the globals opt_64 and
 * opt_signed_char (declared in cpp.h, defined below) and exports
 * cpp_preprocess(path, opts) which returns
 * the preprocessed text in memory.  This wrapper supplies those
 * globals and translates the cproc-driver flag dialect
 * (-undef, -std=*, -P, ...) onto cpp_opts.
 *
 * Dependency-generation options (-M/-MM/-MD/-MMD, -MF, -MT, -MQ,
 * -MP, -MG) are handled by cpp.c while the input is preprocessed.
 * -dM returns the macro table as #define lines instead of source.
 *
 * Input "-" (or no input file) is read from stdin via a temp file,
 * because cpp_preprocess takes a path.
 */
#include "cpp.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/* Multiarch system include directory discovered by build-toolchain.sh
 * (e.g. /usr/include/x86_64-linux-gnu).  Searched after user -I paths
 * and before the plain /usr/include sysroot, matching GCC. */
#ifndef CPROC_MULTIARCH_INC
#define CPROC_MULTIARCH_INC ""
#endif

#if defined(__x86_64__)
int opt_64 = 1;
#else
int opt_64 = 0;
#endif
/* cproc targets signed char; only -funsigned-char clears this. */
int opt_signed_char = 1;

static void usage(void)
{
	fprintf(stderr,
		"usage: cpp [-I dir] [-D name[=val]] [-U name] [-o out] "
		"[-M|-MM|-MD|-MMD] [-MF file] [-MT tgt] [-MQ tgt] [-MP] [-MG] "
		"[-undef] [-dM] file\n");
	exit(1);
}

static void add_opt(const char ***arr, int *n, const char *d)
{
	const char **nb = (const char **)realloc(*arr, (size_t)(*n + 1) * sizeof(char *));

	if (nb == NULL) {
		fprintf(stderr, "cpp: out of memory\n");
		exit(1);
	}
	*arr = nb;
	(*arr)[(*n)++] = d;
}

static void add_inc(struct cpp_opts *c, const char *d, int kind)
{
	int n = c->ninc_dirs;
	const char **nd = (const char **)realloc(c->inc_dirs,
	                                        (size_t)(n + 1) * sizeof(char *));
	int *ns = (int *)realloc((void *)c->inc_system,
	                         (size_t)(n + 1) * sizeof(int));
	int *nk = (int *)realloc((void *)c->inc_kind,
	                         (size_t)(n + 1) * sizeof(int));
	if (nd == NULL || ns == NULL || nk == NULL) {
		fprintf(stderr, "cpp: out of memory\n");
		exit(1);
	}
	c->inc_dirs = nd;
	c->inc_system = ns;
	c->inc_kind = nk;
	c->inc_dirs[n] = d;
	((int *)c->inc_system)[n] = (kind == CPP_INC_ISYSTEM ||
	                             kind == CPP_INC_BUILTIN ||
	                             kind == CPP_INC_IDIRAFTER);
	((int *)c->inc_kind)[n] = kind;
	c->ninc_dirs = n + 1;
}

/* Remember -D/-U in command-line order (cpp.c applies the single list
 * sequentially, so a later -U can cancel an -D and vice versa). */
static void add_defop(struct cpp_opts *c, char kind, const char *v)
{
	int n = c->ndef_order;
	const char **nb = (const char **)realloc(c->def_order,
	                                         (size_t)(n + 1) * sizeof(char *));
	char *e;
	if (nb == NULL) {
		fprintf(stderr, "cpp: out of memory\n");
		exit(1);
	}
	c->def_order = nb;
	e = (char *)malloc(strlen(v) + 2U);
	if (e == NULL) {
		fprintf(stderr, "cpp: out of memory\n");
		exit(1);
	}
	e[0] = kind;
	strcpy(e + 1, v);
	c->def_order[n] = e;
	c->ndef_order = n + 1;
}

static void add_target(struct cpp_opts *c, const char *t, int quote)
{
	int n = c->ndep_targets;
	const char **nt = (const char **)realloc(c->dep_targets,
	                                        (size_t)(n + 1) * sizeof(char *));
	int *nq = (int *)realloc((void *)c->dep_target_quote,
	                         (size_t)(n + 1) * sizeof(int));
	if (nt == NULL || nq == NULL) {
		fprintf(stderr, "cpp: out of memory\n");
		exit(1);
	}
	c->dep_targets = nt;
	c->dep_target_quote = nq;
	c->dep_targets[n] = t;
	((int *)c->dep_target_quote)[n] = quote;
	c->ndep_targets = n + 1;
}

static char *derive_dep_path(const char *base)
{
	const char *slash = strrchr(base, '/');
	const char *dot = strrchr(base, '.');
	char *s;
	if (dot != NULL && (!slash || dot > slash) && dot[1] != '\0') {
		size_t stem = (size_t)(dot - base);
		s = (char *)malloc(stem + 3U);
		if (s == NULL) {
			fprintf(stderr, "cpp: out of memory\n");
			exit(1);
		}
		memcpy(s, base, stem);
		s[stem] = '.';
		s[stem + 1] = 'd';
		s[stem + 2] = '\0';
	} else {
		size_t n = strlen(base);
		s = (char *)malloc(n + 3U);
		if (s == NULL) {
			fprintf(stderr, "cpp: out of memory\n");
			exit(1);
		}
		memcpy(s, base, n);
		s[n] = '.';
		s[n + 1] = 'd';
		s[n + 2] = '\0';
	}
	return s;
}

int main(int argc, char **argv)
{

	struct cpp_opts copts;
	const char *out_path = NULL;
	const char *in_path = NULL;
	char tmp_path[64];
	int use_tmp = 0;
	char *owned_dep_path = NULL;

	memset(&copts, 0, sizeof(copts));

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--version") == 0) {
			puts("cpp (Cproc-Linux) 0.3.6");
			return 0;
		}
	}
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (strcmp(a, "-") == 0) {
			if (in_path != NULL) usage();
			in_path = a;
		} else if (strcmp(a, "-o") == 0) {
			if (i + 1 >= argc) usage();
			out_path = argv[++i];
		} else if (strncmp(a, "-I", 2) == 0) {
			const char *d = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			add_inc(&copts, d, CPP_INC_I);
		} else if (strcmp(a, "-include") == 0 || strncmp(a, "-include", 8) == 0) {
			const char *d = a[8] ? a + 8 : (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			add_opt(&copts.preincludes, &copts.npreincludes, d);
		} else if (strcmp(a, "-isystem") == 0 || strncmp(a, "-isystem", 8) == 0 ||
		           strcmp(a, "-idirafter") == 0 || strncmp(a, "-idirafter", 10) == 0 ||
		           strcmp(a, "-iquote") == 0 || strncmp(a, "-iquote", 7) == 0) {
			size_t plen = strncmp(a, "-isystem", 8) == 0 ? 8 :
			              strncmp(a, "-idirafter", 10) == 0 ? 10 : 7;
			int kind = (plen == 7) ? CPP_INC_QUOTE :
			           (plen == 8) ? CPP_INC_ISYSTEM : CPP_INC_IDIRAFTER;
			const char *d = a[plen] ? a + plen : (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			add_inc(&copts, d, kind);
		} else if (strcmp(a, "-nostdinc") == 0) {
			copts.nostdinc = 1;
		} else if (strncmp(a, "-D", 2) == 0) {
			const char *d = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			add_defop(&copts, 'd', d);
		} else if (strncmp(a, "-U", 2) == 0) {
			const char *d = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			add_defop(&copts, 'u', d);
		} else if (strcmp(a, "-M") == 0) {
			copts.dep_enabled = 1;
			copts.dep_include_system = 1;
			copts.dep_only = 1;
		} else if (strcmp(a, "-MM") == 0) {
			copts.dep_enabled = 1;
			copts.dep_include_system = 0;
			copts.dep_only = 1;
		} else if (strcmp(a, "-MD") == 0) {
			copts.dep_enabled = 1;
			copts.dep_include_system = 1;
			copts.dep_only = 0;
		} else if (strcmp(a, "-MMD") == 0) {
			copts.dep_enabled = 1;
			copts.dep_include_system = 0;
			copts.dep_only = 0;
		} else if (strcmp(a, "-MP") == 0) {
			copts.dep_phony = 1;
		} else if (strcmp(a, "-MG") == 0) {
			copts.dep_missing = 1;
		} else if (strcmp(a, "-MF") == 0 || strncmp(a, "-MF", 3) == 0) {
			const char *d = a[2] && a[3] ? a + 3 :
			                (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			copts.dep_file = d;
		} else if (strcmp(a, "-MT") == 0 || strncmp(a, "-MT", 3) == 0) {
			const char *d = a[2] && a[3] ? a + 3 :
			                (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			add_target(&copts, d, 0);
		} else if (strcmp(a, "-MQ") == 0 || strncmp(a, "-MQ", 3) == 0) {
			const char *d = a[2] && a[3] ? a + 3 :
			                (i + 1 < argc ? argv[++i] : NULL);
			if (!d) usage();
			add_target(&copts, d, 1);
		} else if (strcmp(a, "-dM") == 0) {
			copts.dump_macros = 1;
		} else if (strcmp(a, "-m64") == 0) {
			opt_64 = 1;
		} else if (strcmp(a, "-m32") == 0) {
			opt_64 = 0;
		} else if (strcmp(a, "-funsigned-char") == 0) {
			opt_signed_char = 0;
		} else if (strcmp(a, "-fsigned-char") == 0) {
			opt_signed_char = 1;
		} else if (strcmp(a, "-fshort-wchar") == 0) {
			add_defop(&copts, 'd', "__WCHAR_TYPE__=short unsigned int");
		} else if (strcmp(a, "-x") == 0) {
			if (i + 1 >= argc) usage();
			if (strcmp(argv[i + 1], "assembler-with-cpp") == 0)
				add_defop(&copts, 'd', "__ASSEMBLER__=1");
			i++;
		} else if (a[0] == '-' && a[1] == 'x' && a[2] != '\0') {
			/* -xc / -xassembler-with-cpp: language selection is
			 * the driver's business; cpp only sees text. */
			if (strcmp(a + 2, "assembler-with-cpp") == 0)
				add_defop(&copts, 'd', "__ASSEMBLER__=1");
		} else if (strcmp(a, "-undef") == 0 || strcmp(a, "-P") == 0 ||
			   strcmp(a, "-E") == 0 || strcmp(a, "-C") == 0 ||
			   strcmp(a, "-c") == 0 || strcmp(a, "-S") == 0 ||
			   strncmp(a, "-std=", 5) == 0) {
			/* Accepted-and-ignored: cproc's driver passes
			 * these through; Cproc-Linux cpp has no equivalent
			 * switches.  (-nostdinc is handled below: it keeps
			 * the built-in system directories off the chain.) */
		} else if (a[0] == '-') {
			fprintf(stderr, "cpp: unsupported option '%s'\n", a);
			return 1;
		} else {
			if (in_path != NULL) usage();
			in_path = a;
		}
	}

	/* The target sysroot.  On the target this is /usr/include; a host
	 * run over a staged tree (tools/host_il_check.py, or any test that
	 * preprocesses with the host's cpp binary) points it elsewhere so
	 * the *host's* headers are never mixed into a target build. */
	if (!copts.nostdinc) {
		const char *sysinc = getenv("CPROC_CPP_SYSINC");
		if (sysinc == NULL || *sysinc == '\0') {
			if (CPROC_MULTIARCH_INC[0] != '\0')
				add_inc(&copts, CPROC_MULTIARCH_INC, CPP_INC_BUILTIN);
			sysinc = "/usr/include";
		}
		add_inc(&copts, sysinc, CPP_INC_BUILTIN);
	}

	/* Default dependency output file when -M/-MM/-MD/-MMD is used
	 * without -MF.  For -M/-MM, -o names the dependency file; for
	 * -MD/-MMD the dependency file is derived from -o (or the input). */
	if (copts.dep_enabled && copts.dep_file == NULL) {
		if (copts.dep_only) {
			if (out_path != NULL && strcmp(out_path, "-") != 0)
				copts.dep_file = out_path;
		} else {
			const char *base = out_path != NULL && strcmp(out_path, "-") != 0
				? out_path : (in_path != NULL && strcmp(in_path, "-") != 0
				              ? in_path : NULL);
			if (base != NULL) {
				owned_dep_path = derive_dep_path(base);
				copts.dep_file = owned_dep_path;
			}
		}
	}

	if (in_path == NULL || strcmp(in_path, "-") == 0) {
		/* Slurp stdin to a private temp file (cpp_preprocess needs a
		 * path).  Use O_EXCL|O_NOFOLLOW and mode 0600 so a predictable
		 * name cannot follow a symlink or clobber another file. */
		int fd = -1;
		char buf[4096];
		ssize_t nr;
		unsigned long pid = (unsigned long)getpid();

		for (unsigned long seq = 0; seq < 100; seq++) {
			snprintf(tmp_path, sizeof(tmp_path), "/tmp/cpp_%lu_%lu.i",
				 pid, seq);
			fd = open(tmp_path,
				  O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
				  0600);
			if (fd >= 0)
				break;
			if (errno != EEXIST) {
				fprintf(stderr, "cpp: cannot create '%s': %s\n",
					tmp_path, strerror(errno));
				return 1;
			}
		}
		if (fd < 0) {
			fprintf(stderr, "cpp: cannot create temporary input file\n");
			return 1;
		}
		for (;;) {
			nr = read(0, buf, sizeof(buf));
			if (nr == 0)
				break;
			if (nr < 0) {
				if (errno == EINTR)
					continue;
				fprintf(stderr, "cpp: read stdin failed: %s\n",
					strerror(errno));
				close(fd);
				unlink(tmp_path);
				return 1;
			}
			ssize_t off = 0;

			while (off < nr) {
				ssize_t nw = write(fd, buf + off, (size_t)(nr - off));

				if (nw <= 0) {
					if (nw < 0 && errno == EINTR)
						continue;
					fprintf(stderr, "cpp: write to '%s' failed\n", tmp_path);
					close(fd);
					unlink(tmp_path);
					return 1;
				}
				off += nw;
			}
		}
		if (close(fd) < 0) {
			fprintf(stderr, "cpp: write to '%s' failed\n", tmp_path);
			unlink(tmp_path);
			return 1;
		}
		in_path = tmp_path;
		use_tmp = 1;
	}

	char *pp = cpp_preprocess(in_path, &copts);
	if (use_tmp)
		unlink(tmp_path);
	free(owned_dep_path);
	if (pp == NULL)
		return 1;

	if (copts.dep_only && !copts.dump_macros) {
		free(pp);
		return 0;
	}

	FILE *out = stdout;

	if (out_path != NULL && strcmp(out_path, "-") != 0) {
		out = fopen(out_path, "w");
		if (out == NULL) {
			fprintf(stderr, "cpp: cannot open '%s' for writing\n", out_path);
			free(pp);
			return 1;
		}
	}
	fputs(pp, out);
	if (out != stdout) {
		if (fclose(out) != 0) {
			fprintf(stderr, "cpp: error writing '%s'\n", out_path);
			free(pp);
			return 1;
		}
	}
	free(pp);
	return 0;
}
