#include <signal.h>
#include <unistd.h>
#include <sys/pidfd.h>

#include "octopus.h"

/* Monitors an fd octopus just created, and takes it (closed on error). */
static int add_owned(octopus_t *poll, octopus_fd_callback_t callback,
		     void *userdata, int fd, enum octopus_fd_kind kind)
{
	if (fd == -1)
		return -1;
	/* Locked so the fd can't fire before its kind is set. */
	if (pthread_mutex_lock(&poll->fds_mutex) != 0) {
		close(fd);
		return -1;
	}
	if (octopus_monitor_add(poll, callback, userdata, fd,
				OCTOPUS_EVENT_READ) == -1) {
		pthread_mutex_unlock(&poll->fds_mutex);
		close(fd);
		return -1;
	}
	poll->fds.arr[fd].kind = kind;
	pthread_mutex_unlock(&poll->fds_mutex);
	return fd;
}

int octopus_add_delayed_event(octopus_t *poll,
			      octopus_delay_callback_t callback, void *userdata,
			      const struct itimerspec *timer)
{
	int fd;

	fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (fd != -1 && timerfd_settime(fd, 0, timer, NULL) == -1) {
		close(fd);
		return -1;
	}
	return add_owned(poll, callback, userdata, fd, OCTOPUS_FD_COUNTER);
}

int octopus_del_delayed_event(octopus_t *poll, int timerfd)
{
	return octopus_monitor_delete(poll, timerfd);
}

int octopus_add_signal(octopus_t *poll, octopus_signal_callback_t callback,
		       void *userdata, const sigset_t *mask)
{
	if (pthread_sigmask(SIG_BLOCK, mask, NULL) != 0)
		return -1;
	return add_owned(poll, (octopus_fd_callback_t)(void (*)(void))callback,
			 userdata,
			 signalfd(-1, mask, SFD_CLOEXEC | SFD_NONBLOCK),
			 OCTOPUS_FD_SIGNAL);
}

int octopus_add_process(octopus_t *poll, octopus_fd_callback_t callback,
			void *userdata, pid_t pid)
{
	return add_owned(poll, callback, userdata,
			 pidfd_open(pid, PIDFD_NONBLOCK), OCTOPUS_FD_PROCESS);
}
