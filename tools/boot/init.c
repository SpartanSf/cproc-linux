/* cproc-linux boot smoke-test init (PID 1).
 *
 * Runs a small set of userspace sanity checks that exercise the kernel
 * paths a C program needs: console output, /proc, tmpfs, mmap, fork,
 * execve, pipes, timers (vDSO/syscall) and file I/O.
 *
 * Prints CPROC_BOOT: lines to the serial console and exits QEMU through
 * the isa-debug-exit device (iobase 0xf4) so the harness gets a status.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/io.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;
static int outfd = 1;

static void
say(const char *fmt, ...)
{
	va_list ap;
	char buf[1024];
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n > sizeof buf - 1)
		n = sizeof buf - 1;
	(void)!write(outfd, buf, n);
}

static void
check(const char *name, int ok)
{
	say("CPROC_BOOT: %-28s %s\n", name, ok ? "ok" : "FAIL");
	if (!ok)
		failures++;
}

static void
child_exit(int code)
{
	_exit(code);
}

int
main(void)
{
	int fd, status, pipefd[2];
	char buf[256];
	ssize_t n;
	void *p;
	struct utsname u;
	struct timespec ts;
	pid_t pid;
	mode_t old;

	fd = open("/dev/console", O_RDWR | O_NOCTTY);
	if (fd < 0)
		fd = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
	if (fd >= 0) {
		if (fd != 0)
			dup2(fd, 0);
		dup2(fd, 1);
		dup2(fd, 2);
		outfd = 1;
	}
	setsid();
	setvbuf(stdout, NULL, _IONBF, 0);

	say("CPROC_BOOT: init start pid=%d\n", (int)getpid());

	check("getpid", getpid() == 1);

	if (mount("proc", "/proc", "proc", 0, NULL) == 0 ||
	    errno == EBUSY)
		check("mount /proc", 1);
	else
		check("mount /proc", 0);

	if (mount("sysfs", "/sys", "sysfs", 0, NULL) == 0 ||
	    errno == EBUSY)
		check("mount /sys", 1);
	else
		check("mount /sys", 0);

	fd = open("/proc/version", O_RDONLY);
	n = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
	if (fd >= 0)
		close(fd);
	if (n > 0)
		buf[n] = 0;
	check("read /proc/version",
	      n > 0 && strstr(buf, "Linux version") != NULL);
	if (n > 0) {
		char *nl = strchr(buf, '\n');
		if (nl)
			*nl = 0;
		say("CPROC_BOOT: kernel: %s\n", buf);
	}

	check("uname", uname(&u) == 0 &&
	      strcmp(u.sysname, "Linux") == 0 &&
	      strcmp(u.machine, "x86_64") == 0);
	say("CPROC_BOOT: uname: %s %s %s\n", u.sysname, u.release, u.machine);

	p = malloc(1 << 20);
	check("malloc 1MiB", p != NULL);
	if (p) {
		memset(p, 0x5a, 1 << 20);
		check("malloc pattern", ((unsigned char *)p)[0] == 0x5a &&
		      ((unsigned char *)p)[(1 << 20) - 1] == 0x5a);
		free(p);
	}

	p = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE,
	         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	check("mmap anon", p != MAP_FAILED);
	if (p != MAP_FAILED) {
		*(volatile int *)p = 1234;
		check("mmap write", *(volatile int *)p == 1234);
		munmap(p, 1 << 16);
	}

	check("clock_gettime", clock_gettime(CLOCK_MONOTONIC, &ts) == 0 &&
	      ts.tv_sec >= 0);

	fd = open("/dev/null", O_WRONLY);
	check("open /dev/null", fd >= 0);
	if (fd >= 0) {
		check("write /dev/null", write(fd, "x", 1) == 1);
		close(fd);
	}

	check("mount /tmp", mount("tmpfs", "/tmp", "tmpfs", 0, NULL) == 0);
	/* tmpfs root is mode 1777 only when requested; make /tmp writable */
	chmod("/tmp", 01777);
	old = umask(0);
	fd = open("/tmp/hello.txt", O_CREAT | O_TRUNC | O_RDWR, 0644);
	umask(old);
	check("create /tmp/hello.txt", fd >= 0);
	if (fd >= 0) {
		check("write file", write(fd, "hello", 5) == 5);
		lseek(fd, 0, SEEK_SET);
		n = read(fd, buf, sizeof buf);
		check("read file", n == 5 && memcmp(buf, "hello", 5) == 0);
		close(fd);
	}

	pipefd[0] = pipefd[1] = -1;
	check("pipe", pipe(pipefd) == 0);
	{
		int ok = pipefd[0] >= 0 && pipefd[1] >= 0;
		if (ok) {
			ok = write(pipefd[1], "ping", 4) == 4;
			n = read(pipefd[0], buf, sizeof buf);
			ok = ok && n == 4 && memcmp(buf, "ping", 4) == 0;
			close(pipefd[0]);
			close(pipefd[1]);
		}
		check("pipe roundtrip", ok);
	}

	pid = fork();
	if (pid == 0)
		child_exit(42);
	check("fork", pid > 0);
	if (pid > 0) {
		status = 0;
		check("waitpid", waitpid(pid, &status, 0) == pid &&
		      WIFEXITED(status) && WEXITSTATUS(status) == 42);
	}

	pid = fork();
	if (pid == 0) {
		char *argv[] = {"/bin/hello", NULL};
		char *envp[] = {"PATH=/", NULL};
		execve("/bin/hello", argv, envp);
		_exit(127);
	}
	check("fork for exec", pid > 0);
	if (pid > 0) {
		status = 0;
		check("execve /bin/hello",
		      waitpid(pid, &status, 0) == pid &&
		      WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}

	say("CPROC_BOOT: RESULT %s\n", failures ? "FAIL" : "OK");

	/* Deterministic QEMU exit: isa-debug-exit at 0xf4, value 0x10
	 * => host exit status 33. */
	if (iopl(3) == 0) {
		outl(0x10, 0xf4);
		/* if the device is missing, fall through */
	}
	sync();
	reboot(RB_POWER_OFF);
	for (;;)
		pause();
	return 0;
}
