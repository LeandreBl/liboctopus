#include <unistd.h>

#include "octopus.h"

int octopus_add_delayed_event(octopus_t *poll,
			      octopus_delay_callback_t callback, void *userdata,
			      const struct itimerspec *timer)
{
	int fd;

	fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (fd == -1)
		return -1;
	/* Locked so the timer can't fire before it is marked as ours. */
	if (pthread_mutex_lock(&poll->fds_mutex) != 0) {
		close(fd);
		return -1;
	}
	if (timerfd_settime(fd, 0, timer, NULL) == -1
	    || octopus_monitor_add(poll, callback, userdata, fd,
				   OCTOPUS_EVENT_READ) == -1) {
		pthread_mutex_unlock(&poll->fds_mutex);
		close(fd);
		return -1;
	}
	poll->fds.arr[fd].is_timer = 1;
	pthread_mutex_unlock(&poll->fds_mutex);
	return fd;
}

int octopus_del_delayed_event(octopus_t *poll, int timerfd)
{
	return octopus_monitor_delete(poll, timerfd);
}
