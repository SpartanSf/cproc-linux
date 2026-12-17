/* musl userland test: static thread-local storage.
 *
 * TLS relocations are not supported by the replacement assembler, so the
 * runner compiles this file with host as (MUSL_CC_AS).
 */
#include <pthread.h>
#include <stdio.h>

static __thread int tls_value = 5;

static void *
worker(void *arg)
{
	(void)arg;
	if (tls_value != 5)
		return (void *)1;
	tls_value = 9;
	return (void *)(long)tls_value;
}

int
main(void)
{
	pthread_t t;
	void *r = 0;

	tls_value = 6;
	if (pthread_create(&t, 0, worker, 0) != 0)
		return 1;
	if (pthread_join(t, &r) != 0)
		return 2;
	if (r != (void *)9)
		return 3;
	if (tls_value != 6)
		return 4;

	printf("tls ok\n");
	return 0;
}
