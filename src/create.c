#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include "octopus.h"

int octopus_create(octopus_t *poll)
{
	pthread_mutexattr_t attr;
	int ret;

	memset(poll, 0, sizeof(*poll));
	poll->epollfd = epoll_create1(EPOLL_CLOEXEC);
	if (poll->epollfd == -1)
		return -1;
	if (pthread_mutexattr_init(&attr) != 0) {
		close(poll->epollfd);
		return -1;
	}
	ret = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE) != 0
	      || pthread_mutex_init(&poll->fds_mutex, &attr) != 0;
	pthread_mutexattr_destroy(&attr);
	if (ret)
		goto error;
	if (pthread_mutex_init(&poll->events_mutex, NULL) != 0) {
		pthread_mutex_destroy(&poll->fds_mutex);
		goto error;
	}
	/* Wakes a blocked wait up when another thread adds an event. */
	poll->wakefd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (poll->wakefd == -1
	    || octopus_monitor_add(poll, NULL, NULL, poll->wakefd,
				   OCTOPUS_EVENT_READ) == -1) {
		if (poll->wakefd != -1)
			close(poll->wakefd);
		free(poll->fds.arr);
		pthread_mutex_destroy(&poll->events_mutex);
		pthread_mutex_destroy(&poll->fds_mutex);
		goto error;
	}
	poll->fds.arr[poll->wakefd].kind = OCTOPUS_FD_COUNTER;
	return 0;
error:
	close(poll->epollfd);
	return -1;
}

void octopus_destroy(octopus_t *poll)
{
	for (size_t fd = 0; fd < poll->fds.rsize; ++fd)
		if (poll->fds.arr[fd].used
		    && poll->fds.arr[fd].kind != OCTOPUS_FD_USER)
			close((int)fd);
	free(poll->fds.arr);
	close(poll->epollfd);
	clist_destroy(poll->events);
	pthread_mutex_destroy(&poll->events_mutex);
	pthread_mutex_destroy(&poll->fds_mutex);
}
