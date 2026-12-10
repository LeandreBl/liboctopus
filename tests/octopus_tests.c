#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "octopus.h"

static int calls[256];
static int order[16];
static int norder;

static void count_event(octopus_t *poll, void *userdata)
{
	(void)poll;
	order[norder++] = (int)(long)userdata;
}

static void chain_event(octopus_t *poll, void *userdata)
{
	(void)userdata;
	order[norder++] = 99;
	assert(octopus_add_event(poll, count_event, (void *)7L) == 0);
}

static void count_fd(octopus_t *poll, int fd, void *userdata)
{
	char buf[64];

	(void)poll;
	(void)userdata;
	calls[fd]++;
	(void)!read(fd, buf, sizeof(buf));
}

static void delete_self(octopus_t *poll, int fd, void *userdata)
{
	(void)userdata;
	calls[fd]++;
	assert(octopus_monitor_delete(poll, fd) == 0);
}

static void delete_other(octopus_t *poll, int fd, void *userdata)
{
	calls[fd]++;
	assert(octopus_monitor_delete(poll, *(int *)userdata) == 0);
}

static void timer_cb(octopus_t *poll, int fd, void *userdata)
{
	int *fired = userdata;

	if (++*fired == 3)
		assert(octopus_del_delayed_event(poll, fd) == 0);
}

static void test_events(void)
{
	octopus_t poll;

	assert(octopus_create(&poll) == 0);
	/* No fd at all: used to fail with EINVAL. */
	assert(octopus_wait(&poll, 0) == 0);
	norder = 0;
	for (long i = 1; i <= 3; ++i)
		assert(octopus_add_event(&poll, count_event, (void *)i) == 0);
	assert(octopus_add_event(&poll, chain_event, NULL) == 0);
	assert(octopus_wait(&poll, -1) == 0);
	assert(norder == 4 && order[0] == 1 && order[1] == 2 && order[2] == 3
	       && order[3] == 99);
	/* The chained event is pending: wait(-1) must not block. */
	assert(octopus_wait(&poll, -1) == 0);
	assert(norder == 5 && order[4] == 7);
	assert(octopus_wait(&poll, 0) == 0);
	assert(norder == 5);
	/* Pending events are freed by destroy (ASan checks the leak). */
	assert(octopus_add_event(&poll, count_event, NULL) == 0);
	octopus_destroy(&poll);
}

static void test_monitor(void)
{
	octopus_t poll;
	int p[2];

	assert(octopus_create(&poll) == 0);
	assert(pipe(p) == 0);
	memset(calls, 0, sizeof(calls));
	assert(octopus_monitor_add(&poll, count_fd, NULL, -1,
				   OCTOPUS_EVENT_READ) == -1);
	assert(octopus_monitor_add(&poll, count_fd, NULL, 200,
				   OCTOPUS_EVENT_READ) == -1);
	assert(octopus_monitor_add(&poll, count_fd, NULL, p[0],
				   OCTOPUS_EVENT_READ) == 0);
	assert(octopus_monitor_add(&poll, count_fd, NULL, p[0],
				   OCTOPUS_EVENT_READ) == -1);
	assert(octopus_wait(&poll, 0) == 0 && calls[p[0]] == 0);
	assert(write(p[1], "x", 1) == 1);
	assert(octopus_wait(&poll, -1) == 0 && calls[p[0]] == 1);
	assert(octopus_wait(&poll, 0) == 0 && calls[p[0]] == 1);
	/* Hang-up is reported too (EPOLLIN|EPOLLHUP used to be ignored). */
	close(p[1]);
	assert(octopus_wait(&poll, -1) == 0 && calls[p[0]] == 2);
	assert(octopus_monitor_delete(&poll, p[0]) == 0);
	assert(octopus_monitor_delete(&poll, p[0]) == -1);
	assert(octopus_monitor_delete(&poll, 12345) == -1);
	assert(octopus_wait(&poll, 0) == 0 && calls[p[0]] == 2);
	close(p[0]);
	octopus_destroy(&poll);
}

static void test_delete_from_callback(void)
{
	octopus_t poll;
	int a[2];
	int b[2];

	assert(octopus_create(&poll) == 0);
	assert(pipe(a) == 0 && pipe(b) == 0);
	memset(calls, 0, sizeof(calls));
	/* Used to deadlock: callbacks ran under a non-recursive mutex. */
	assert(octopus_monitor_add(&poll, delete_self, NULL, a[0],
				   OCTOPUS_EVENT_READ) == 0);
	assert(write(a[1], "x", 1) == 1);
	assert(octopus_wait(&poll, -1) == 0 && calls[a[0]] == 1);
	assert(octopus_wait(&poll, 0) == 0 && calls[a[0]] == 1);

	/* Both ready: whichever runs first deletes the other one. */
	assert(octopus_monitor_add(&poll, delete_other, &b[0], a[0],
				   OCTOPUS_EVENT_READ) == 0);
	assert(octopus_monitor_add(&poll, delete_other, &a[0], b[0],
				   OCTOPUS_EVENT_READ) == 0);
	assert(write(a[1], "x", 1) == 1 && write(b[1], "x", 1) == 1);
	assert(octopus_wait(&poll, -1) == 0);
	assert(calls[a[0]] - 1 + calls[b[0]] == 1);
	for (int i = 0; i < 2; ++i) {
		close(a[i]);
		close(b[i]);
	}
	octopus_destroy(&poll);
}

static void test_many_fds(void)
{
	octopus_t poll;
	int p[100][2];

	assert(octopus_create(&poll) == 0);
	memset(calls, 0, sizeof(calls));
	for (int i = 0; i < 100; ++i) {
		assert(pipe(p[i]) == 0);
		assert(octopus_monitor_add(&poll, count_fd, NULL, p[i][0],
					   OCTOPUS_EVENT_READ) == 0);
		assert(write(p[i][1], "x", 1) == 1);
	}
	/* More ready fds than one epoll_wait returns: two waits. */
	assert(octopus_wait(&poll, -1) == 0);
	assert(octopus_wait(&poll, 0) == 0);
	for (int i = 0; i < 100; ++i) {
		assert(calls[p[i][0]] == 1);
		close(p[i][0]);
		close(p[i][1]);
	}
	octopus_destroy(&poll);
}

static void test_delayed(void)
{
	octopus_t poll;
	struct itimerspec periodic = {{0, 5000000}, {0, 5000000}};
	struct itimerspec far = {{0, 0}, {100, 0}};
	int fired = 0;
	int unused = 0;
	int fd;

	assert(octopus_create(&poll) == 0);
	fd = octopus_add_delayed_event(&poll, timer_cb, &fired, &periodic);
	assert(fd >= 0);
	while (fired < 3)
		assert(octopus_wait(&poll, 1000) == 0);
	/* Deleted (and closed) by its own callback on the third run. */
	assert(octopus_del_delayed_event(&poll, fd) == -1);
	assert(octopus_wait(&poll, 20) == 0 && fired == 3);

	fd = octopus_add_delayed_event(&poll, timer_cb, &unused, &far);
	assert(fd >= 0);
	assert(octopus_del_delayed_event(&poll, fd) == 0);
	assert(octopus_wait(&poll, 0) == 0 && unused == 0);
	/* Left to destroy, which closes it. */
	assert(octopus_add_delayed_event(&poll, timer_cb, &unused, &far) >= 0);
	octopus_destroy(&poll);
}

static void signal_cb(octopus_t *poll, const struct signalfd_siginfo *info,
		      void *userdata)
{
	(void)poll;
	*(int *)userdata = (int)info->ssi_signo;
}

static void test_signal(void)
{
	octopus_t poll;
	sigset_t mask;
	int signo = 0;
	int fd;

	assert(octopus_create(&poll) == 0);
	sigemptyset(&mask);
	sigaddset(&mask, SIGUSR1);
	fd = octopus_add_signal(&poll, signal_cb, &signo, &mask);
	assert(fd >= 0);
	assert(raise(SIGUSR1) == 0);
	assert(octopus_wait(&poll, 1000) == 0 && signo == SIGUSR1);
	assert(octopus_monitor_delete(&poll, fd) == 0);
	octopus_destroy(&poll);
}

static void process_cb(octopus_t *poll, int fd, void *userdata)
{
	siginfo_t info;

	(void)poll;
	assert(waitid(P_PIDFD, (id_t)fd, &info, WEXITED) == 0);
	*(int *)userdata = info.si_status;
}

static void test_process(void)
{
	octopus_t poll;
	int status = -1;
	pid_t pid;
	int fd;

	assert(octopus_create(&poll) == 0);
	pid = fork();
	assert(pid >= 0);
	if (pid == 0)
		_exit(42);
	fd = octopus_add_process(&poll, process_cb, &status, pid);
	assert(fd >= 0);
	while (status == -1)
		assert(octopus_wait(&poll, 1000) == 0);
	assert(status == 42);
	/* Deleted (and closed) once the process is done. */
	assert(octopus_monitor_delete(&poll, fd) == -1);
	octopus_destroy(&poll);
}

static void watch_cb(octopus_t *poll, const struct inotify_event *event,
		     void *userdata)
{
	(void)poll;
	if ((event->mask & IN_CREATE) && strcmp(event->name, "new") == 0)
		++*(int *)userdata;
}

static void test_files(void)
{
	octopus_t poll;
	char dir[] = "/tmp/octopus_tests_XXXXXX";
	char path[64];
	int created = 0;
	int file;
	int wd;

	assert(mkdtemp(dir) != NULL);
	snprintf(path, sizeof(path), "%s/file", dir);
	file = open(path, O_RDWR | O_CREAT, 0600);
	assert(file >= 0);
	assert(octopus_create(&poll) == 0);
	memset(calls, 0, sizeof(calls));

	/* epoll refuses regular files: inotify reports their changes. */
	assert(octopus_monitor_add(&poll, count_fd, NULL, file,
				   OCTOPUS_EVENT_READ) == 0);
	assert(octopus_wait(&poll, 0) == 0 && calls[file] == 0);
	assert(write(file, "x", 1) == 1);
	assert(octopus_wait(&poll, 1000) == 0 && calls[file] == 1);
	/* Reading it (count_fd does) is not a change. */
	assert(octopus_wait(&poll, 0) == 0 && calls[file] == 1);
	/* Same inode twice: refused. */
	assert(octopus_add_watch(&poll, watch_cb, &created, path, IN_MODIFY)
	       == -1);

	wd = octopus_add_watch(&poll, watch_cb, &created, dir, IN_CREATE);
	assert(wd > 0);
	snprintf(path, sizeof(path), "%s/new", dir);
	close(open(path, O_WRONLY | O_CREAT, 0600));
	assert(octopus_wait(&poll, 1000) == 0 && created == 1);
	assert(octopus_del_watch(&poll, wd) == 0);
	assert(octopus_del_watch(&poll, wd) == -1);
	unlink(path);
	assert(octopus_wait(&poll, 0) == 0 && created == 1);

	assert(octopus_monitor_delete(&poll, file) == 0);
	assert(write(file, "x", 1) == 1);
	assert(octopus_wait(&poll, 0) == 0 && calls[file] == 1);
	close(file);
	snprintf(path, sizeof(path), "%s/file", dir);
	unlink(path);
	rmdir(dir);
	octopus_destroy(&poll);
}

static void *add_later(void *poll)
{
	usleep(20000);
	assert(octopus_add_event(poll, count_event, (void *)5L) == 0);
	return NULL;
}

static void test_thread_wakeup(void)
{
	octopus_t poll;
	pthread_t thread;

	assert(octopus_create(&poll) == 0);
	norder = 0;
	assert(pthread_create(&thread, NULL, add_later, &poll) == 0);
	/* Blocks until the other thread's event wakes it up. */
	assert(octopus_wait(&poll, -1) == 0);
	assert(norder == 1 && order[0] == 5);
	pthread_join(thread, NULL);
	octopus_destroy(&poll);
}

int main(void)
{
	test_events();
	test_monitor();
	test_delete_from_callback();
	test_many_fds();
	test_delayed();
	test_signal();
	test_process();
	test_files();
	test_thread_wakeup();
	printf("liboctopus: all tests passed\n");
	return 0;
}
