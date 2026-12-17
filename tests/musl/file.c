/* musl userland test: file I/O, stat, mkdir, errno. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int
main(void)
{
	char buf[8];
	umask(0);
	int fd = open("file.tmp", O_CREAT | O_TRUNC | O_RDWR, 0640);
	if (fd < 0)
		return 1;
	if (write(fd, "abcdef", 6) != 6)
		return 2;
	if (lseek(fd, 0, SEEK_SET) != 0)
		return 3;
	if (read(fd, buf, 6) != 6 || memcmp(buf, "abcdef", 6) != 0)
		return 4;
	if (close(fd) != 0)
		return 5;

	struct stat st;
	if (stat("file.tmp", &st) != 0)
		return 6;
	if (!S_ISREG(st.st_mode) || st.st_size != 6)
		return 7;
	if ((st.st_mode & 0777) != 0640)
		return 8;

	errno = 0;
	if (open("missing.tmp", O_RDONLY) != -1 || errno != ENOENT)
		return 9;

	if (mkdir("dir.tmp", 0755) != 0)
		return 10;
	if (stat("dir.tmp", &st) != 0 || !S_ISDIR(st.st_mode))
		return 11;
	if (rmdir("dir.tmp") != 0)
		return 12;

	if (unlink("file.tmp") != 0)
		return 13;
	errno = 0;
	if (stat("file.tmp", &st) != -1 || errno != ENOENT)
		return 14;

	printf("file ok\n");
	return 0;
}
