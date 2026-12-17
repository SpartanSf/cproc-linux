/* musl userland test: pthreads and a mutex. */
#include <pthread.h>
#include <stdio.h>

static pthread_mutex_t lock;
static int counter;

static void *
worker(void *arg)
{
	(void)arg;
	for (int i = 0; i < 10000; i++) {
		if (pthread_mutex_lock(&lock) != 0)
			return (void *)1;
		counter++;
		if (pthread_mutex_unlock(&lock) != 0)
			return (void *)2;
	}
	return (void *)0;
}

int
main(void)
{
	pthread_t a, b;
	void *ra = 0, *rb = 0;

	if (pthread_mutex_init(&lock, 0) != 0)
		return 1;
	if (pthread_create(&a, 0, worker, 0) != 0)
		return 2;
	if (pthread_create(&b, 0, worker, 0) != 0)
		return 3;
	if (pthread_join(a, &ra) != 0 || pthread_join(b, &rb) != 0)
		return 4;
	if (ra != 0 || rb != 0)
		return 5;
	if (counter != 20000)
		return 6;
	if (pthread_mutex_destroy(&lock) != 0)
		return 7;

	printf("pthread ok\n");
	return 0;
}
