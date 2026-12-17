#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <limits.h>
#ifndef _USERLAND
#include <signal.h>
#include <spawn.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#include "util.h"

/* Cproc-Linux patch: Cproc-Linux libc has no PATH_MAX, <signal.h>, kill(),
 * strsignal(), mkstemp() or posix_spawn().  The driver is therefore
 * built on fork/execvp (both present), _USERLAND-guarded where the
 * host build keeps the upstream facility. */
#ifndef PATH_MAX
#define PATH_MAX 256
#endif

#ifndef _USERLAND
static const char *
cproc_strsignal(int sig)
{
	return strsignal(sig);
}
#endif

/* Portable mkstemp replacement (Cproc-Linux libc lacks mkstemp): tmpl must
 * end in "XXXXXX"; on success returns an open fd, buffer holds name. */
static int
cproc_mkstemp(char *tmpl)
{
	static unsigned seq;
	int fd;
	unsigned long pid = (unsigned long)getpid();
	char *x = strstr(tmpl, "XXXXXX");

	if (!x)
		return -1;
	for (;;) {
		char *p = x;
		unsigned v = (unsigned)(pid * 2654435761u + seq++);
		int i;

		for (i = 0; i < 6; i++, v >>= 4)
			*p++ = "0123456789abcdef"[v & 0xf];
		fd = open(tmpl, O_CREAT | O_EXCL | O_RDWR, 0600);
		if (fd >= 0 || errno != EEXIST)
			return fd;
	}
}

enum filetype {
	NONE,   /* detect based on file extension */
	ASM,    /* assembly source */
	ASMPP,  /* assembly source requiring preprocessing */
	C,      /* C source */
	CHDR,   /* C header */
	CPPOUT, /* preprocessed C source */
	OBJ,    /* object file */
	QBE,    /* QBE IL */
};

enum stage {
	PREPROCESS,
	COMPILE,
	CODEGEN,
	ASSEMBLE,
	LINK,
};

#include "config.h"

/* cproc-linux: the shared build/bin/cproc driver also serves static musl
 * builds when CPROC_MUSL_PREFIX points at the musl install prefix
 * (build/musl).  It then preprocesses with the sibling cpp using
 * -nostdinc/__cproc__, enables long double as double for cproc-qbe, and
 * links with the musl crt/libc via host GNU ld.  No private driver copy
 * is built. */
static const char *const *active_startfiles = startfiles;
static size_t active_nstartfiles = countof(startfiles);
static const char *const *active_endfiles = endfiles;
static size_t active_nendfiles = countof(endfiles);
static const char *const *active_linkcmd = linkcmd;
static size_t active_nlinkcmd = countof(linkcmd);
static const char *active_target = target;
static const char *musl_startfiles[2];
static const char *musl_endfiles[2] = {"-lc", NULL};
static const char *musl_linkcmd[6] = {
	"ld", "-static", "-z", "noexecstack", "-L", NULL,
};

static char *
pathjoin(const char *dir, const char *tail)
{
	size_t dl = strlen(dir), tl = strlen(tail);
	char *p = xmalloc(dl + tl + 1);
	memcpy(p, dir, dl);
	memcpy(p + dl, tail, tl + 1);
	return p;
}

struct stageinfo {
	const char *name;
	struct array cmd;
	size_t cmdbase;
	pid_t pid;
};

struct input {
	char *name;
	unsigned stages;
	enum filetype filetype;
	bool lib;
};

static struct {
	bool nostdlib;
	bool verbose;
} flags;
static struct stageinfo stages[] = {
	[PREPROCESS] = {.name = "preprocess"},
	[COMPILE]    = {.name = "compile"},
	[CODEGEN]    = {.name = "codegen"},
	[ASSEMBLE]   = {.name = "assemble"},
	[LINK]       = {.name = "link"},
};

static const char *const ignoreflags[] = {
	"fno-builtin",
	"pedantic",
	"pedantic-errors",
	"pipe"
};

static void
usage(const char *fmt, ...)
{
	va_list ap;

	if (fmt) {
		fprintf(stderr, "%s: ", argv0);
		va_start(ap, fmt);
		vfprintf(stderr, fmt, ap);
		va_end(ap);
		fputc('\n', stderr);
	}
	fprintf(stderr, "usage: %s [-c|-S|-E] [-D name[=value]] [-U name] [-s] [-g] [-o output] input...\n", argv0);
	exit(2);
}

static enum filetype
detectfiletype(const char *name)
{
	const char *dot;

	dot = strrchr(name, '.');
	if (dot) {
		++dot;
		if (strcmp(dot, "c") == 0)
			return C;
		if (strcmp(dot, "h") == 0)
			return CHDR;
		if (strcmp(dot, "i") == 0)
			return CPPOUT;
		if (strcmp(dot, "qbe") == 0)
			return QBE;
		if (strcmp(dot, "s") == 0)
			return ASM;
		if (strcmp(dot, "S") == 0)
			return ASMPP;
	}

	return OBJ;
}

static char *
changeext(const char *name, const char *ext)
{
	const char *slash, *dot;
	char *result;
	size_t baselen;

	slash = strrchr(name, '/');
	if (slash)
		name = slash + 1;
	dot = strrchr(name, '.');
	baselen = dot ? (size_t)(--dot - name + 1) : strlen(name);
	result = xmalloc(baselen + strlen(ext) + 2);
	memcpy(result, name, baselen);
	result[baselen] = '.';
	strcpy(result + baselen + 1, ext);

	return result;
}

/* Like changeext, but keeps the directory part: "d/out.o" -> "d/out.d". */
static char *
changeext_path(const char *name, const char *ext)
{
	const char *slash = strrchr(name, '/');
	const char *dot = strrchr(name, '.');
	size_t stem;
	char *result;

	if (dot != NULL && (slash == NULL || dot > slash) && dot[1] != '\0')
		stem = (size_t)(dot - name);
	else
		stem = strlen(name);
	result = xmalloc(stem + strlen(ext) + 2);
	memcpy(result, name, stem);
	result[stem] = '.';
	strcpy(result + stem + 1, ext);
	return result;
}

static int
spawn(pid_t *pid, struct array *args)
{
	char **arg;
	pid_t child;

	if (flags.verbose) {
		fprintf(stderr, "%s: spawning", argv0);
		for (arg = args->val; *arg; ++arg)
			fprintf(stderr, " %s", *arg);
		fputc('\n', stderr);
	}
	/* Cproc-Linux patch: fork/execvp instead of posix_spawnp (no
	 * posix_spawn in Cproc-Linux libc).  Returns errno value or 0. */
	child = fork();
	if (child < 0)
		return errno;
	if (child == 0) {
		execvp(*(char **)args->val, args->val);
		_exit(127);
	}
	*pid = child;
	return 0;
}

static int
spawnphase(struct stageinfo *phase, int *fd, char *input, char *output, bool last)
{
	int pipefd[2] = {-1, -1};
	pid_t child;

	phase->cmd.len = phase->cmdbase;
	if (last && output) {
		arrayaddptr(&phase->cmd, "-o");
		arrayaddptr(&phase->cmd, output);
	}
	arrayaddptr(&phase->cmd, input && *fd == -1 ? input : "-");
	arrayaddptr(&phase->cmd, NULL);

	if (!last && pipe(pipefd) < 0)
		return errno;

	/* Cproc-Linux patch: fork + dup2 + execvp instead of
	 * posix_spawn_file_actions (absent in Cproc-Linux libc). */
	if (flags.verbose) {
		char **arg;

		fprintf(stderr, "%s: spawning", argv0);
		for (arg = phase->cmd.val; *arg; ++arg)
			fprintf(stderr, " %s", *arg);
		fputc('\n', stderr);
	}
	child = fork();
	if (child < 0) {
		if (!last) {
			close(pipefd[0]);
			close(pipefd[1]);
		}
		return errno;
	}
	if (child == 0) {
		if (*fd != -1)
			dup2(*fd, 0);
		if (!last)
			dup2(pipefd[1], 1);
		if (!last) {
			close(pipefd[0]);
			if (pipefd[1] > 2)
				close(pipefd[1]);
		}
		if (*fd > 2)
			close(*fd);
		execvp(*(char **)phase->cmd.val, phase->cmd.val);
		_exit(127);
	}
	phase->pid = child;
	if (*fd != -1)
		close(*fd);
	if (!last) {
		*fd = pipefd[0];
		close(pipefd[1]);
	} else {
		*fd = -1;
	}
	return 0;
}

static bool
succeeded(const char *phase, pid_t pid, int status)
{
	if (WIFEXITED(status)) {
		if (WEXITSTATUS(status) == 0)
			return true;
		warn("%s: process %ju exited with status %d", phase, (uintmax_t)pid, WEXITSTATUS(status));
	} else if (WIFSIGNALED(status)) {
		warn("%s: process signaled: %s", phase,
#ifdef _USERLAND
			"signal"
#else
			cproc_strsignal(WTERMSIG(status))
#endif
		);
	} else {
		warn("%s: process failed", phase);
	}
	return false;
}

static void
buildobj(struct input *input, char *output)
{
	const char *phase;
	size_t i, npids;
	pid_t pid;
	int status, ret, fd;
	bool success = true;

	if (input->filetype == OBJ)
		return;
	if (input->stages & 1<<LINK) {
		input->stages &= ~(1<<LINK);
		output = strdup("/tmp/cproc-XXXXXX");
		if (!output)
			fatal("strdup:");
		fd = cproc_mkstemp(output);
		if (fd < 0)
			fatal("mkstemp:");
		close(fd);
	} else if (output) {
		if (strcmp(output, "-") == 0)
			output = NULL;
	} else if (input->stages & 1<<ASSEMBLE) {
		output = changeext(input->name, "o");
	} else if (input->stages & 1<<CODEGEN) {
		output = changeext(input->name, "s");
	} else if (input->stages & 1<<COMPILE) {
		output = changeext(input->name, "qbe");
	}
	if (strcmp(input->name, "-") == 0)
		input->name = NULL;

	npids = 0;
	for (i = PREPROCESS, fd = -1; input->stages; ++i) {
		if (!(input->stages & 1<<i))
			continue;
		input->stages &= ~(1<<i);
		ret = spawnphase(&stages[i], &fd, input->name, output, !input->stages);
		if (ret) {
			warn("%s: spawn \"%s\": %s", stages[i].name, *(char **)stages[i].cmd.val, strerror(ret));
			goto kill;
		}
		++npids;
	}
	input->name = output;

	while (npids > 0) {
		pid = wait(&status);
		if (pid < 0)
			fatal("waitpid:");
		for (i = 0; i < countof(stages); ++i) {
			if (pid == stages[i].pid) {
				--npids;
				stages[i].pid = 0;
				phase = stages[i].name;
				break;
			}
		}
		if (i == countof(stages))
			continue;  /* unknown process */
		if (!succeeded(phase, pid, status)) {
kill:
			if (success && npids > 0) {
				for (i = 0; i < countof(stages); ++i) {
#ifndef _USERLAND
					if (stages[i].pid)
						kill(stages[i].pid, SIGTERM);
#else
					/* Cproc-Linux patch: no kill(2)/signals by
					 * design (notes via ctl files); the
					 * sibling stages exit on broken pipe. */
					(void)i;
#endif
				}
			}
			success = false;
		}
	}
	if (!success) {
		if (output)
			unlink(output);
		exit(1);
	}
}

static void
buildexe(struct input *inputs, size_t ninputs, char *output)
{
	struct stageinfo *s = &stages[LINK];
	size_t i;
	int ret, status;
	pid_t pid;

	arrayaddptr(&s->cmd, "-o");
	arrayaddptr(&s->cmd, output);
	if (!flags.nostdlib && active_startfiles[0])
		arrayaddbuf(&s->cmd, active_startfiles,
		            active_nstartfiles * sizeof(*active_startfiles));
	for (i = 0; i < ninputs; ++i) {
		if (inputs[i].lib)
			arrayaddptr(&s->cmd, "-l");
		arrayaddptr(&s->cmd, inputs[i].name);
	}
	if (!flags.nostdlib && active_endfiles[0])
		arrayaddbuf(&s->cmd, active_endfiles,
		            active_nendfiles * sizeof(*active_endfiles));
	arrayaddptr(&s->cmd, NULL);

	ret = spawn(&pid, &s->cmd);
	if (ret)
		fatal("%s: spawn \"%s\": %s", s->name, *(char **)s->cmd.val, strerror(errno));
	if (waitpid(pid, &status, 0) < 0)
		fatal("waitpid %ju:", (uintmax_t)pid);
	for (i = 0; i < ninputs; ++i) {
		if (inputs[i].filetype != OBJ)
			unlink(inputs[i].name);
	}
	exit(!succeeded(s->name, pid, status));
}

static char *
nextarg(char ***argv)
{
	if ((**argv)[2] != '\0')
		return &(**argv)[2];
	++*argv;
	if (!**argv)
		usage(NULL);
	return **argv;
}

/* Consume the following argument.  Used by two-letter options such as
 * -MF/-MT/-MQ, for which nextarg() would mistake the option letter at
 * index 2 for an attached value. */
static char *
nextargfull(char ***argv)
{
	++*argv;
	if (!**argv)
		usage(NULL);
	return **argv;
}

static char *
compilecommand(char *arg)
{
	char self[PATH_MAX], *cmd;
	size_t n;

#ifndef _USERLAND
	n = readlink("/proc/self/exe", self, sizeof(self) - 5);
#else
	/* Cproc-Linux patch: no readlink() in libc; fall through to the
	 * argv[0]+"-qbe" rule (/bin/cproc -> /bin/cproc-qbe, or
	 * PATH lookup of cproc-qbe when invoked as bare `cproc`). */
	n = -1;
#endif
	if (n == (size_t)-1) {
		n = strlen(arg);
		if (n > sizeof(self) - 5)
			fatal("argv[0] is too large");
		memcpy(self, arg, n);
	} else if (n == sizeof(self) - 5) {
		fatal("target of /proc/self/exe is too large");
	}
	strcpy(self + n, "-qbe");
	cmd = strdup(self);
	if (!cmd)
		fatal("strdup:");
	return cmd;
}

static int
hasprefix(const char *str, const char *pfx)
{
	return memcmp(str, pfx, strlen(pfx)) == 0;
}

int
main(int argc, char *argv[])
{
	enum stage last = LINK;
	enum filetype filetype = 0;
	char *arg, *end, *output = NULL, *arch, *qbearch;
	struct array inputs = {0}, *cmd;
	struct input *input;
	size_t i;
	int nosse = 0; /* Cproc-Linux patch: -mno-sse -> qbe -no-sse */
	int dep_md = 0, dep_has_mf = 0, dep_has_mt = 0;

	argv0 = progname(argv[0], "cproc");
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--version") == 0) {
			puts("cproc (Cproc-Linux) 0.3.6");
			return 0;
		}
	}

	char *compilecmd = compilecommand(argv[0]);
	const char *musl_prefix = getenv("CPROC_MUSL_PREFIX");
	if (musl_prefix && !*musl_prefix)
		musl_prefix = NULL;
	char *musl_lib = NULL;
	if (musl_prefix) {
		/* Static musl mode: sibling cpp, no host GCC include path,
		 * musl --cproc__/long-double-64 defaults, musl crt/libc and
		 * host GNU ld -static. */
		char *sl = strrchr(compilecmd, '/');
		size_t dl = sl ? (size_t)(sl - compilecmd + 1) : 0;
		char *cpp = xmalloc(dl + 4);
		memcpy(cpp, compilecmd, dl);
		strcpy(cpp + dl, "cpp");
		arrayaddptr(&stages[PREPROCESS].cmd, cpp);
		arrayaddptr(&stages[PREPROCESS].cmd, "-undef");
		arrayaddptr(&stages[PREPROCESS].cmd, "-nostdinc");
		arrayaddptr(&stages[PREPROCESS].cmd, "-D");
		arrayaddptr(&stages[PREPROCESS].cmd, "__cproc__=1");
		for (i = 2; i < countof(preprocesscmd); i++) {
			if (strcmp(preprocesscmd[i], "-I") == 0 &&
			    i + 1 < countof(preprocesscmd)) {
				i++; /* skip host GCC include directory */
				continue;
			}
			if (strcmp(preprocesscmd[i], "-D") == 0 &&
			    i + 1 < countof(preprocesscmd) &&
			    strcmp(preprocesscmd[i + 1], "__SIZEOF_LONG_DOUBLE__=16") == 0) {
				arrayaddptr(&stages[PREPROCESS].cmd, "-D");
				arrayaddptr(&stages[PREPROCESS].cmd, "__SIZEOF_LONG_DOUBLE__=8");
				i++;
				continue;
			}
			arrayaddptr(&stages[PREPROCESS].cmd,
			            (void *)preprocesscmd[i]);
		}
		setenv("CPROC_LONG_DOUBLE_64", "1", 1);
		active_target = "x86_64-linux-musl";
		musl_lib = pathjoin(musl_prefix, "/lib");
		musl_startfiles[0] = pathjoin(musl_lib, "/crt1.o");
		musl_startfiles[1] = pathjoin(musl_lib, "/crti.o");
		musl_endfiles[1] = pathjoin(musl_lib, "/crtn.o");
		musl_linkcmd[5] = musl_lib;
		active_startfiles = musl_startfiles;
		active_nstartfiles = 2;
		active_endfiles = musl_endfiles;
		active_nendfiles = 2;
		active_linkcmd = musl_linkcmd;
		active_nlinkcmd = 6;
	} else {
		arrayaddbuf(&stages[PREPROCESS].cmd, preprocesscmd,
		            sizeof(preprocesscmd));
	}
	arrayaddptr(&stages[COMPILE].cmd, compilecmd);
	arrayaddbuf(&stages[CODEGEN].cmd, codegencmd, sizeof(codegencmd));
	arrayaddbuf(&stages[ASSEMBLE].cmd, assemblecmd, sizeof(assemblecmd));
	for (i = 0; i < active_nlinkcmd; i++)
		arrayaddptr(&stages[LINK].cmd, (void *)active_linkcmd[i]);

	if (hasprefix(active_target, "x86_64-apple-")) {
		arch = "x86_64-sysv";
		qbearch = "amd64_apple";
	} else if (hasprefix(active_target, "x86_64-") || hasprefix(active_target, "amd64-")) {
		arch = "x86_64-sysv";
		qbearch = "amd64_sysv";
	} else if (hasprefix(active_target, "aarch64-")) {
		arch = "aarch64";
		qbearch = "arm64";
	} else if (hasprefix(active_target, "riscv64-")) {
		arch = "riscv64";
		qbearch = "rv64";
	} else if (hasprefix(active_target, "i386-")) {
		arch = "i386";
		qbearch = "i386";
	} else {
		fatal("unsupported target '%s'", active_target);
	}
	/* Cproc-Linux patch: the -t <arch> additions are deferred until
	 * after argument parsing (see the cmdbase loop below) so a
	 * runtime -m32/-m64 can override the config.h-baked target —
	 * the same /bin/cproc binary serves both x86 flavours. */

	for (;;) {
ignore:
		++argv, --argc;
		arg = *argv;
		if (!arg)
			break;
		if (arg[0] != '-' || arg[1] == '\0') {
			input = arrayadd(&inputs, sizeof(*input));
			input->name = arg;
			input->lib = false;
			input->filetype = filetype == NONE && arg[1] ? detectfiletype(arg) : filetype;
			switch (input->filetype) {
			case ASM:    input->stages =                                     1<<ASSEMBLE|1<<LINK; break;
			case ASMPP:  input->stages = 1<<PREPROCESS|                      1<<ASSEMBLE|1<<LINK; break;
			case C:      input->stages = 1<<PREPROCESS|1<<COMPILE|1<<CODEGEN|1<<ASSEMBLE|1<<LINK; break;
			case CHDR:   input->stages = 1<<PREPROCESS                                          ; break;
			case CPPOUT: input->stages =               1<<COMPILE|1<<CODEGEN|1<<ASSEMBLE|1<<LINK; break;
			case QBE:    input->stages =                          1<<CODEGEN|1<<ASSEMBLE|1<<LINK; break;
			case OBJ:    input->stages =                                                 1<<LINK; break;
			default:     usage("reading from standard input requires -x");
			}
			continue;
		}

		/* ignore these parameters */
		for (i = 0; i < countof(ignoreflags); ++i) {
			if (strcmp(arg + 1, ignoreflags[i]) == 0)
				goto ignore;
		}

		/* TODO: use a binary search for these long parameters */
		if (strcmp(arg, "-nostdlib") == 0) {
			flags.nostdlib = true;
		} else if (strcmp(arg, "-nostdinc") == 0) {
			arrayaddptr(&stages[PREPROCESS].cmd, arg);
		} else if (strcmp(arg, "-static") == 0) {
			arrayaddptr(&stages[LINK].cmd, arg);
		} else if (strcmp(arg, "-emit-qbe") == 0) {
			if (last > COMPILE)
				last = COMPILE;
		} else if (strcmp(arg, "-include") == 0 || strcmp(arg, "-idirafter") == 0 || strcmp(arg, "-isystem") == 0 || strcmp(arg, "-iquote") == 0) {
			if (!--argc)
				usage(NULL);
			arrayaddptr(&stages[PREPROCESS].cmd, arg);
			arrayaddptr(&stages[PREPROCESS].cmd, *++argv);
		} else if (strncmp(arg, "-std=", 5) == 0) {
			/* pass through to the preprocessor, it may
			 * affect its default definitions */
			arrayaddptr(&stages[PREPROCESS].cmd, arg);
			/* cproc-linux: tell cproc-qbe whether C23-only keywords
			 * are keywords (gnu23/c23 default) or identifiers. */
			if (strstr(arg, "11") || strstr(arg, "17") || strstr(arg, "99")) {
				arrayaddptr(&stages[COMPILE].cmd, "-s");
				arrayaddptr(&stages[COMPILE].cmd, "c11");
			}
		} else if (strcmp(arg, "-funsigned-char") == 0) {
			arrayaddptr(&stages[PREPROCESS].cmd, "-funsigned-char");
			arrayaddptr(&stages[COMPILE].cmd, "-u");
		} else if (strcmp(arg, "-fsigned-char") == 0) {
			arrayaddptr(&stages[PREPROCESS].cmd, "-fsigned-char");
		} else if (strcmp(arg, "-fshort-wchar") == 0) {
			arrayaddptr(&stages[PREPROCESS].cmd, "-D");
			arrayaddptr(&stages[PREPROCESS].cmd, "__WCHAR_TYPE__=short unsigned int");
			arrayaddptr(&stages[COMPILE].cmd, "-w");
		} else if (strcmp(arg, "-pthread") == 0) {
			arrayaddptr(&stages[LINK].cmd, "-l");
			arrayaddptr(&stages[LINK].cmd, "pthread");
		} else if (strcmp(arg, "-dumpmachine") == 0) {
			/* print target and exit */
			puts(active_target);
			return 0;
		} else {
			if (arg[2] != '\0' && strchr("cESsv", arg[1]))
				usage(NULL);
			switch (arg[1]) {
			case 'c':
				if (last > ASSEMBLE)
					last = ASSEMBLE;
				break;
			case 'D':
				arrayaddptr(&stages[PREPROCESS].cmd, "-D");
				arrayaddptr(&stages[PREPROCESS].cmd, nextarg(&argv));
				break;
			case 'E':
				if (last > PREPROCESS)
					last = PREPROCESS;
				break;
			case 'g':
				/* ignore */
				break;
			case 'I':
				arrayaddptr(&stages[PREPROCESS].cmd, "-I");
				arrayaddptr(&stages[PREPROCESS].cmd, nextarg(&argv));
				break;
			case 'L':
				arrayaddptr(&stages[LINK].cmd, "-L");
				arrayaddptr(&stages[LINK].cmd, nextarg(&argv));
				break;
			case 'l':
				input = arrayadd(&inputs, sizeof(*input));
				input->name = nextarg(&argv);
				input->lib = true;
				input->filetype = OBJ;
				input->stages = 1<<LINK;
				break;
			case 'm':
				/* Cproc-Linux patch: runtime word-size selection.
				 * -m32 retargets this (x86_64-baked) driver to
				 * the ILP32 i386 target: cproc-qbe -t i386,
				 * qbe -t i386, ld -m elf_i386, and preprocess-
				 * or defines swapped from the config.h LP64
				 * set to the i386 set (cpp applies -U after
				 * -D regardless of order; -m32 also makes
				 * cpp.c itself define __i386__/__ILP32__).
				 * -m64 selects the baked x86_64 defaults. */
				if (strcmp(arg, "-mno-sse") == 0) {
					nosse = 1;
				} else if (strcmp(arg, "-m32") == 0) {
					static const char *const pp32[] = {
						"-m32",
						"-U", "__x86_64__",
						"-U", "__amd64__",
						"-U", "__LP64__",
						"-D", "__i386__",
						"-D", "__ILP32__",
						"-D", "__SIZEOF_LONG__=4",
						"-D", "__SIZEOF_POINTER__=4",
						"-D", "__SIZEOF_SIZE_T__=4",
						"-D", "__SIZEOF_PTRDIFF_T__=4",
					};
					size_t j;
					arch = "i386";
					qbearch = "i386";
					for (j = 0; j < countof(pp32); ++j)
						arrayaddptr(&stages[PREPROCESS].cmd, (void *)pp32[j]);
					/* cproc-as must assemble in 32-bit mode
					 * (it defaults to -64; see asstdin.c) —
					 * otherwise the guest assembler emits
					 * ELF64 objects from i386 IL. */
					arrayaddptr(&stages[ASSEMBLE].cmd, "-32");
					/* linkcmd[2] is the ld emulation (config.h) */
					if (stages[LINK].cmd.len > 2*sizeof(char *) &&
					    strcmp(*(char **)((char *)stages[LINK].cmd.val + 2*sizeof(char *)), "elf_x86_64") == 0)
						*(char **)((char *)stages[LINK].cmd.val + 2*sizeof(char *)) = "elf_i386";
				} else if (strcmp(arg, "-mriscv") == 0) {
					/* Cproc-Linux patch: runtime riscv64 selection
					 * (stage S5), mirroring the -m32 arm above:
					 * cproc-qbe -t riscv64, qbe -t rv64, and
					 * the preprocessor define set swapped from
					 * the config.h x86_64 baseline to the riscv64
					 * set (Makefile KERN_CPPFLAGS riscv branch;
					 * LP64/__SIZEOF_*=8 are already in the baked
					 * baseline, cpp applies -U after its -D).
					 * The assemble stage gets -mriscv so cproc-as
					 * forwards it to `as -mriscv` (asstdin.c mode
					 * wiring lands with the guest riscv build,
					 * stage S6).  The link stage swaps both the
					 * emulation (elf_x86_64 -> elf64lriscv,
					 * accepted by ld.c alongside -mriscv) and
					 * the script (/usr/lib/user.ld ->
					 * /usr/lib/user_riscv.ld). */
					static const char *const pprv[] = {
						"-U", "__x86_64__",
						"-U", "__amd64__",
						"-U", "__i386__",
						"-D", "__riscv",
						"-D", "__riscv_xlen=64",
						"-D", "__riscv_i",
						"-D", "__riscv_m",
						"-D", "__riscv_a",
						"-D", "__riscv_f",
						"-D", "__riscv_d",
						"-D", "__riscv_c",
						"-D", "__riscv_flen=64",
					};
					size_t j;
					arch = "riscv64";
					qbearch = "rv64";
					for (j = 0; j < countof(pprv); ++j)
						arrayaddptr(&stages[PREPROCESS].cmd, (void *)pprv[j]);
					arrayaddptr(&stages[ASSEMBLE].cmd, "-mriscv");
					{
						/* linkcmd slots are char * in an
						 * array; patch in place wherever the
						 * baked emulation/script sit. */
						char **lc = stages[LINK].cmd.val;
						size_t ln = stages[LINK].cmd.len / sizeof(char *);
						for (j = 0; j < ln; ++j) {
							if (strcmp(lc[j], "elf_x86_64") == 0)
								lc[j] = "elf64lriscv";
							else if (strcmp(lc[j], "/usr/lib/user.ld") == 0)
								lc[j] = "/usr/lib/user_riscv.ld";
						}
					}
				} else if (strcmp(arg, "-m64") == 0) {
					arch = "x86_64-sysv";
					qbearch = "amd64_sysv";
				} else {
					usage("unknown option '%s'", arg);
				}
				break;
			case 'M':
				if (strcmp(arg, "-M") == 0 || strcmp(arg, "-MM") == 0) {
					arrayaddptr(&stages[PREPROCESS].cmd, arg);
					if (last > PREPROCESS)
						last = PREPROCESS;
				} else if (strcmp(arg, "-MD") == 0 || strcmp(arg, "-MMD") == 0) {
					arrayaddptr(&stages[PREPROCESS].cmd, arg);
					dep_md = 1;
				} else if (strncmp(arg, "-MT", 3) == 0 || strncmp(arg, "-MQ", 3) == 0) {
					const char *v = arg[3] ? arg + 3 : nextargfull(&argv);
					arrayaddptr(&stages[PREPROCESS].cmd,
					            arg[3] ? (arg[2] == 'Q' ? "-MQ" : "-MT") : arg);
					arrayaddptr(&stages[PREPROCESS].cmd, v);
					dep_has_mt = 1;
				} else if (strncmp(arg, "-MF", 3) == 0) {
					const char *v = arg[3] ? arg + 3 : nextargfull(&argv);
					arrayaddptr(&stages[PREPROCESS].cmd, "-MF");
					arrayaddptr(&stages[PREPROCESS].cmd, v);
					dep_has_mf = 1;
				} else {
					usage(NULL);
				}
				break;
			case 'O':
				/* ignore */
				break;
			case 'o':
				output = nextarg(&argv);
				break;
			case 'P':
				arrayaddptr(&stages[PREPROCESS].cmd, "-P");
				break;
			case 'S':
				if (last > CODEGEN)
					last = CODEGEN;
				break;
			case 's':
				arrayaddptr(&stages[LINK].cmd, "-s");
				break;
			case 'U':
				arrayaddptr(&stages[PREPROCESS].cmd, "-U");
				arrayaddptr(&stages[PREPROCESS].cmd, nextarg(&argv));
				break;
			case 'v':
				flags.verbose = true;
				break;
			case 'W':
				if (arg[2] && arg[3] == ',') {
					switch (arg[2]) {
					case 'p': cmd = &stages[PREPROCESS].cmd; break;
					case 'a': cmd = &stages[ASSEMBLE].cmd; break;
					case 'l': cmd = &stages[LINK].cmd; break;
					default: usage(NULL);
					}
					for (arg += 4; arg; arg = end ? end + 1 : NULL) {
						end = strchr(arg, ',');
						if (end)
							*end = '\0';
						arrayaddptr(cmd, arg);
					}
				} else {
					/* ignore warning flag */
				}
				break;
			case 'x':
				arg = nextarg(&argv);
				if (strcmp(arg, "none") == 0)
					filetype = NONE;
				else if (strcmp(arg, "c") == 0)
					filetype = C;
				else if (strcmp(arg, "c-header") == 0)
					filetype = CHDR;
				else if (strcmp(arg, "cpp-output") == 0)
					filetype = CPPOUT;
				else if (strcmp(arg, "qbe") == 0)
					filetype = QBE;
				else if (strcmp(arg, "assembler") == 0)
					filetype = ASM;
				else if (strcmp(arg, "assembler-with-cpp") == 0)
					filetype = ASMPP;
				else
					usage("unknown language '%s'", arg);
				break;
			default:
				usage("unknown option '%s'", arg);
			}
		}
	}

	/* Cproc-Linux patch: emit the (possibly -m32/-m64-overridden) target
	 * selection now that parsing is done. */
	arrayaddptr(&stages[COMPILE].cmd, "-t");
	arrayaddptr(&stages[COMPILE].cmd, arch);
	arrayaddptr(&stages[CODEGEN].cmd, "-t");
	arrayaddptr(&stages[CODEGEN].cmd, qbearch);
	/* -no-sse is meaningless on the i386 backend (it never emits SSE). */
	if (nosse && strcmp(qbearch, "i386") != 0)
		arrayaddptr(&stages[CODEGEN].cmd, "-no-sse");

	/* GCC naming for -MD/-MMD with -c: "-o out.o" writes out.d and
	 * names out.o as the dependency target.  The preprocessing stage
	 * writes to a pipe and never sees the object name, so pass both
	 * explicitly unless the user chose them. */
	if (dep_md && last == ASSEMBLE && output != NULL &&
	    strcmp(output, "-") != 0) {
		char *dpath = changeext_path(output, "d");
		if (!dep_has_mf) {
			arrayaddptr(&stages[PREPROCESS].cmd, "-MF");
			arrayaddptr(&stages[PREPROCESS].cmd, dpath);
		}
		if (!dep_has_mt) {
			arrayaddptr(&stages[PREPROCESS].cmd, "-MT");
			arrayaddptr(&stages[PREPROCESS].cmd, output);
		}
	}

	for (i = 0; i < countof(stages); ++i)
		stages[i].cmdbase = stages[i].cmd.len;
	if (inputs.len == 0)
		usage(NULL);
	if (output) {
		if (strcmp(output, "-") == 0) {
			if (last >= ASSEMBLE)
				usage("cannot write object to stdout");
		} else if (last != LINK && inputs.len > sizeof(*input)) {
			usage("cannot specify -o with multiple input files without linking");
		}
	}
	arrayforeach (&inputs, input) {
		/* ignore the input if it doesn't participate in the last stage */
		if (!(input->stages & 1 << last))
			continue;
		/* only run up through the last stage */
		input->stages &= (1 << last + 1) - 1;
		buildobj(input, output);
	}
	if (last == LINK) {
		if (!output)
			output = "a.out";
		buildexe(inputs.val, inputs.len / sizeof(*input), output);
	}
	return 0;
}
