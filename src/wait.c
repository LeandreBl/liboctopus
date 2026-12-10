#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

#include "octopus.h"

/* ponytail: 64 ready fds per wait, the rest come with the next one. */
#define MAX_EVENTS 64

static void dispatch(octopus_t *poll, const struct epoll_event *event)
{
	int fd = (int)(uint32_t)event->data.u64;
	uint32_t gen = (uint32_t)(event->data.u64 >> 32);
	struct octopus_fd_evt evt;
	uint64_t expirations;

	/* Deleted, or deleted then re-added, since epoll_wait returned. */
	if ((size_t)fd >= poll->fds.rsize || !poll->fds.arr[fd].used
	    || poll->fds.arr[fd].gen != gen)
		return;
	/* A copy: the callback may grow (move) the fd table. */
	evt = poll->fds.arr[fd];
	if (!(event->events & (evt.on_event | EPOLLHUP | EPOLLERR)))
		return;
	if (evt.is_timer
	    && read(fd, &expirations, sizeof(expirations))
		       != sizeof(expirations))
		return;
	if (evt.callback != NULL)
		evt.callback(poll, fd, evt.userdata);
}

static int process_fd(octopus_t *poll, int timeout)
{
	struct epoll_event events[MAX_EVENTS];
	int count;

	count = epoll_wait(poll->epollfd, events, MAX_EVENTS, timeout);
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

int octopus_wait(octopus_t *poll, long timeout)
{
	pthread_mutex_lock(&poll->events_mutex);
	if (poll->events != NULL)
		timeout = 0;
	pthread_mutex_unlock(&poll->events_mutex);
	if (process_fd(poll, (int)timeout) == -1)
		return -1;
	process_events(poll);
	return 0;
}
