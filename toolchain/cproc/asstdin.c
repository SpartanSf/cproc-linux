/* Cproc-Linux patch: stdin-capable front-end for Cproc-Linux /bin/as.
 *
 * The cproc driver pipes assembler source on stdin and passes "-"
 * as the input file to its assemblecmd.  Cproc-Linux as(1) takes a file
 * argument only (and rejects "-"), so the driver's assemblecmd is
 * this wrapper (/bin/cproc-as), which slurps stdin to a temp file
 * when needed and forwards to /bin/as -64 (or -32 when the cproc
 * driver passes -m32, Cproc-Linux patch).  With a real filename it
 * is a transparent pass-through.
 *
 * usage: cproc-as [-o out] [file|-]
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

static int
opentemp(char *tmp, size_t len)
{
	unsigned long seed = (unsigned long)getpid() ^ (unsigned long)tmp;
	int fd;

	for (unsigned attempt = 0; attempt < 1024; attempt++) {
		unsigned long mix = seed + attempt * 2654435761UL;

		snprintf(tmp, len, "/tmp/cproc-as_%ld_%08lx.s",
		         (long)getpid(), mix & 0xffffffffUL);
		fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
		if (fd >= 0)
			return fd;
		if (errno != EEXIST)
			return -1;
	}
	errno = EEXIST;
	return -1;
}

int main(int argc, char **argv)
{
	const char *out = NULL;
	const char *in = NULL;
	/* Cproc-Linux patch: assembly mode, selected by the driver's -32/-64
	 * (appended on -m32/-m64; see driver.c case 'm').  Default -64
	 * preserves the historical x86_64-only behaviour. */
	const char *mode = "-64";
	char tmp[64];
	int use_tmp = 0;
	char *as_argv[8];
	pid_t pid;
	int status;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
			out = argv[++i];
		} else if (strncmp(argv[i], "-o", 2) == 0 && argv[i][2] != '\0') {
			out = argv[i] + 2;
		} else if (strcmp(argv[i], "-32") == 0) {
			mode = "-32";
		} else if (strcmp(argv[i], "-mriscv") == 0 ||
			   strcmp(argv[i], "--mriscv") == 0) {
			/* Cproc-Linux patch (stage S6): the cproc driver's
			 * -mriscv arm appends this to the assemble
			 * stage (driver.c case 'm'); forward it to
			 * /bin/as (as.c opt_riscv backend), mirroring
			 * how -32 is forwarded above. */
			mode = "-mriscv";
		} else if (argv[i][0] == '-' && argv[i][1] == '6' && argv[i][2] == '4') {
			mode = "-64";
		} else if (in == NULL) {
			in = argv[i];
		} else {
			fprintf(stderr, "cproc-as: multiple input files\n");
			return 1;
		}
	}

	if (in == NULL || strcmp(in, "-") == 0) {
		int fd;
		char buf[4096];
		ssize_t nr;

		fd = opentemp(tmp, sizeof(tmp));
		if (fd < 0) {
			fprintf(stderr, "cproc-as: cannot create temporary file\n");
			return 1;
		}
		for (;;) {
			nr = read(0, buf, sizeof(buf));
			if (nr < 0) {
				if (errno == EINTR)
					continue;
				fprintf(stderr, "cproc-as: read failed\n");
				close(fd);
				unlink(tmp);
				return 1;
			}
			if (nr == 0)
				break;
			ssize_t off = 0;

			while (off < nr) {
				ssize_t nw = write(fd, buf + off, (size_t)(nr - off));

				if (nw < 0) {
					if (errno == EINTR)
						continue;
					fprintf(stderr, "cproc-as: write failed\n");
					close(fd);
					unlink(tmp);
					return 1;
				}
				if (nw == 0) {
					fprintf(stderr, "cproc-as: write failed\n");
					close(fd);
					unlink(tmp);
					return 1;
				}
				off += nw;
			}
		}
		if (close(fd) < 0) {
			fprintf(stderr, "cproc-as: close failed\n");
			unlink(tmp);
			return 1;
		}
		in = tmp;
		use_tmp = 1;
	}

	int n = 0;

	as_argv[n++] = (char *)"as";
	as_argv[n++] = (char *)mode;
	if (out != NULL) {
		as_argv[n++] = (char *)"-o";
		as_argv[n++] = (char *)out;
	}
	as_argv[n++] = (char *)in;
	as_argv[n] = NULL;

	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "cproc-as: fork failed\n");
		if (use_tmp) unlink(tmp);
		return 1;
	}
	if (pid == 0) {
		execv("/bin/as", as_argv);
		fprintf(stderr, "cproc-as: cannot exec /bin/as\n");
		_exit(127);
	}
	for (;;) {
		pid_t w = waitpid(pid, &status, 0);

		if (w == pid)
			break;
		if (w < 0 && errno == EINTR)
			continue;
		fprintf(stderr, "cproc-as: waitpid failed\n");
		if (use_tmp)
			unlink(tmp);
		return 1;
	}
	if (use_tmp)
		unlink(tmp);
	if (!WIFEXITED(status))
		return 1;
	return WEXITSTATUS(status);
}
