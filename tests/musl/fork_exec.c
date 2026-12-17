/* musl userland test: fork, waitpid, exec. */
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "child") == 0) {
		printf("fork-exec child ok\n");
		return 0;
	}

	pid_t pid = fork();
	if (pid < 0)
		return 1;
	if (pid == 0) {
		execl(argv[0], argv[0], "child", (char *)0);
		_exit(127);
	}

	int status = 0;
	if (waitpid(pid, &status, 0) != pid)
		return 2;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return 3;

	printf("fork-exec ok\n");
	return 0;
}
