#include <criterion/criterion.h>
#include <errno.h>
#include <stdatomic.h>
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
static uint32_t last_events[256];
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
	cr_assert(octopus_add_event(poll, count_event, (void *)7L) == 0);
}

static void count_fd(octopus_t *poll, int fd, uint32_t events,
			void *userdata)
{
	char buf[64];

	(void)poll;
	(void)userdata;
	calls[fd]++;
	last_events[fd] = events;
	(void)!read(fd, buf, sizeof(buf));
}

static void delete_self(octopus_t *poll, int fd, uint32_t events,
			void *userdata)
{
	(void)events;
	(void)userdata;
	calls[fd]++;
	cr_assert(octopus_monitor_delete(poll, fd) == 0);
}

static void delete_other(octopus_t *poll, int fd, uint32_t events,
			void *userdata)
{
	(void)events;
	calls[fd]++;
	cr_assert(octopus_monitor_delete(poll, *(int *)userdata) == 0);
}

static void timer_cb(octopus_t *poll, int fd, uint32_t events,
			void *userdata)
{
	cr_assert(events == OCTOPUS_EVENT_READ);
	int *fired = userdata;

	if (++*fired == 3)
		cr_assert(octopus_del_delayed_event(poll, fd) == 0);
}

Test(octopus, events)
{
	octopus_t poll;

	cr_assert(octopus_create(&poll) == 0);
	/* No fd at all: used to fail with EINVAL. */
	cr_assert(octopus_wait(&poll, 0) == 0);
	norder = 0;
	for (long i = 1; i <= 3; ++i)
		cr_assert(octopus_add_event(&poll, count_event, (void *)i) == 0);
	cr_assert(octopus_add_event(&poll, chain_event, NULL) == 0);
	cr_assert(octopus_wait(&poll, -1) == 0);
	cr_assert(norder == 4 && order[0] == 1 && order[1] == 2 && order[2] == 3
	       && order[3] == 99);
	/* The chained event is pending: wait(-1) must not block. */
	cr_assert(octopus_wait(&poll, -1) == 0);
	cr_assert(norder == 5 && order[4] == 7);
	cr_assert(octopus_wait(&poll, 0) == 0);
	cr_assert(norder == 5);
	/* Pending events are freed by destroy (ASan checks the leak). */
	cr_assert(octopus_add_event(&poll, count_event, NULL) == 0);
	octopus_destroy(&poll);
}

Test(octopus, monitor)
{
	octopus_t poll;
	int p[2];

	cr_assert(octopus_create(&poll) == 0);
	cr_assert(pipe(p) == 0);
	memset(calls, 0, sizeof(calls));
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, -1,
				   OCTOPUS_EVENT_READ) == -1);
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, 200,
				   OCTOPUS_EVENT_READ) == -1);
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, p[0],
				   OCTOPUS_EVENT_READ) == 0);
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, p[0],
				   OCTOPUS_EVENT_READ) == -1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[p[0]] == 0);
	cr_assert(write(p[1], "x", 1) == 1);
	cr_assert(octopus_wait(&poll, -1) == 0 && calls[p[0]] == 1);
	cr_assert(last_events[p[0]] == OCTOPUS_EVENT_READ);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[p[0]] == 1);
	/* Hang-up is reported too (EPOLLIN|EPOLLHUP used to be ignored). */
	close(p[1]);
	cr_assert(octopus_wait(&poll, -1) == 0 && calls[p[0]] == 2);
	cr_assert(last_events[p[0]] & OCTOPUS_EVENT_HANGUP);
	cr_assert(octopus_monitor_delete(&poll, p[0]) == 0);
	cr_assert(octopus_monitor_delete(&poll, p[0]) == -1);
	cr_assert(octopus_monitor_delete(&poll, 12345) == -1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[p[0]] == 2);
	close(p[0]);
	octopus_destroy(&poll);
}

Test(octopus, delete_from_callback)
{
	octopus_t poll;
	int a[2];
	int b[2];

	cr_assert(octopus_create(&poll) == 0);
	cr_assert(pipe(a) == 0 && pipe(b) == 0);
	memset(calls, 0, sizeof(calls));
	/* Used to deadlock: callbacks ran under a non-recursive mutex. */
	cr_assert(octopus_monitor_add(&poll, delete_self, NULL, a[0],
				   OCTOPUS_EVENT_READ) == 0);
	cr_assert(write(a[1], "x", 1) == 1);
	cr_assert(octopus_wait(&poll, -1) == 0 && calls[a[0]] == 1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[a[0]] == 1);

	/* Both ready: whichever runs first deletes the other one. */
	cr_assert(octopus_monitor_add(&poll, delete_other, &b[0], a[0],
				   OCTOPUS_EVENT_READ) == 0);
	cr_assert(octopus_monitor_add(&poll, delete_other, &a[0], b[0],
				   OCTOPUS_EVENT_READ) == 0);
	cr_assert(write(a[1], "x", 1) == 1 && write(b[1], "x", 1) == 1);
	cr_assert(octopus_wait(&poll, -1) == 0);
	cr_assert(calls[a[0]] - 1 + calls[b[0]] == 1);
	for (int i = 0; i < 2; ++i) {
		close(a[i]);
		close(b[i]);
	}
	octopus_destroy(&poll);
}

Test(octopus, many_fds)
{
	octopus_t poll;
	int p[100][2];

	cr_assert(octopus_create(&poll) == 0);
	memset(calls, 0, sizeof(calls));
	for (int i = 0; i < 100; ++i) {
		cr_assert(pipe(p[i]) == 0);
		cr_assert(octopus_monitor_add(&poll, count_fd, NULL, p[i][0],
					   OCTOPUS_EVENT_READ) == 0);
		cr_assert(write(p[i][1], "x", 1) == 1);
	}
	/* More ready fds than one epoll_wait returns: two waits. */
	cr_assert(octopus_wait(&poll, -1) == 0);
	cr_assert(octopus_wait(&poll, 0) == 0);
	for (int i = 0; i < 100; ++i) {
		cr_assert(calls[p[i][0]] == 1);
		close(p[i][0]);
		close(p[i][1]);
	}
	octopus_destroy(&poll);
}

Test(octopus, delayed)
{
	octopus_t poll;
	struct itimerspec periodic = {{0, 5000000}, {0, 5000000}};
	struct itimerspec far = {{0, 0}, {100, 0}};
	int fired = 0;
	int unused = 0;
	int fd;

	cr_assert(octopus_create(&poll) == 0);
	fd = octopus_add_delayed_event(&poll, timer_cb, &fired, &periodic);
	cr_assert(fd >= 0);
	while (fired < 3)
		cr_assert(octopus_wait(&poll, 1000) == 0);
	/* Deleted (and closed) by its own callback on the third run. */
	cr_assert(octopus_del_delayed_event(&poll, fd) == -1);
	cr_assert(octopus_wait(&poll, 20) == 0 && fired == 3);

	fd = octopus_add_delayed_event(&poll, timer_cb, &unused, &far);
	cr_assert(fd >= 0);
	cr_assert(octopus_del_delayed_event(&poll, fd) == 0);
	cr_assert(octopus_wait(&poll, 0) == 0 && unused == 0);
	/* Left to destroy, which closes it. */
	cr_assert(octopus_add_delayed_event(&poll, timer_cb, &unused, &far) >= 0);
	octopus_destroy(&poll);
}

static void signal_cb(octopus_t *poll, const struct signalfd_siginfo *info,
		      void *userdata)
{
	(void)poll;
	*(int *)userdata = (int)info->ssi_signo;
}

Test(octopus, signal)
{
	octopus_t poll;
	sigset_t mask;
	int signo = 0;
	int fd;

	cr_assert(octopus_create(&poll) == 0);
	sigemptyset(&mask);
	sigaddset(&mask, SIGUSR1);
	fd = octopus_add_signal(&poll, signal_cb, &signo, &mask);
	cr_assert(fd >= 0);
	cr_assert(raise(SIGUSR1) == 0);
	cr_assert(octopus_wait(&poll, 1000) == 0 && signo == SIGUSR1);
	cr_assert(octopus_monitor_delete(&poll, fd) == 0);
	octopus_destroy(&poll);
}

static void process_cb(octopus_t *poll, int fd, uint32_t events,
			void *userdata)
{
	(void)events;
	siginfo_t info;

	(void)poll;
	cr_assert(waitid(P_PIDFD, (id_t)fd, &info, WEXITED) == 0);
	*(int *)userdata = info.si_status;
}

Test(octopus, process)
{
	octopus_t poll;
	int status = -1;
	pid_t pid;
	int fd;

	cr_assert(octopus_create(&poll) == 0);
	pid = fork();
	cr_assert(pid >= 0);
	if (pid == 0)
		_exit(42);
	fd = octopus_add_process(&poll, process_cb, &status, pid);
	cr_assert(fd >= 0);
	while (status == -1)
		cr_assert(octopus_wait(&poll, 1000) == 0);
	cr_assert(status == 42);
	/* Deleted (and closed) once the process is done. */
	cr_assert(octopus_monitor_delete(&poll, fd) == -1);
	octopus_destroy(&poll);
}

static void watch_cb(octopus_t *poll, const struct inotify_event *event,
		     void *userdata)
{
	(void)poll;
	if ((event->mask & OCTOPUS_FILE_CREATE)
	    && strcmp(event->name, "new") == 0)
		++*(int *)userdata;
}

Test(octopus, files)
{
	octopus_t poll;
	char dir[] = "/tmp/octopus_tests_XXXXXX";
	char path[64];
	int created = 0;
	int file;
	int wd;

	cr_assert(mkdtemp(dir) != NULL);
	snprintf(path, sizeof(path), "%s/file", dir);
	file = open(path, O_RDWR | O_CREAT, 0600);
	cr_assert(file >= 0);
	cr_assert(octopus_create(&poll) == 0);
	memset(calls, 0, sizeof(calls));

	/* epoll refuses regular files: inotify reports their changes. */
	/* The default for a file: OCTOPUS_FILE_CHANGES. */
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, file,
				      OCTOPUS_EVENT_DEFAULT) == 0);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[file] == 0);
	cr_assert(write(file, "x", 1) == 1);
	cr_assert(octopus_wait(&poll, 1000) == 0 && calls[file] == 1);
	cr_assert(last_events[file] == OCTOPUS_FILE_MODIFY);
	/* Reading it (count_fd does) is not a change. */
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[file] == 1);
	/* Same inode twice: refused. */
	cr_assert(octopus_add_watch(&poll, watch_cb, &created, path,
				    OCTOPUS_FILE_MODIFY) == -1);

	wd = octopus_add_watch(&poll, watch_cb, &created, dir,
			       OCTOPUS_FILE_CREATE | OCTOPUS_FILE_ONLYDIR);
	cr_assert(wd > 0);
	snprintf(path, sizeof(path), "%s/new", dir);
	close(open(path, O_WRONLY | O_CREAT, 0600));
	cr_assert(octopus_wait(&poll, 1000) == 0 && created == 1);
	cr_assert(octopus_del_watch(&poll, wd) == 0);
	cr_assert(octopus_del_watch(&poll, wd) == -1);
	unlink(path);
	cr_assert(octopus_wait(&poll, 0) == 0 && created == 1);

	cr_assert(octopus_monitor_delete(&poll, file) == 0);
	cr_assert(write(file, "x", 1) == 1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[file] == 1);
	close(file);
	snprintf(path, sizeof(path), "%s/file", dir);
	unlink(path);
	rmdir(dir);
	octopus_destroy(&poll);
}

static void *add_later(void *poll)
{
	usleep(20000);
	cr_assert(octopus_add_event(poll, count_event, (void *)5L) == 0);
	return NULL;
}

Test(octopus, thread_wakeup)
{
	octopus_t poll;
	pthread_t thread;

	cr_assert(octopus_create(&poll) == 0);
	norder = 0;
	cr_assert(pthread_create(&thread, NULL, add_later, &poll) == 0);
	/* Blocks until the other thread's event wakes it up. */
	cr_assert(octopus_wait(&poll, -1) == 0);
	cr_assert(norder == 1 && order[0] == 5);
	pthread_join(thread, NULL);
	octopus_destroy(&poll);
}

Test(octopus, modify)
{
	octopus_t poll;
	char path[] = "/tmp/octopus_modify_XXXXXX";
	int p[2];
	int file;

	cr_assert(octopus_create(&poll) == 0);
	cr_assert(pipe(p) == 0);
	memset(calls, 0, sizeof(calls));
	/* The write end of an empty pipe: writable, never readable. */
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, p[1],
				      OCTOPUS_EVENT_READ) == 0);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[p[1]] == 0);
	cr_assert(octopus_monitor_modify(&poll, p[1], OCTOPUS_EVENT_WRITE) == 0);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[p[1]] == 1);
	cr_assert(last_events[p[1]] == OCTOPUS_EVENT_WRITE);
	cr_assert(octopus_monitor_modify(&poll, p[0], OCTOPUS_EVENT_READ) == -1);

	/* A file: from attributes only to writes. */
	file = mkstemp(path);
	cr_assert(file >= 0);
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, file,
				      OCTOPUS_FILE_ATTRIB) == 0);
	cr_assert(write(file, "x", 1) == 1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[file] == 0);
	cr_assert(octopus_monitor_modify(&poll, file, OCTOPUS_FILE_MODIFY) == 0);
	cr_assert(write(file, "x", 1) == 1);
	cr_assert(octopus_wait(&poll, 1000) == 0 && calls[file] == 1);

	/* Not for the fds octopus owns. */
	cr_assert(octopus_monitor_modify(&poll, poll.wakefd,
					 OCTOPUS_EVENT_WRITE) == -1);
	close(file);
	unlink(path);
	close(p[0]);
	close(p[1]);
	octopus_destroy(&poll);
}

static void read_one(octopus_t *poll, int fd, uint32_t events, void *userdata)
{
	char c;

	(void)poll;
	(void)events;
	(void)userdata;
	calls[fd]++;
	cr_assert(read(fd, &c, 1) == 1);
}

Test(octopus, edge_and_oneshot)
{
	octopus_t poll;
	int e[2];
	int o[2];

	cr_assert(octopus_create(&poll) == 0);
	cr_assert(pipe(e) == 0 && pipe(o) == 0);
	memset(calls, 0, sizeof(calls));
	/* Edge: data left unread doesn't call again until new data. */
	cr_assert(octopus_monitor_add(&poll, read_one, NULL, e[0],
				      OCTOPUS_EVENT_READ | OCTOPUS_EVENT_EDGE)
		  == 0);
	cr_assert(write(e[1], "ab", 2) == 2);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[e[0]] == 1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[e[0]] == 1);
	cr_assert(write(e[1], "c", 1) == 1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[e[0]] == 2);

	/* Oneshot: disabled after one callback, monitor_modify rearms. */
	cr_assert(octopus_monitor_add(&poll, read_one, NULL, o[0],
				      OCTOPUS_EVENT_READ
					      | OCTOPUS_EVENT_ONESHOT) == 0);
	cr_assert(write(o[1], "ab", 2) == 2);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[o[0]] == 1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[o[0]] == 1);
	cr_assert(octopus_monitor_modify(&poll, o[0], OCTOPUS_EVENT_READ
					 | OCTOPUS_EVENT_ONESHOT) == 0);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[o[0]] == 2);
	for (int i = 0; i < 2; ++i) {
		close(e[i]);
		close(o[i]);
	}
	octopus_destroy(&poll);
}

static void nested_wait(octopus_t *poll, void *userdata)
{
	(void)userdata;
	cr_assert(octopus_wait(poll, 0) == -1 && errno == EDEADLK);
	norder = 42;
}

static void *wait_in_thread(void *poll)
{
	cr_assert(octopus_wait(poll, 50) == 0);
	return NULL;
}

Test(octopus, wait_guard)
{
	octopus_t poll;
	pthread_t thread;

	cr_assert(octopus_create(&poll) == 0);
	norder = 0;
	cr_assert(octopus_add_event(&poll, nested_wait, NULL) == 0);
	cr_assert(octopus_wait(&poll, 0) == 0 && norder == 42);
	/* Two threads: one waits for the other, no crash. */
	cr_assert(pthread_create(&thread, NULL, wait_in_thread, &poll) == 0);
	cr_assert(octopus_wait(&poll, 50) == 0);
	pthread_join(thread, NULL);
	octopus_destroy(&poll);
}

Test(octopus, closed_without_delete)
{
	octopus_t poll;
	int a[2];
	int b[2];

	cr_assert(octopus_create(&poll) == 0);
	memset(calls, 0, sizeof(calls));
	cr_assert(pipe(a) == 0);
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, a[0],
				      OCTOPUS_EVENT_READ) == 0);
	close(a[0]);
	close(a[1]);
	/* The new pipe reuses the numbers: the stale slot is replaced. */
	cr_assert(pipe(b) == 0 && b[0] == a[0]);
	cr_assert(octopus_monitor_add(&poll, count_fd, NULL, b[0],
				      OCTOPUS_EVENT_READ) == 0);
	cr_assert(write(b[1], "x", 1) == 1);
	cr_assert(octopus_wait(&poll, 0) == 0 && calls[b[0]] == 1);
	close(b[0]);
	close(b[1]);
	octopus_destroy(&poll);
}

static void overflow_cb(octopus_t *poll, const struct inotify_event *event,
			void *userdata)
{
	(void)poll;
	if (event->mask & OCTOPUS_FILE_Q_OVERFLOW)
		++*(int *)userdata;
}

Test(octopus, inotify_overflow)
{
	octopus_t poll;
	char dir[] = "/tmp/octopus_overflow_XXXXXX";
	char path[64];
	FILE *limit = fopen("/proc/sys/fs/inotify/max_queued_events", "r");
	int max = 16384;
	int overflows = 0;

	if (limit != NULL) {
		cr_assert(fscanf(limit, "%d", &max) == 1);
		fclose(limit);
	}
	cr_assert(mkdtemp(dir) != NULL);
	cr_assert(octopus_create(&poll) == 0);
	cr_assert(octopus_add_watch(&poll, overflow_cb, &overflows, dir,
				    OCTOPUS_FILE_CREATE | OCTOPUS_FILE_DELETE)
		  > 0);
	snprintf(path, sizeof(path), "%s/f", dir);
	/* Two events per loop, more than the kernel queue holds. */
	for (int i = 0; i <= max / 2; ++i) {
		close(open(path, O_WRONLY | O_CREAT, 0600));
		unlink(path);
	}
	cr_assert(octopus_wait(&poll, 1000) == 0);
	cr_assert(overflows == 1);
	rmdir(dir);
	octopus_destroy(&poll);
}

struct slow_ctx {
	octopus_t *poll;
	int fd;
	int added; /* set by the other thread while the callback runs */
	int done; /* set when the callback ends */
	pthread_mutex_t lock;
	pthread_cond_t cond;
};

static void slow_cb(octopus_t *poll, int fd, uint32_t events, void *userdata)
{
	struct slow_ctx *ctx = userdata;
	char c;

	(void)poll;
	(void)events;
	cr_assert(read(fd, &c, 1) == 1);
	/* The other thread can add an fd while we run: no lock held. */
	pthread_mutex_lock(&ctx->lock);
	while (!ctx->added)
		pthread_cond_wait(&ctx->cond, &ctx->lock);
	pthread_mutex_unlock(&ctx->lock);
	usleep(20000);
	ctx->done = 1;
}

static void *add_then_delete(void *userdata)
{
	struct slow_ctx *ctx = userdata;
	int p[2];

	cr_assert(pipe(p) == 0);
	usleep(10000);
	cr_assert(octopus_monitor_add(ctx->poll, count_fd, NULL, p[0],
				      OCTOPUS_EVENT_READ) == 0);
	pthread_mutex_lock(&ctx->lock);
	ctx->added = 1;
	pthread_cond_signal(&ctx->cond);
	pthread_mutex_unlock(&ctx->lock);
	/* Waits for the running callback: its userdata stays valid. */
	cr_assert(octopus_monitor_delete(ctx->poll, ctx->fd) == 0);
	cr_assert(ctx->done == 1);
	cr_assert(octopus_monitor_delete(ctx->poll, p[0]) == 0);
	close(p[0]);
	close(p[1]);
	return NULL;
}

Test(octopus, callbacks_unlocked)
{
	octopus_t poll;
	struct slow_ctx ctx = {.poll = &poll};
	pthread_t thread;
	int p[2];

	pthread_mutex_init(&ctx.lock, NULL);
	pthread_cond_init(&ctx.cond, NULL);
	cr_assert(octopus_create(&poll) == 0);
	cr_assert(pipe(p) == 0);
	ctx.fd = p[0];
	cr_assert(octopus_monitor_add(&poll, slow_cb, &ctx, p[0],
				      OCTOPUS_EVENT_READ) == 0);
	cr_assert(write(p[1], "x", 1) == 1);
	cr_assert(pthread_create(&thread, NULL, add_then_delete, &ctx) == 0);
	cr_assert(octopus_wait(&poll, -1) == 0 && ctx.done == 1);
	pthread_join(thread, NULL);
	cr_assert(octopus_monitor_delete(&poll, p[0]) == -1);
	close(p[0]);
	close(p[1]);
	octopus_destroy(&poll);
	pthread_cond_destroy(&ctx.cond);
	pthread_mutex_destroy(&ctx.lock);
}

struct busy {
	octopus_t *poll;
	int fd;
	int calls;
	atomic_int deleted;
};

static void busy_cb(octopus_t *poll, int fd, uint32_t events, void *userdata)
{
	(void)poll;
	(void)fd;
	(void)events;
	/* Never drains: called again on every wait. */
	usleep(2000);
	((struct busy *)userdata)->calls++;
}

static void *delete_busy(void *arg)
{
	struct busy *busy = arg;

	usleep(20000);
	/* Used to never return: a new callback started before it woke up. */
	cr_assert(octopus_monitor_delete(busy->poll, busy->fd) == 0);
	busy->deleted = 1;
	return NULL;
}

Test(octopus, delete_busy_fd_from_thread, .timeout = 5)
{
	octopus_t poll;
	struct busy busy = {.poll = &poll};
	pthread_t thread;
	int p[2];
	int calls;

	cr_assert(octopus_create(&poll) == 0);
	cr_assert(pipe(p) == 0 && write(p[1], "x", 1) == 1);
	busy.fd = p[0];
	cr_assert(octopus_monitor_add(&poll, busy_cb, &busy, p[0],
				      OCTOPUS_EVENT_READ) == 0);
	cr_assert(pthread_create(&thread, NULL, delete_busy, &busy) == 0);
	while (!busy.deleted)
		cr_assert(octopus_wait(&poll, 100) == 0);
	pthread_join(thread, NULL);
	calls = busy.calls;
	cr_assert(octopus_wait(&poll, 0) == 0 && busy.calls == calls);
	close(p[0]);
	close(p[1]);
	octopus_destroy(&poll);
}
