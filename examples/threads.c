/*
 * Threads around one loop:
 * - worker threads compute and hand their results to the loop with
 *   octopus_add_event, which wakes it up;
 * - a feeder thread streams data into a pipe read by a slow callback;
 * - an admin thread removes that stream while its callback may be running,
 *   then frees its state at once: octopus_monitor_delete from another
 *   thread waits for the running callback.
 *
 *   ./threads
 */
#include <octopus.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define WORKERS 4

struct result {
	int worker;
	long primes;
};

struct stream {
	int fd[2];
	size_t received; /* only touched by the callback */
	atomic_bool stop;
};

static octopus_t loop;
static atomic_int pending = WORKERS + 1; /* workers + the stream */

static void print_result(octopus_t *poll, void *userdata)
{
	struct result *result = userdata;

	(void)poll;
	printf("worker %d: %ld primes\n", result->worker, result->primes);
	free(result);
	pending--;
}

static void *worker(void *arg)
{
	struct result *result = malloc(sizeof(*result));
	long limit = 200000 * (1 + (long)arg);

	result->worker = (int)(long)arg;
	result->primes = 0;
	for (long n = 2; n < limit; ++n) {
		long d = 2;

		while (d * d <= n && n % d)
			++d;
		result->primes += d * d > n;
	}
	/* Thread-safe, wakes the loop if it is blocked in octopus_wait. */
	octopus_add_event(&loop, print_result, result);
	return NULL;
}

static void on_data(octopus_t *poll, int fd, uint32_t events, void *userdata)
{
	struct stream *stream = userdata;
	char buf[256];
	ssize_t len;

	(void)poll;
	(void)events;
	len = read(fd, buf, sizeof(buf));
	if (len > 0)
		stream->received += (size_t)len;
	usleep(20000); /* a slow callback: parsing, a database... */
}

static void *feeder(void *arg)
{
	struct stream *stream = arg;

	while (!stream->stop) {
		if (write(stream->fd[1], "tick", 4) != 4)
			break;
		usleep(10000);
	}
	return NULL;
}

static void *admin(void *arg)
{
	struct stream *stream = arg;
	pthread_t feeding;

	pthread_create(&feeding, NULL, feeder, stream);
	usleep(300000);
	/* Returns once on_data is not running and won't run again... */
	octopus_monitor_delete(&loop, stream->fd[0]);
	printf("stream removed after %zu bytes\n", stream->received);
	stream->stop = true;
	pthread_join(feeding, NULL);
	close(stream->fd[0]);
	close(stream->fd[1]);
	/* ...so its userdata can be freed right away. */
	free(stream);
	pending--;
	return NULL;
}

int main(void)
{
	pthread_t threads[WORKERS + 1];
	struct stream *stream = calloc(1, sizeof(*stream));

	if (stream == NULL || pipe(stream->fd) == -1
	    || octopus_create(&loop) == -1)
		return 1;
	octopus_monitor_add(&loop, on_data, stream, stream->fd[0],
			    OCTOPUS_EVENT_READ);
	for (long i = 0; i < WORKERS; ++i)
		pthread_create(&threads[i], NULL, worker, (void *)i);
	pthread_create(&threads[WORKERS], NULL, admin, stream);
	/* The timeout only lets the loop see the admin's pending-- in time. */
	while (pending > 0)
		if (octopus_wait(&loop, 100) == -1)
			break;
	for (int i = 0; i <= WORKERS; ++i)
		pthread_join(threads[i], NULL);
	octopus_destroy(&loop);
	return 0;
}
