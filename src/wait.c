#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

#include "internal.h"

/* ponytail: 64 ready fds per wait, the rest come with the next one. */
#define MAX_EVENTS 64

void octopus_callback_begin(octopus_t *poll, int fd, int wd)
{
	poll->running_fd = fd;
	poll->running_wd = wd;
	poll->dispatcher = pthread_self();
	pthread_mutex_unlock(&poll->fds_mutex);
}

void octopus_callback_end(octopus_t *poll)
{
	pthread_mutex_lock(&poll->fds_mutex);
	poll->running_fd = -1;
	poll->running_wd = -1;
	pthread_cond_broadcast(&poll->callback_done);
}

void octopus_callback_wait(octopus_t *poll, int fd, int wd)
{
	while (((fd >= 0 && poll->running_fd == fd)
		|| (wd > 0 && poll->running_wd == wd))
	       && !pthread_equal(poll->dispatcher, pthread_self()))
		pthread_cond_wait(&poll->callback_done, &poll->fds_mutex);
}

/* Still the fd that was added with gen (not deleted, maybe re-added). */
static int same_fd(octopus_t *poll, int fd, uint32_t gen)
{
	return poll->fds.arr[fd].used && poll->fds.arr[fd].gen == gen;
}

static void run_signals(octopus_t *poll, int fd,
			const struct octopus_fd_evt *evt)
{
	octopus_signal_callback_t callback =
		(octopus_signal_callback_t)(void (*)(void))evt->callback;
	struct signalfd_siginfo info;

	while (same_fd(poll, fd, evt->gen)
	       && read(fd, &info, sizeof(info)) == sizeof(info)) {
		if (callback == NULL)
			continue;
		octopus_callback_begin(poll, fd, -1);
		callback(poll, &info, evt->userdata);
		octopus_callback_end(poll);
	}
}

/* Called with fds_mutex held once. */
static void run_fd(octopus_t *poll, int fd, uint32_t revents)
{
	/* A copy: the callback may grow (move) the fd table. */
	struct octopus_fd_evt evt = poll->fds.arr[fd];
	uint64_t counter;

	revents &= evt.on_event | EPOLLHUP | EPOLLERR;
	if (!revents)
		return;
	if (evt.kind == OCTOPUS_FD_INOTIFY) {
		octopus_watch_dispatch(poll);
		return;
	}
	if (evt.kind == OCTOPUS_FD_SIGNAL) {
		run_signals(poll, fd, &evt);
		return;
	}
	if (evt.kind == OCTOPUS_FD_COUNTER
	    && read(fd, &counter, sizeof(counter)) != sizeof(counter))
		return;
	if (evt.callback != NULL) {
		octopus_callback_begin(poll, fd, -1);
		evt.callback(poll, fd, revents, evt.userdata);
		octopus_callback_end(poll);
	}
	/* Unless its callback did, or deleted it and reused the fd. */
	if (evt.kind == OCTOPUS_FD_PROCESS && same_fd(poll, fd, evt.gen))
		octopus_monitor_delete_locked(poll, fd);
}

static void dispatch(octopus_t *poll, const struct epoll_event *event)
{
	int fd = (int)(uint32_t)event->data.u64;
	uint32_t gen = (uint32_t)(event->data.u64 >> 32);

	/* Deleted, or deleted then re-added, since epoll_wait returned. */
	if ((size_t)fd < poll->fds.rsize && poll->fds.arr[fd].used
	    && poll->fds.arr[fd].gen == gen)
		run_fd(poll, fd, event->events);
}

static int process_fd(octopus_t *poll, int timeout)
{
	struct epoll_event events[MAX_EVENTS];
	int count;

	count = epoll_wait(poll->epollfd, events, MAX_EVENTS, timeout);
	pthread_mutex_lock(&poll->events_mutex);
	poll->waiting = 0;
	pthread_mutex_unlock(&poll->events_mutex);
	if (count < 0)
		return errno == EINTR ? 0 : -1;
	if (pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	for (int i = 0; i < count; ++i)
		dispatch(poll, &events[i]);
	pthread_mutex_unlock(&poll->fds_mutex);
	return 0;
}

static void *take_events(octopus_t *poll)
{
	void *events;

	pthread_mutex_lock(&poll->events_mutex);
	events = poll->events;
	poll->events = NULL;
	pthread_mutex_unlock(&poll->events_mutex);
	return events;
}

/* Events added by these callbacks go to the next wait, which won't block. */
static void process_events(octopus_t *poll)
{
	typeof(poll->events) list = take_events(poll);
	typeof(poll->events) node;

	while (list != NULL) {
		node = list;
		clist_remove(list, node);
		if (node->object.callback != NULL)
			node->object.callback(poll, node->object.userdata);
		free(node);
	}
}

static void set_in_wait(octopus_t *poll, int in_wait)
{
	pthread_mutex_lock(&poll->events_mutex);
	poll->in_wait = in_wait;
	poll->waiter = pthread_self();
	pthread_mutex_unlock(&poll->events_mutex);
}

int octopus_wait(octopus_t *poll, long timeout)
{
	int ret = 0;

	pthread_mutex_lock(&poll->events_mutex);
	if (poll->in_wait && pthread_equal(poll->waiter, pthread_self())) {
		pthread_mutex_unlock(&poll->events_mutex);
		errno = EDEADLK;
		return -1;
	}
	pthread_mutex_unlock(&poll->events_mutex);
	pthread_mutex_lock(&poll->wait_mutex);
	set_in_wait(poll, 1);
	pthread_mutex_lock(&poll->events_mutex);
	if (poll->events != NULL)
		timeout = 0;
	poll->waiting = timeout != 0;
	pthread_mutex_unlock(&poll->events_mutex);
	if (timeout > INT_MAX)
		timeout = INT_MAX;
	if (process_fd(poll, timeout < 0 ? -1 : (int)timeout) == -1)
		ret = -1;
	else
		process_events(poll);
	set_in_wait(poll, 0);
	pthread_mutex_unlock(&poll->wait_mutex);
	return ret;
}
