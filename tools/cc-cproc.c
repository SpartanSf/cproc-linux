/*
 * Cproc-Linux compiler driver wrapper (tools/cc-cproc.c).
 *
 * GCC-dialect Kbuild driver around the built cpp -> cproc-qbe -> qbe ->
 * replacement-as pipeline.  Host GCC is only used for the explicit opt-in
 * CPROC_FALLBACK=1 path; C compilation, assembly and dependency generation
 * work without invoking GCC.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *rootdir;
static char cproc_path[4096];
static char cpp_path[4096];

/* Configured at toolchain build time by tools/build-toolchain.sh from the
 * host compiler's file layout.  These let the driver answer include-path
 * and -print-file-name queries without executing the host GCC. */
#ifndef CPROC_GCCINC
#define CPROC_GCCINC ""
#endif
#ifndef CPROC_GCCLIB
#define CPROC_GCCLIB ""
#endif
#ifndef CPROC_GCCPLUGIN
#define CPROC_GCCPLUGIN ""
#endif
/* Project version, substituted by tools/build-toolchain.sh from VERSION. */
#ifndef CPROC_VERSION
#define CPROC_VERSION "0.3.5"
#endif

/* Host GCC is only used for the explicitly requested CPROC_FALLBACK=1
 * path (and the optional gcc-fallback.txt list).  Configurable via
 * CPROC_GCC or HOSTCC; unresolved names are looked up on PATH.  (Never
 * default to CC, which is normally this wrapper itself.) */
static const char *
host_gcc(void)
{
	const char *p = getenv("CPROC_GCC");
	if (p && *p)
		return p;
	p = getenv("HOSTCC");
	if (p && *p)
		return p;
	return "gcc";
}

static const char *const strip_prefixes[] = {
	"-W", "-O", "-g", "-pipe", "--param=", "-pedantic", "-w", NULL
};
static const char *const strip_mflags[] = {
	"-mno-mmx", "-mno-sse2", "-mno-3dnow", "-mno-avx",
	"-mno-80387", "-mno-red-zone", "-mno-fp-ret-in-387", NULL
};
/* Codegen flags accepted and ignored because cproc's behaviour already
 * matches them or they only affect diagnostics/unwinding/alignment. */
static const char *const ignore_fexact[] = {
	"-fPIC", "-fPIE", "-fno-PIC", "-fno-pic", "-fno-PIE", "-fno-pie",
	"-ffreestanding", "-fno-common", "-fno-strict-aliasing",
	"-fno-strict-overflow", "-fno-delete-null-pointer-checks",
	"-fno-allow-store-data-races", "-fno-stack-protector",
	"-fno-stack-clash-protection", "-fno-stack-check", "-fconserve-stack",
	"-fno-asynchronous-unwind-tables", "-fasynchronous-unwind-tables",
	"-fno-unwind-tables", "-fomit-frame-pointer", "-fno-omit-frame-pointer",
	"-fno-jump-tables", "-fno-function-sections", "-fno-data-sections",
	"-fno-ident", "-fno-inline", "-fno-inline-functions-called-once",
	"-fno-optimize-sibling-calls", "-foptimize-sibling-calls",
	"-fno-tree-loop-im", "-fno-tree-vectorize", "-fno-gcse",
	"-fno-conserve-stack", "-fno-partial-inlining", "-fno-ipa-cp-clone",
	"-fno-ipa-sra", "-fno-isolate-erroneous-paths-dereference",
	"-fno-reorder-blocks", "-fno-var-tracking",
	"-fno-zero-initialized-in-bss", "-fno-exceptions", "-fno-rtti",
	"-fno-plt", "-fno-cf-protection", "-fcf-protection=none",
	"-fverbose-asm", "-fno-verbose-asm", NULL
};
static const char *const ignore_fprefix[] = {
	"-falign-functions=", "-fmacro-prefix-map=", "-fdebug-prefix-map=",
	"-fno-builtin-", NULL
};
static const char *const reject_fprefixes[] = {
	"--param=", "-ftrivial-auto-var-init", "-fzero-init-padding-bits",
	"-fmin-function-alignment", "-falign-jumps", "-falign-loops",
	"-fstrict-flex-arrays", "-fcf-protection", "-fpatchable-function-entry",
	"-fzero-call-used-regs", "-finline-stringops", "-fprofile-",
	"-ftest-coverage", "-fstack-clash", "-fshort-enums",
	"-funsigned-bitfields", "-fsigned-bitfields", "-fwrapv", "-ftrapv",
	"-fstack-protector", "-fsanitize", "-fdata-sections",
	"-ffunction-sections", NULL
};
static const char *const reject_mflags_prefix[] = {
	"-mindirect-branch", "-mfunction-return", "-mrecord-mcount", "-mfentry",
	"-mstack-alignment", "-mstack-protector", "-mharden-sls",
	"-mretpoline", "-m16", "-m32-", "-msoft-float", "-mregparm", NULL
};
static const char *const arg_opts[] = {
	"-o", "-I", "-D", "-U", "-include", "-isystem", "-idirafter",
	"-iquote", "-imacros", "-MF", "-MT", "-MQ", "-L", "-l", "-x", NULL
};

struct strvec {
	char **v;
	size_t n, cap;
};

static void *
xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);
	if (!p) {
		fprintf(stderr, "cc-cproc: out of memory\n");
		exit(1);
	}
	return p;
}

static char *
xstrdup(const char *s)
{
	size_t n = strlen(s) + 1;
	char *p = xmalloc(n);
	memcpy(p, s, n);
	return p;
}

static void
sv_push(struct strvec *sv, const char *s)
{
	if (sv->n + 2 > sv->cap) {
		sv->cap = sv->cap ? sv->cap * 2 : 32;
		sv->v = realloc(sv->v, sv->cap * sizeof(*sv->v));
		if (!sv->v) {
			fprintf(stderr, "cc-cproc: out of memory\n");
			exit(1);
		}
	}
	sv->v[sv->n++] = (char *)s;
}

struct deptarget {
	char *name;
	bool quote;
};

struct deptargets {
	struct deptarget *v;
	size_t n, cap;
};

struct depopts {
	char *file;
	bool auto_file;
	bool system_headers;
	bool phony;
	bool missing;
	bool dep_only;
	bool nostdinc;
	struct deptargets targets;
	struct strvec flags;
	bool m32;
};

static void
dt_push(struct deptargets *dt, const char *name, bool quote)
{
	if (dt->n + 1 > dt->cap) {
		dt->cap = dt->cap ? dt->cap * 2 : 8;
		dt->v = realloc(dt->v, dt->cap * sizeof(*dt->v));
		if (!dt->v) {
			fprintf(stderr, "cc-cproc: out of memory\n");
			exit(1);
		}
	}
	dt->v[dt->n].name = xstrdup(name);
	dt->v[dt->n].quote = quote;
	dt->n++;
}

static bool
in_list(const char *s, const char *const *list)
{
	for (; *list; list++)
		if (strcmp(s, *list) == 0)
			return true;
	return false;
}

static bool
has_prefix_list(const char *s, const char *const *list)
{
	for (; *list; list++)
		if (strncmp(s, *list, strlen(*list)) == 0)
			return true;
	return false;
}

static bool
starts_with(const char *s, const char *p)
{
	return strncmp(s, p, strlen(p)) == 0;
}

static bool
ends_with(const char *s, const char *p)
{
	size_t a = strlen(s), b = strlen(p);
	return a >= b && memcmp(s + a - b, p, b) == 0;
}

static void
errmsg(const char *fmt, ...)
{
	va_list ap;
	fputs("cc-cproc: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static char *
last_strstr(char *hay, const char *needle)
{
	char *found = NULL, *p = hay;
	while ((p = strstr(p, needle)) != NULL) {
		found = p;
		p++;
	}
	return found;
}

/* Derive the repository root from the executable path.  Nested trees can
 * contain more than one "/build/bin/" or "/tools/" component, so use the
 * last matching one rather than the first, and validate that the derived
 * root actually contains build/bin/cproc. */
static void
init_root(const char *argv0)
{
	static char exe[4096];
	static char roots[3][4096];
	int nroots = 0;
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n > 0) {
		exe[n] = 0;
	} else {
		if (!realpath(argv0, exe))
			strcpy(exe, argv0);
	}

	char *s = last_strstr(exe, "/build/bin/");
	if (s) {
		snprintf(roots[nroots], sizeof roots[nroots], "%.*s",
		         (int)(s - exe), exe);
		nroots++;
	}
	s = last_strstr(exe, "/tools/");
	if (s) {
		snprintf(roots[nroots], sizeof roots[nroots], "%.*s",
		         (int)(s - exe), exe);
		nroots++;
	}
	s = strrchr(exe, '/');
	if (s) {
		*s = 0;
		s = strrchr(exe, '/');
		if (s)
			*s = 0;
		snprintf(roots[nroots], sizeof roots[nroots], "%s", exe);
		nroots++;
	}

	const char *chosen = nroots ? roots[0] : ".";
	for (int i = 0; i < nroots; i++) {
		snprintf(cproc_path, sizeof cproc_path, "%s/build/bin/cproc",
		         roots[i]);
		if (access(cproc_path, X_OK) == 0) {
			chosen = roots[i];
			break;
		}
	}
	rootdir = xstrdup(chosen);
	snprintf(cproc_path, sizeof cproc_path, "%s/build/bin/cproc", rootdir);
	snprintf(cpp_path, sizeof cpp_path, "%s/build/bin/cpp", rootdir);
}

static char **
make_gcc_fallback_argv(int argc, char **argv)
{
	char **gargv = xmalloc(((size_t)argc + 2) * sizeof(*gargv));
	gargv[0] = (char *)host_gcc();
	gargv[1] = "-D__cproc__=1";
	for (int i = 1; i < argc; i++)
		gargv[i + 1] = argv[i];
	gargv[argc + 1] = NULL;
	return gargv;
}

static int
run_argv(char *const *args)
{
	pid_t pid = fork();
	if (pid < 0) {
		perror("cc-cproc: fork");
		return 1;
	}
	if (pid == 0) {
		execvp(args[0], args);
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 1;
	if (WIFEXITED(st))
		return WEXITSTATUS(st);
	if (WIFSIGNALED(st))
		return 128 + WTERMSIG(st);
	return 1;
}

struct buf {
	char *p;
	size_t len, cap;
};

static void
buf_add(struct buf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 4096;
		while (cap < b->len + n + 1)
			cap *= 2;
		b->p = realloc(b->p, cap);
		if (!b->p) {
			fprintf(stderr, "cc-cproc: out of memory\n");
			exit(1);
		}
		b->cap = cap;
	}
	memcpy(b->p + b->len, s, n);
	b->len += n;
	b->p[b->len] = 0;
}

static void
buf_init(struct buf *b)
{
	b->p = xmalloc(1);
	b->p[0] = 0;
	b->len = 0;
	b->cap = 1;
}

static int
run_capture(char *const *args, struct buf *outb, struct buf *errb)
{
	int op[2], ep[2];
	if (pipe(op) < 0 || pipe(ep) < 0)
		return 127;
	pid_t pid = fork();
	if (pid < 0) {
		close(op[0]); close(op[1]); close(ep[0]); close(ep[1]);
		return 127;
	}
	if (pid == 0) {
		dup2(op[1], 1);
		dup2(ep[1], 2);
		close(op[0]); close(op[1]); close(ep[0]); close(ep[1]);
		execvp(args[0], args);
		_exit(127);
	}
	close(op[1]); close(ep[1]);
	struct pollfd pf[2];
	pf[0].fd = op[0]; pf[0].events = POLLIN;
	pf[1].fd = ep[0]; pf[1].events = POLLIN;
	int openfds = 2;
	char tmp[8192];
	while (openfds > 0) {
		int r = poll(pf, 2, -1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		for (int i = 0; i < 2; i++) {
			if (pf[i].fd < 0)
				continue;
			if (pf[i].revents & (POLLIN | POLLHUP | POLLERR)) {
				ssize_t n = read(pf[i].fd, tmp, sizeof tmp);
				if (n > 0) {
					buf_add(i == 0 ? outb : errb, tmp, (size_t)n);
				} else if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
					close(pf[i].fd);
					pf[i].fd = -1;
					openfds--;
				}
			}
		}
	}
	close(op[0]); close(ep[0]);
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 127;
	if (WIFEXITED(st))
		return WEXITSTATUS(st);
	if (WIFSIGNALED(st))
		return 128 + WTERMSIG(st);
	return 1;
}

static bool
append_record(const char *logpath, const char *fmt, ...)
{
	if (!logpath)
		return true;
	va_list ap, ap2;
	va_start(ap, fmt);
	va_copy(ap2, ap);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0) {
		va_end(ap2);
		errmsg("cannot format compile record");
		return false;
	}
	char *line = xmalloc((size_t)n + 1);
	vsnprintf(line, (size_t)n + 1, fmt, ap2);
	va_end(ap2);
	int fd = open(logpath, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
	bool ok = fd >= 0;
	int saved = errno;
	if (ok) {
		if (flock(fd, LOCK_EX) < 0) {
			/* flock can be unavailable on some filesystems; O_APPEND
			 * with a single line write is still atomic on Linux. */
		}
		size_t off = 0;
		while (off < (size_t)n) {
			ssize_t w = write(fd, line + off, (size_t)n - off);
			if (w < 0) {
				if (errno == EINTR)
					continue;
				ok = false;
				break;
			}
			if (w == 0) {
				ok = false;
				break;
			}
			off += (size_t)w;
		}
		if (!ok)
			saved = errno;
		flock(fd, LOCK_UN);
		if (close(fd) < 0 && ok) {
			ok = false;
			saved = errno;
		}
	}
	if (!ok)
		errmsg("cannot write compile record '%s': %s", logpath,
		       strerror(saved));
	free(line);
	return ok;
}

static char *
input_to_obj(const char *in)
{
	if (in && (ends_with(in, ".c") || ends_with(in, ".i") ||
	           ends_with(in, ".S") || ends_with(in, ".s"))) {
		size_t n = strlen(in);
		char *s = xmalloc(n + 1);
		memcpy(s, in, n);
		s[n - 1] = 'o';
		s[n] = 0;
		return s;
	}
	return xstrdup("a.o");
}

/* Return a configured host-GCC file/query answer without running GCC. */
static const char *
configured_gcc_file(const char *what, char *buf, size_t bufsz)
{
	if (strcmp(what, "include") == 0) {
		const char *over = getenv("CPROC_GCCINC");
		if (over && *over)
			return over;
		if (CPROC_GCCINC[0])
			return CPROC_GCCINC;
		return NULL;
	}
	if (strcmp(what, "plugin") == 0 && CPROC_GCCPLUGIN[0])
		return CPROC_GCCPLUGIN;
	if (CPROC_GCCLIB[0] && !strchr(what, '/')) {
		snprintf(buf, bufsz, "%s/%s", CPROC_GCCLIB, what);
		if (access(buf, R_OK) == 0)
			return buf;
	}
	return NULL;
}

static char *
derive_depfile(const char *out_obj, const char *src)
{
	char *tmp = NULL;
	const char *base = out_obj;
	if (!base || !*base) {
		tmp = input_to_obj(src);
		base = tmp;
	}
	const char *slash = strrchr(base, '/');
	const char *dot = strrchr(base, '.');
	char *s;
	if (dot && (!slash || dot > slash) && dot[1]) {
		size_t stem = (size_t)(dot - base);
		s = xmalloc(stem + 3);
		memcpy(s, base, stem);
		s[stem] = '.';
		s[stem + 1] = 'd';
		s[stem + 2] = 0;
	} else {
		size_t n = strlen(base);
		s = xmalloc(n + 3);
		memcpy(s, base, n);
		s[n] = '.';
		s[n + 1] = 'd';
		s[n + 2] = 0;
	}
	free(tmp);
	return s;
}

/* Baseline macros matching tools/config.h.in (and cproc's preprocess
 * command).  Keep in sync with the host config template. */
static const char *const dep_defines[] = {
	"-D__GNUC__=5", "-D__GNUC_MINOR__=1", "-D__GNUC_PATCHLEVEL__=0",
	"-D__STDC_VERSION__=201112L", "-D__STDC_HOSTED__=0",
	"-D__CHAR_BIT__=8", "-D__SIZEOF_INT__=4", "-D__SIZEOF_LONG_LONG__=8",
	"-D__SIZEOF_SHORT__=2", "-D__SIZEOF_FLOAT__=4", "-D__SIZEOF_DOUBLE__=8",
	"-D__SIZEOF_LONG_DOUBLE__=16",
	"-D__SIZE_TYPE__=long unsigned int",
	"-D__PTRDIFF_TYPE__=long int", "-D__WCHAR_TYPE__=int",
	"-D__WINT_TYPE__=unsigned int", "-D__INTMAX_TYPE__=long int",
	"-D__UINTMAX_TYPE__=long unsigned int", "-D__INTPTR_TYPE__=long int",
	"-D__UINTPTR_TYPE__=long unsigned int",
	"-D__INT8_TYPE__=signed char", "-D__INT16_TYPE__=short int",
	"-D__INT32_TYPE__=int", "-D__INT64_TYPE__=long int",
	"-D__UINT8_TYPE__=unsigned char", "-D__UINT16_TYPE__=short unsigned int",
	"-D__UINT32_TYPE__=unsigned int", "-D__UINT64_TYPE__=long unsigned int",
	"-D__INT_LEAST8_TYPE__=signed char", "-D__INT_LEAST16_TYPE__=short int",
	"-D__INT_LEAST32_TYPE__=int", "-D__INT_LEAST64_TYPE__=long int",
	"-D__UINT_LEAST8_TYPE__=unsigned char",
	"-D__UINT_LEAST16_TYPE__=short unsigned int",
	"-D__UINT_LEAST32_TYPE__=unsigned int",
	"-D__UINT_LEAST64_TYPE__=long unsigned int",
	"-D__INT_FAST8_TYPE__=signed char", "-D__INT_FAST16_TYPE__=long int",
	"-D__INT_FAST32_TYPE__=long int", "-D__INT_FAST64_TYPE__=long int",
	"-D__UINT_FAST8_TYPE__=unsigned char",
	"-D__UINT_FAST16_TYPE__=long unsigned int",
	"-D__UINT_FAST32_TYPE__=long unsigned int",
	"-D__UINT_FAST64_TYPE__=long unsigned int",
	"-D__SIG_ATOMIC_TYPE__=int",
	"-D__USER_LABEL_PREFIX__=", "-D__REGISTER_PREFIX__=",
	"-D__SCHAR_MAX__=0x7f", "-D__SHRT_MAX__=0x7fff",
	"-D__LONG_MAX__=0x7fffffffffffffffL",
	"-D__WCHAR_MAX__=0x7fffffff", "-D__WCHAR_MIN__=(-__WCHAR_MAX__ - 1)",
	"-D__WINT_MAX__=0xffffffffU", "-D__WINT_MIN__=0U",
	"-D__SIZE_MAX__=0xffffffffffffffffUL",
	"-D__PTRDIFF_MAX__=0x7fffffffffffffffL",
	"-D__INTMAX_MAX__=0x7fffffffffffffffL",
	"-D__UINTMAX_MAX__=0xffffffffffffffffUL",
	"-D__INTPTR_MAX__=0x7fffffffffffffffL",
	"-D__UINTPTR_MAX__=0xffffffffffffffffUL",
	"-D__INT8_MAX__=0x7f", "-D__INT16_MAX__=0x7fff",
	"-D__INT32_MAX__=0x7fffffff", "-D__INT64_MAX__=0x7fffffffffffffffL",
	"-D__UINT8_MAX__=0xff", "-D__UINT16_MAX__=0xffff",
	"-D__UINT32_MAX__=0xffffffffU",
	"-D__UINT64_MAX__=0xffffffffffffffffUL",
	"-D__INT_LEAST8_MAX__=0x7f", "-D__INT_LEAST16_MAX__=0x7fff",
	"-D__INT_LEAST32_MAX__=0x7fffffff",
	"-D__INT_LEAST64_MAX__=0x7fffffffffffffffL",
	"-D__UINT_LEAST8_MAX__=0xff", "-D__UINT_LEAST16_MAX__=0xffff",
	"-D__UINT_LEAST32_MAX__=0xffffffffU",
	"-D__UINT_LEAST64_MAX__=0xffffffffffffffffUL",
	"-D__INT_FAST8_MAX__=0x7f", "-D__INT_FAST16_MAX__=0x7fffffffffffffffL",
	"-D__INT_FAST32_MAX__=0x7fffffffffffffffL",
	"-D__INT_FAST64_MAX__=0x7fffffffffffffffL",
	"-D__UINT_FAST8_MAX__=0xff",
	"-D__UINT_FAST16_MAX__=0xffffffffffffffffUL",
	"-D__UINT_FAST32_MAX__=0xffffffffffffffffUL",
	"-D__UINT_FAST64_MAX__=0xffffffffffffffffUL",
	"-D__SIG_ATOMIC_MAX__=0x7fffffff",
	"-D__SIG_ATOMIC_MIN__=(-__SIG_ATOMIC_MAX__ - 1)",
	"-D__SIZEOF_WCHAR_T__=4", "-D__SIZEOF_WINT_T__=4",
	"-D__STDC_NO_ATOMICS__",
	"-D__STDC_NO_COMPLEX__", "-D__extension__=", "-D__x86_64__",
	"-D__amd64__", "-D__LP64__", "-D__linux__", "-D__unix__",
	"-D__ELF__", "-D__SIZEOF_LONG__=8", "-D__SIZEOF_POINTER__=8",
	"-D__SIZEOF_SIZE_T__=8", "-D__SIZEOF_PTRDIFF_T__=8",
	"-D__INT_MAX__=0x7fffffff",
	"-D__LONG_LONG_MAX__=0x7fffffffffffffffL",
	"-D__STDC_ENDIAN_LITTLE__=1234", "-D__STDC_ENDIAN_BIG__=4321",
	"-D__STDC_ENDIAN_NATIVE__=1234",
	"-D__ORDER_LITTLE_ENDIAN__=1234", "-D__ORDER_BIG_ENDIAN__=4321",
	"-D__BYTE_ORDER__=1234", "-D__FLT_EVAL_METHOD__=0",
	"-D__BITINT_MAXWIDTH__=64", NULL
};

/* Add the host baseline preprocessor invocation matching the generated
 * cproc config.h preprocesscmd, followed by user preprocessor flags. */
static void
cpp_start_argv(struct strvec *av, bool m32, bool define_cproc, bool nostdinc)
{
	sv_push(av, cpp_path);
	sv_push(av, "-undef");
	if (CPROC_GCCINC[0]) {
		sv_push(av, "-I");
		sv_push(av, CPROC_GCCINC);
	}
	for (size_t k = 0; dep_defines[k]; k++)
		sv_push(av, dep_defines[k]);
	if (define_cproc)
		sv_push(av, "-D__cproc__=1");
	if (m32) {
		sv_push(av, "-m32");
		sv_push(av, "-U__x86_64__");
		sv_push(av, "-U__amd64__");
		sv_push(av, "-U__LP64__");
		sv_push(av, "-D__i386__");
		sv_push(av, "-D__ILP32__");
		sv_push(av, "-D__SIZEOF_LONG__=4");
		sv_push(av, "-D__SIZEOF_POINTER__=4");
		sv_push(av, "-D__SIZEOF_SIZE_T__=4");
		sv_push(av, "-D__SIZEOF_PTRDIFF_T__=4");
	}
	if (nostdinc)
		sv_push(av, "-nostdinc");
}

static char *
make_escape(const char *s, bool quote)
{
	struct buf b;
	buf_init(&b);
	for (const char *p = s; *p; p++) {
		char c = *p;
		if (quote && (c == ' ' || c == '\t' || c == '#')) {
			buf_add(&b, "\\", 1);
			buf_add(&b, &c, 1);
		} else if (quote && c == '$') {
			buf_add(&b, "$$", 2);
		} else {
			buf_add(&b, &c, 1);
		}
	}
	return b.p;
}

/* Prepare dependency request: derive default file/target if needed.
 * Returns 1 if a dependency output is wanted, 0 to skip, -1 on error. */
static int
dep_prepare(struct depopts *dep, const char *src, const char *out_obj,
            bool default_target)
{
	if (!dep->file && !dep->auto_file && !dep->dep_only)
		return 0;
	/* Dependency generation only applies to real file compilations;
	 * preprocessing from stdin (e.g. Kbuild checksyscalls.sh) has no
	 * file whose headers can be listed. */
	if (!src || strcmp(src, "-") == 0)
		return 0;
	if (dep->auto_file || (!dep->file && !dep->dep_only)) {
		free(dep->file);
		dep->file = derive_depfile(out_obj, src);
		dep->auto_file = false;
	}
	if (dep->file && !*dep->file) {
		errmsg("empty dependency file name");
		return -1;
	}
	if (default_target && dep->targets.n == 0) {
		char *t = (out_obj && *out_obj) ? xstrdup(out_obj)
		                                : input_to_obj(src);
		dt_push(&dep->targets, t, true);
		free(t);
	}
	return 1;
}

static int
dep_generate(struct depopts *dep, const char *src, const char *out_obj,
             bool is_c)
{
	int prep = dep_prepare(dep, src, out_obj, !dep->dep_only);
	if (prep <= 0)
		return prep < 0 ? 1 : 0;
	struct strvec av = {0};
	/* -nostdinc used to be a no-op in the standalone cpp, so passing it
	 * unconditionally here still searched the system directories.  It
	 * now really excludes them; dependency generation must see them
	 * unless the user asked for -nostdinc. */
	cpp_start_argv(&av, dep->m32, is_c, dep->nostdinc);
	if (!is_c)
		sv_push(&av, "-D__ASSEMBLER__=1");
	for (size_t k = 0; k < dep->flags.n; k++)
		sv_push(&av, dep->flags.v[k]);
	sv_push(&av, dep->system_headers ? "-M" : "-MM");
	if (dep->file) {
		sv_push(&av, "-MF");
		sv_push(&av, dep->file);
	}
	for (size_t k = 0; k < dep->targets.n; k++) {
		sv_push(&av, dep->targets.v[k].quote ? "-MQ" : "-MT");
		sv_push(&av, dep->targets.v[k].name);
	}
	if (dep->phony)
		sv_push(&av, "-MP");
	if (dep->missing)
		sv_push(&av, "-MG");
	sv_push(&av, src);
	av.v[av.n] = NULL;
	int rc = run_argv(av.v);
	free(av.v);
	int result = rc == 0 ? 0 : 1;
	if (result)
		errmsg("dependency generation failed for '%s'", src);
	return result;
}

static int
write_simple_dep(struct depopts *dep, const char *src, const char *out_obj)
{
	int prep = dep_prepare(dep, src, out_obj, !dep->dep_only);
	if (prep <= 0)
		return prep < 0 ? 1 : 0;
	FILE *out = stdout;
	bool close_out = false;
	if (dep->file && strcmp(dep->file, "-") != 0) {
		out = fopen(dep->file, "w");
		if (!out) {
			errmsg("cannot open dependency file '%s': %s",
			       dep->file, strerror(errno));
			return 1;
		}
		close_out = true;
	}
	if (dep->targets.n == 0) {
		/* Standalone -M/-MM on a non-preprocessed .s: derive target. */
		char *tmp = (out_obj && *out_obj) ? xstrdup(out_obj)
		                                   : input_to_obj(src);
		char *q = make_escape(tmp, true);
		free(tmp);
		fprintf(out, "%s:", q);
		free(q);
	} else {
		for (size_t k = 0; k < dep->targets.n; k++) {
			char *q = make_escape(dep->targets.v[k].name,
			                      dep->targets.v[k].quote);
			if (k)
				fputs(" ", out);
			fputs(q, out);
			free(q);
		}
		fputs(":", out);
	}
	char *srcq = make_escape(src, true);
	fprintf(out, " %s\n", srcq);
	free(srcq);
	if (close_out) {
		if (fclose(out) != 0) {
			errmsg("error writing dependency file '%s'", dep->file);
			return 1;
		}
	}
	return 0;
}

/* Preprocess one assembly translation unit with the built cpp. */
static int
preprocess_asm(const struct depopts *dep, const char *src, const char *outfile)
{
	struct strvec av = {0};
	cpp_start_argv(&av, dep->m32, false, dep->nostdinc);
	sv_push(&av, "-D__ASSEMBLER__=1");
	for (size_t k = 0; k < dep->flags.n; k++)
		sv_push(&av, dep->flags.v[k]);
	sv_push(&av, "-o");
	sv_push(&av, outfile);
	sv_push(&av, src);
	av.v[av.n] = NULL;
	int rc = run_argv(av.v);
	free(av.v);
	return rc;
}

static int
run_cpp_macro_dump(const struct depopts *dep, const char *src)
{
	struct strvec av = {0};
	cpp_start_argv(&av, dep->m32, false, dep->nostdinc);
	for (size_t k = 0; k < dep->flags.n; k++)
		sv_push(&av, dep->flags.v[k]);
	sv_push(&av, "-dM");
	if (src)
		sv_push(&av, src);
	av.v[av.n] = NULL;
	int rc = run_argv(av.v);
	free(av.v);
	return rc;
}

static const char *
find_as(void)
{
	const char *p = getenv("CPROC_AS");
	if (p && *p)
		return p;
	p = getenv("AS");
	if (p && *p)
		return p;
	static char local[4096];
	snprintf(local, sizeof local, "%s/build/bin/as", rootdir);
	if (access(local, X_OK) == 0)
		return local;
	return "as";
}

static char *
default_asm_output(const char *src, bool want_s)
{
	const char *slash = strrchr(src, '/');
	const char *base = slash ? slash + 1 : src;
	const char *dot = strrchr(base, '.');
	size_t stem = dot ? (size_t)(dot - base) : strlen(base);
	char *s = xmalloc(stem + 3);
	memcpy(s, base, stem);
	s[stem] = '.';
	s[stem + 1] = want_s ? 's' : 'o';
	s[stem + 2] = 0;
	return s;
}

static int
assemble_file(const struct depopts *dep, const struct strvec *as_flags,
              const char *src, const char *out_obj)
{
	const char *as = find_as();
	struct strvec av = {0};
	sv_push(&av, as);
	sv_push(&av, dep->m32 ? "--32" : "--64");
	for (size_t k = 0; k < as_flags->n; k++)
		sv_push(&av, as_flags->v[k]);
	sv_push(&av, "-o");
	sv_push(&av, out_obj);
	sv_push(&av, src);
	av.v[av.n] = NULL;
	int rc = run_argv(av.v);
	free(av.v);
	if (rc != 0 && strcmp(out_obj, "/dev/null") != 0)
		unlink(out_obj);
	return rc;
}

static int
make_temp_file(char *tmpl, size_t tmplsz)
{
	const char *dir = getenv("TMPDIR");
	if (!dir || !*dir)
		dir = "/tmp";
	size_t dlen = strlen(dir);
	if (dir[dlen - 1] == '/')
		snprintf(tmpl, tmplsz, "%scproc-asm-XXXXXX", dir);
	else
		snprintf(tmpl, tmplsz, "%s/cproc-asm-XXXXXX", dir);
	int fd = mkstemp(tmpl);
	if (fd < 0)
		return -1;
	close(fd);
	return 0;
}

static int
copy_file_to(const char *src, const char *outpath)
{
	FILE *in = fopen(src, "rb");
	if (!in) {
		errmsg("cannot open '%s': %s", src, strerror(errno));
		return 1;
	}
	FILE *out = stdout;
	bool close_out = false;
	if (outpath && strcmp(outpath, "-") != 0) {
		out = fopen(outpath, "wb");
		if (!out) {
			errmsg("cannot open '%s': %s", outpath, strerror(errno));
			fclose(in);
			return 1;
		}
		close_out = true;
	}
	char buf[8192];
	size_t n;
	int rc = 0;
	while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
		if (fwrite(buf, 1, n, out) != n) {
			errmsg("write error on '%s'", outpath ? outpath : "stdout");
			rc = 1;
			break;
		}
	}
	if (ferror(in)) {
		errmsg("read error on '%s'", src);
		rc = 1;
	}
	fclose(in);
	if (close_out) {
		if (fclose(out) != 0 && rc == 0) {
			errmsg("write error on '%s'", outpath);
			rc = 1;
		}
	}
	return rc;
}

static void
format_first_error(const struct buf *errb, char *out, size_t outsz)
{
	if (!outsz)
		return;
	out[0] = 0;
	if (!errb->p || errb->len == 0)
		return;
	size_t max = outsz - 1;
	if (max > 400)
		max = 400;
	static const char *const keys[] = {
		"error:", "fatal", "assert", "Assertion", "Aborted", "invalid",
		"unsupported", "not supported", "not yet", "cproc-qbe:",
		"ssa ", "Segmentation", "Terminated", NULL
	};
	const char *p = errb->p, *end = errb->p + errb->len;
	const char *last = "", *lastend = "";
	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		const char *le = nl ? nl : end;
		const char *ls = p;
		if (le > ls && le[-1] == '\r')
			le--;
		bool match = false;
		for (int k = 0; keys[k]; k++) {
			size_t kl = strlen(keys[k]);
			for (const char *q = ls; q + kl <= le; q++) {
				if (memcmp(q, keys[k], kl) == 0) {
					match = true;
					break;
				}
			}
			if (match)
				break;
		}
		if (match) {
			size_t n = (size_t)(le - ls);
			if (n > max)
				n = max;
			size_t j = 0;
			for (size_t i = 0; i < n; i++)
				out[j++] = ls[i] == '\t' ? ' ' : ls[i];
			out[j] = 0;
			return;
		}
		last = ls;
		lastend = le;
		if (!nl)
			break;
		p = nl + 1;
	}
	if (lastend > last) {
		size_t n = (size_t)(lastend - last);
		if (n > max)
			n = max;
		size_t j = 0;
		for (size_t i = 0; i < n; i++)
			out[j++] = last[i] == '\t' ? ' ' : last[i];
		out[j] = 0;
	}
}

static const char *
find_out_obj(struct strvec *out, const char *fallback)
{
	const char *res = fallback;
	for (size_t k = 0; k + 1 < out->n; k++)
		if (strcmp(out->v[k], "-o") == 0)
			res = out->v[k + 1];
	return res;
}

static const char *
forced_lang_value(const char *val)
{
	if (starts_with(val, "assembler-with-cpp"))
		return "asmpp";
	if (starts_with(val, "assembler"))
		return "asm";
	if (strcmp(val, "c") == 0)
		return "c";
	if (strcmp(val, "cpp-output") == 0)
		return "cppout";
	if (strcmp(val, "none") == 0)
		return NULL;
	return "other";
}

static const char *
input_kind_for(const char *path, const char *forced)
{
	if (forced && *forced)
		return forced;
	if (ends_with(path, ".S"))
		return "asmpp";
	if (ends_with(path, ".s"))
		return "asm";
	if (ends_with(path, ".c"))
		return "c";
	if (ends_with(path, ".i"))
		return "cppout";
	return "other";
}

static int
is_asm_kind(const char *kind)
{
	return strcmp(kind, "asm") == 0 || strcmp(kind, "asmpp") == 0;
}

int
main(int argc, char **argv)
{
	init_root(argv[0]);
	bool realmode = false;
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "-m16") == 0)
			realmode = true;
	if (realmode) {
		setenv("QBE_CODE16", "1", 1);
		setenv("QBE_REGPARM3", "1", 1);
	} else {
		unsetenv("QBE_CODE16");
		unsetenv("QBE_REGPARM3");
	}
	setenv("QBE_NO_ENDBR", "1", 1);

	const char *cmodel = NULL;
	for (int i = 1; i < argc; i++)
		if (starts_with(argv[i], "-mcmodel="))
			cmodel = argv[i] + strlen("-mcmodel=");
	if (cmodel && strcmp(cmodel, "kernel") == 0)
		setenv("QBE_CMODEL_KERNEL", "1", 1);
	else
		unsetenv("QBE_CMODEL_KERNEL");

	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "--version") == 0) {
			printf("cproc-linux %s (x86_64-linux-gnu) [cproc + QBE]\n",
			       CPROC_VERSION);
			return 0;
		}
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "-dumpmachine") == 0) {
			puts("x86_64-linux-gnu");
			return 0;
		}
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "-dumpversion") == 0 ||
		    strcmp(argv[i], "-dumpfullversion") == 0) {
			puts("5.1.0");
			return 0;
		}
	for (int i = 1; i < argc; i++)
		if (starts_with(argv[i], "-print-file-name=")) {
			const char *name = argv[i] + strlen("-print-file-name=");
			char buf[4096];
			const char *p = configured_gcc_file(name, buf, sizeof buf);
			puts(p ? p : name);
			return 0;
		}

	{
		const char *fbenv = getenv("CPROC_FALLBACK");
		if (!fbenv || strcmp(fbenv, "1") != 0)
			goto skip_listed_fallback;
	}
	{
		char fbpath[4096];
		snprintf(fbpath, sizeof fbpath, "%s/tools/gcc-fallback.txt", rootdir);
		FILE *fb = fopen(fbpath, "r");
		if (fb) {
			struct strvec pats = {0};
			char line[1024];
			while (fgets(line, sizeof line, fb)) {
				char *e = line + strlen(line);
				while (e > line && (e[-1] == '\n' || e[-1] == '\r' ||
				                    e[-1] == ' ' || e[-1] == '\t'))
					*--e = 0;
				char *s = line;
				while (*s == ' ' || *s == '\t')
					s++;
				if (*s && *s != '#')
					sv_push(&pats, xstrdup(s));
			}
			fclose(fb);
			if (pats.n) {
				struct strvec pos = {0};
				for (int k = 1; k < argc; ) {
					const char *a = argv[k];
					if (in_list(a, arg_opts) && k + 1 < argc) {
						k += 2;
						continue;
					}
					if (a[0] != '-')
						sv_push(&pos, a);
					k++;
				}
				for (size_t pi = 0; pi < pos.n; pi++) {
					for (size_t fi = 0; fi < pats.n; fi++) {
						if (ends_with(pos.v[pi], pats.v[fi])) {
							int rc = run_argv(make_gcc_fallback_argv(argc, argv));
							const char *rec = getenv("CPROC_RECORD");
							if (rec) {
								const char *out_obj = "";
								for (int k = 1; k + 1 < argc; k++)
									if (strcmp(argv[k], "-o") == 0)
										out_obj = argv[k + 1];
								if (!append_record(rec,
								                   "gcc-fallback\t%s\t%s\t%s\tlisted\n",
								                   rc == 0 ? "ok" : "error",
								                   pos.v[pi], out_obj))
									return 1;
							}
							return rc;
						}
					}
				}
			}
		}
	}

skip_listed_fallback:
	struct strvec out = {0}, inputs = {0}, input_kinds = {0}, as_flags = {0};
	struct depopts dep = {0};
	const char *forced_lang = NULL;
	bool opt_c = false, opt_S = false, opt_E = false, opt_o = false;
	const char *out_name = NULL;
	bool dump_macros = false;
	for (int i = 1; i < argc; ) {
		const char *a = argv[i++];
		if (strcmp(a, "-") == 0) {
			sv_push(&inputs, a);
			sv_push(&input_kinds, input_kind_for(a, forced_lang));
			continue;
		}
		if (a[0] != '-') {
			sv_push(&inputs, a);
			sv_push(&input_kinds, input_kind_for(a, forced_lang));
			continue;
		}
		if (strlen(a) > 2 &&
		    (strncmp(a, "-I", 2) == 0 || strncmp(a, "-D", 2) == 0 ||
		     strncmp(a, "-U", 2) == 0 || strncmp(a, "-L", 2) == 0 ||
		     strncmp(a, "-l", 2) == 0)) {
			sv_push(&out, a);
			if (a[1] == 'I' || a[1] == 'D' || a[1] == 'U')
				sv_push(&dep.flags, a);
			continue;
		}
		if (strlen(a) > 2 &&
		    (strncmp(a, "-o", 2) == 0 || strncmp(a, "-x", 2) == 0)) {
			const char *val = a + 2;
			if (strncmp(a, "-o", 2) == 0) {
				opt_o = true;
				out_name = val;
			} else {
				forced_lang = forced_lang_value(val);
			}
			sv_push(&out, strncmp(a, "-o", 2) == 0 ? "-o" : "-x");
			sv_push(&out, val);
			if (strncmp(a, "-x", 2) == 0) {
				sv_push(&dep.flags, "-x");
				sv_push(&dep.flags, val);
			}
			continue;
		}
		if (strncmp(a, "-include", 8) == 0 && a[8] != 0) {
			sv_push(&out, "-include");
			sv_push(&out, a + 8);
			sv_push(&dep.flags, "-include");
			sv_push(&dep.flags, a + 8);
			continue;
		}
		if (strncmp(a, "-isystem", 8) == 0 && a[8] != 0) {
			sv_push(&out, "-isystem");
			sv_push(&out, a + 8);
			sv_push(&dep.flags, "-isystem");
			sv_push(&dep.flags, a + 8);
			continue;
		}
		if (strncmp(a, "-idirafter", 10) == 0 && a[10] != 0) {
			sv_push(&out, "-idirafter");
			sv_push(&out, a + 10);
			sv_push(&dep.flags, "-idirafter");
			sv_push(&dep.flags, a + 10);
			continue;
		}
		if (strncmp(a, "-iquote", 7) == 0 && a[7] != 0) {
			sv_push(&out, "-iquote");
			sv_push(&out, a + 7);
			sv_push(&dep.flags, "-iquote");
			sv_push(&dep.flags, a + 7);
			continue;
		}
		if (strncmp(a, "-MF", 3) == 0 && a[3] != 0) {
			free(dep.file);
			dep.file = xstrdup(a + 3);
			dep.auto_file = false;
			continue;
		}
		if (strncmp(a, "-MT", 3) == 0 && a[3] != 0) {
			dt_push(&dep.targets, a + 3, false);
			continue;
		}
		if (strncmp(a, "-MQ", 3) == 0 && a[3] != 0) {
			dt_push(&dep.targets, a + 3, true);
			continue;
		}
		if (in_list(a, arg_opts)) {
			if (i >= argc) {
				errmsg("missing argument to %s", a);
				return 2;
			}
			const char *val = argv[i++];
			if (strcmp(a, "-MF") == 0) {
				free(dep.file);
				dep.file = xstrdup(val);
				dep.auto_file = false;
				continue;
			}
			if (strcmp(a, "-MT") == 0 || strcmp(a, "-MQ") == 0) {
				dt_push(&dep.targets, val, strcmp(a, "-MQ") == 0);
				continue;
			}
			if (strcmp(a, "-imacros") == 0)
				continue;
			if (strcmp(a, "-L") == 0 || strcmp(a, "-l") == 0) {
				sv_push(&out, a);
				sv_push(&out, val);
				continue;
			}
			if (strcmp(a, "-x") == 0) {
				forced_lang = forced_lang_value(val);
				sv_push(&out, a);
				sv_push(&out, val);
				sv_push(&dep.flags, a);
				sv_push(&dep.flags, val);
				continue;
			}
			if (strcmp(a, "-o") == 0) {
				opt_o = true;
				out_name = val;
			}
			sv_push(&out, a);
			sv_push(&out, val);
			if (strcmp(a, "-o") != 0) {
				sv_push(&dep.flags, a);
				sv_push(&dep.flags, val);
			}
			continue;
		}
		if (strcmp(a, "-Wp") == 0 || strncmp(a, "-Wp,", 4) == 0) {
			char *copy = xstrdup(a);
			char *pieces[64];
			int np = 0;
			char *s = copy;
			pieces[np++] = s;
			for (char *p = s; *p; p++) {
				if (*p == ',') {
					*p = 0;
					if (np < 64)
						pieces[np++] = p + 1;
				}
			}
			int j = 1;
			while (j < np) {
				const char *p = pieces[j];
				if (strcmp(p, "-MMD") == 0 || strcmp(p, "-MD") == 0) {
					dep.system_headers = strcmp(p, "-MD") == 0;
					if (j + 1 < np && pieces[j + 1][0] != '-') {
						free(dep.file);
						dep.file = xstrdup(pieces[j + 1]);
						dep.auto_file = false;
						j += 2;
						continue;
					}
					dep.auto_file = true;
					free(dep.file);
					dep.file = NULL;
					j++;
					continue;
				} else if (strcmp(p, "-MP") == 0) {
					dep.phony = true;
				} else if (strcmp(p, "-MG") == 0) {
					dep.missing = true;
				} else if (strcmp(p, "-MF") == 0) {
					if (j + 1 < np) {
						free(dep.file);
						dep.file = xstrdup(pieces[j + 1]);
						dep.auto_file = false;
						j += 2;
						continue;
					}
				} else if (strcmp(p, "-MT") == 0 || strcmp(p, "-MQ") == 0) {
					if (j + 1 < np) {
						dt_push(&dep.targets, pieces[j + 1],
						        strcmp(p, "-MQ") == 0);
						j += 2;
						continue;
					}
				}
				j++;
			}
			free(copy);
			continue;
		}
		if (strncmp(a, "-Wa,", 4) == 0) {
			char *copy = xstrdup(a + 4);
			char *p = copy;
			while (p && *p) {
				char *comma = strchr(p, ',');
				if (comma)
					*comma = 0;
				if (*p)
					sv_push(&as_flags, xstrdup(p));
				p = comma ? comma + 1 : NULL;
			}
			free(copy);
			sv_push(&out, a);
			continue;
		}
		if (strncmp(a, "-Wl,", 4) == 0) {
			sv_push(&out, a);
			continue;
		}
		if (strncmp(a, "-std=", 5) == 0) {
			sv_push(&out, a);
			sv_push(&dep.flags, a);
			continue;
		}
		if (strcmp(a, "-C") == 0)
			continue;
		if (strcmp(a, "-c") == 0 || strcmp(a, "-S") == 0 ||
		    strcmp(a, "-E") == 0 || strcmp(a, "-P") == 0 ||
		    strcmp(a, "-nostdinc") == 0 || strcmp(a, "-nostdlib") == 0) {
			if (strcmp(a, "-c") == 0)
				opt_c = true;
			else if (strcmp(a, "-S") == 0)
				opt_S = true;
			else if (strcmp(a, "-E") == 0)
				opt_E = true;
			else if (strcmp(a, "-nostdinc") == 0)
				dep.nostdinc = true;
			sv_push(&out, a);
			continue;
		}
		if (strcmp(a, "-pthread") == 0)
			continue;
		if (strncmp(a, "-mcmodel=", 9) == 0) {
			const char *v = a + 9;
			if (strcmp(v, "kernel") == 0 || strcmp(v, "small") == 0)
				continue;
			errmsg("unsupported codegen flag %s", a);
			return 1;
		}
		if (realmode && strcmp(a, "-m16") == 0) {
			bool have_m32 = false;
			for (size_t k = 0; k < out.n; k++)
				if (strcmp(out.v[k], "-m32") == 0) {
					have_m32 = true;
					break;
				}
			if (!have_m32)
				sv_push(&out, "-m32");
			dep.m32 = true;
			continue;
		}
		if (realmode && strncmp(a, "-mregparm=", 10) == 0)
			continue;
		if (strncmp(a, "-march=", 7) == 0) {
			if (realmode && strcmp(a, "-march=i386") == 0)
				continue;
			errmsg("unsupported codegen flag %s", a);
			return 1;
		}
		if (strncmp(a, "-mtune=", 7) == 0)
			continue;
		if (strncmp(a, "-mpreferred-stack-boundary=", 27) == 0) {
			if (strcmp(a, "-mpreferred-stack-boundary=2") == 0 ||
			    strcmp(a, "-mpreferred-stack-boundary=3") == 0)
				continue;
			errmsg("unsupported codegen flag %s", a);
			return 1;
		}
		if (strncmp(a, "-mabi=", 6) == 0) {
			errmsg("unsupported codegen flag %s", a);
			return 1;
		}
		if (strcmp(a, "-m32") == 0) {
			dep.m32 = true;
			sv_push(&out, a);
			continue;
		}
		if (strcmp(a, "-m64") == 0) {
			dep.m32 = false;
			sv_push(&out, a);
			continue;
		}
		if (strcmp(a, "-mno-sse") == 0 ||
		    strcmp(a, "-funsigned-char") == 0 ||
		    strcmp(a, "-fsigned-char") == 0 ||
		    strcmp(a, "-fshort-wchar") == 0) {
			sv_push(&out, a);
			if (a[1] == 'f')
				sv_push(&dep.flags, a);
			continue;
		}
		if (in_list(a, ignore_fexact) || has_prefix_list(a, ignore_fprefix))
			continue;
		if (has_prefix_list(a, reject_fprefixes)) {
			errmsg("unsupported codegen flag %s", a);
			return 1;
		}
		if (strncmp(a, "-f", 2) == 0) {
			errmsg("unsupported -f flag %s", a);
			return 1;
		}
		if (in_list(a, strip_mflags))
			continue;
		if (has_prefix_list(a, reject_mflags_prefix)) {
			errmsg("unsupported codegen flag %s", a);
			return 1;
		}
		if (strncmp(a, "-m", 2) == 0) {
			errmsg("unsupported -m flag %s", a);
			return 1;
		}
		if (strcmp(a, "-M") == 0) {
			dep.system_headers = true;
			dep.dep_only = true;
			continue;
		}
		if (strcmp(a, "-MM") == 0) {
			dep.system_headers = false;
			dep.dep_only = true;
			continue;
		}
		if (strcmp(a, "-MG") == 0) {
			dep.missing = true;
			continue;
		}
		if (strcmp(a, "-dM") == 0) {
			dump_macros = true;
			continue;
		}
		if (strcmp(a, "-MMD") == 0 || strcmp(a, "-MD") == 0) {
			dep.system_headers = strcmp(a, "-MD") == 0;
			dep.dep_only = false;
			dep.auto_file = true;
			free(dep.file);
			dep.file = NULL;
			continue;
		}
		if (strcmp(a, "-MP") == 0) {
			dep.phony = true;
			continue;
		}
		if (has_prefix_list(a, strip_prefixes))
			continue;
		if (strcmp(a, "-v") == 0 || strcmp(a, "-s") == 0) {
			sv_push(&out, a);
			continue;
		}
		errmsg("unrecognized option '%s'", a);
		return 2;
	}

	/* Standalone preprocessor macro dump (-dM -E): use the built cpp
	 * with the configured baseline defines, never host GCC. */
	if (dump_macros) {
		const char *inp = inputs.n ? inputs.v[0] : NULL;
		return run_cpp_macro_dump(&dep, inp);
	}

	bool any_asm = false, any_non_asm = false;
	for (size_t k = 0; k < inputs.n; k++) {
		if (is_asm_kind(input_kinds.v[k]))
			any_asm = true;
		else
			any_non_asm = true;
	}
	if (any_asm && any_non_asm) {
		errmsg("cannot mix assembly and C inputs in one invocation");
		return 2;
	}

	if (any_asm) {
		if (inputs.n == 0) {
			errmsg("no input files");
			return 2;
		}
		if (opt_o && inputs.n > 1 && (opt_c || opt_S)) {
			errmsg("cannot specify -o with multiple input files");
			return 1;
		}
		if (dep.dep_only && !opt_c && !opt_S && !opt_E) {
			if (dep.dep_only && !dep.file && opt_o && out_name &&
			    strcmp(out_name, "-") != 0)
				dep.file = xstrdup(out_name);
			for (size_t k = 0; k < inputs.n; k++) {
				const char *src = inputs.v[k];
				int rc;
				if (strcmp(input_kinds.v[k], "asmpp") == 0)
					rc = dep_generate(&dep, src, NULL, false);
				else
					rc = write_simple_dep(&dep, src, NULL);
				if (rc != 0)
					return 1;
			}
			return 0;
		}
		if (!opt_c && !opt_S && !opt_E) {
			errmsg("assembly input requires -c, -S, or -E");
			return 1;
		}
		for (size_t k = 0; k < inputs.n; k++) {
			const char *src = inputs.v[k];
			const char *kind = input_kinds.v[k];
			bool pp = strcmp(kind, "asmpp") == 0;
			if (opt_E) {
				const char *dst = opt_o ? out_name : "-";
				int rc;
				if (pp)
					rc = preprocess_asm(&dep, src, dst);
				else
					rc = copy_file_to(src, dst);
				if (rc != 0)
					return rc;
				if (dep_generate(&dep, src, opt_o ? out_name : NULL,
				                 false) != 0)
					return 1;
				continue;
			}
			char *owned_out = opt_o ? NULL :
				default_asm_output(src, opt_S);
			const char *out = opt_o ? out_name : owned_out;
			if (opt_S && !pp) {
				int rc = copy_file_to(src, out);
				if (rc != 0) {
					free(owned_out);
					return rc;
				}
				if (write_simple_dep(&dep, src, out) != 0) {
					free(owned_out);
					return 1;
				}
				free(owned_out);
				continue;
			}
			if (opt_S) {
				int rc = preprocess_asm(&dep, src, out);
				if (rc != 0) {
					if (strcmp(out, "/dev/null") != 0)
						unlink(out);
					free(owned_out);
					return rc;
				}
				if (dep_generate(&dep, src, out, false) != 0) {
					free(owned_out);
					return 1;
				}
				free(owned_out);
				continue;
			}
			int rc;
			if (pp) {
				char tmpl[64];
				if (make_temp_file(tmpl, sizeof tmpl) < 0) {
					errmsg("cannot create temporary file: %s",
					       strerror(errno));
					free(owned_out);
					return 1;
				}
				rc = preprocess_asm(&dep, src, tmpl);
				if (rc == 0)
					rc = assemble_file(&dep, &as_flags, tmpl, out);
				unlink(tmpl);
				if (rc != 0) {
					if (strcmp(out, "/dev/null") != 0)
						unlink(out);
					free(owned_out);
					return rc;
				}
				if (dep_generate(&dep, src, out, false) != 0) {
					free(owned_out);
					return 1;
				}
			} else {
				rc = assemble_file(&dep, &as_flags, src, out);
				if (rc != 0) {
					free(owned_out);
					return rc;
				}
				if (write_simple_dep(&dep, src, out) != 0) {
					free(owned_out);
					return 1;
				}
			}
			free(owned_out);
		}
		return 0;
	}

	/* Standalone dependency mode (-M/-MM) for C sources. */
	if (dep.dep_only) {
		if (dep.dep_only && !dep.file && opt_o && out_name &&
		    strcmp(out_name, "-") != 0)
			dep.file = xstrdup(out_name);
		for (size_t k = 0; k < inputs.n; k++) {
			const char *inp = inputs.v[k];
			if (dep_generate(&dep, inp, NULL, true) != 0)
				return 1;
		}
		return 0;
	}

	sv_push(&out, "-D__cproc__=1");

	struct strvec cproc_args = {0};
	sv_push(&cproc_args, cproc_path);
	for (size_t k = 0; k < out.n; k++)
		sv_push(&cproc_args, out.v[k]);
	for (size_t k = 0; k < inputs.n; k++)
		sv_push(&cproc_args, inputs.v[k]);
	cproc_args.v[cproc_args.n] = NULL;

	const char *out_obj = find_out_obj(&out, NULL);

	bool has_c_input = false;
	for (size_t k = 0; k < inputs.n; k++) {
		const char *inp = inputs.v[k];
		if (strcmp(inp, "-") != 0 && strcmp(inp, "/dev/null") != 0 &&
		    (ends_with(inp, ".c") || ends_with(inp, ".i"))) {
			has_c_input = true;
			break;
		}
	}
	/* A C source may be compiled and linked in one invocation (e.g.
	 * Kbuild host-csingle): dependency generation must run there too. */
	bool real_c = has_c_input && !opt_E;
	const char *src = "";
	for (size_t k = 0; k < inputs.n; k++) {
		if (strcmp(inputs.v[k], "-") != 0 && strcmp(inputs.v[k], "/dev/null") != 0) {
			src = inputs.v[k];
			break;
		}
	}
	if (!src[0] && inputs.n)
		src = inputs.v[0];

	const char *fb = getenv("CPROC_FALLBACK");
	const char *rec = getenv("CPROC_RECORD");
	bool fallback = real_c && fb && strcmp(fb, "1") == 0;
	/* CPROC_RECORD alone requests per-file records without enabling the
	 * host-compiler fallback; the 7.4 verifier uses it that way. */
	bool recording = real_c && ((rec && *rec) || fallback);
	if (recording) {
		struct buf ob, eb;
		buf_init(&ob);
		buf_init(&eb);
		int rc = run_capture(cproc_args.v, &ob, &eb);
		char logbuf[4096];
		const char *logpath = rec && *rec ? rec : NULL;
		if (!logpath) {
			snprintf(logbuf, sizeof logbuf,
			         "%s/build/compile-results.tsv", rootdir);
			logpath = logbuf;
		}
		if (rc == 0) {
			if (eb.len)
				fwrite(eb.p, 1, eb.len, stderr);
			if (has_c_input && dep_generate(&dep, src, out_obj, true) != 0)
				return 1;
			if (!append_record(logpath, "cproc\tok\t%s\t%s\t\n", src,
			                   out_obj ? out_obj : ""))
				return 1;
			return 0;
		}
		char firsterr[512];
		format_first_error(&eb, firsterr, sizeof firsterr);
		if (!append_record(logpath, "cproc\terror\t%s\t%s\t%s\n", src,
		                   out_obj ? out_obj : "", firsterr))
			return 1;
		if (!fallback) {
			if (eb.len)
				fwrite(eb.p, 1, eb.len, stderr);
			if (firsterr[0])
				errmsg("cproc failed for %s (%s)", src, firsterr);
			else
				errmsg("cproc failed for %s", src);
			return rc;
		}
		if (firsterr[0])
			errmsg("warning: cproc failed for %s (%s); falling back to gcc",
			       src, firsterr);
		else
			errmsg("warning: cproc failed for %s; falling back to gcc",
			       src);
		int grc = run_argv(make_gcc_fallback_argv(argc, argv));
		if (!append_record(logpath, "gcc-fallback\t%s\t%s\t%s\t%s\n",
		                   grc == 0 ? "ok" : "error", src,
		                   out_obj ? out_obj : "", firsterr))
			return 1;
		return grc;
	}

	int rc = run_argv(cproc_args.v);
	if (rc == 0 && has_c_input && dep_generate(&dep, src, out_obj, true) != 0)
		return 1;
	return rc;
}
