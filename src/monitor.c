#include <string.h>
#include <unistd.h>

#include "octopus.h"

static int grow_fds(octopus_t *poll, size_t fd)
{
	size_t old = poll->fds.rsize;
	size_t size = old ? old : 64;

	while (size <= fd)
		size *= 2;
	if (size == old)
		return 0;
	if (lvector_resize(poll->fds, size) != 0)
		return -1;
	memset(&poll->fds.arr[old], 0, (size - old) * sizeof(*poll->fds.arr));
	return 0;
}

int octopus_monitor_add(octopus_t *poll, octopus_fd_callback_t callback,
			void *userdata, int fd, enum octopus_event on_event)
{
	struct octopus_fd_evt *slot;
	struct epoll_event epevent = {.events = on_event};
	int ret = -1;

	if (fd < 0 || pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	if (grow_fds(poll, (size_t)fd) == -1)
		goto end;
	slot = &poll->fds.arr[fd];
	if (slot->used)
		goto end;
	epevent.data.u64 = (uint64_t)(slot->gen + 1) << 32 | (uint32_t)fd;
	if (epoll_ctl(poll->epollfd, EPOLL_CTL_ADD, fd, &epevent) == -1)
		goto end;
	slot->callback = callback;
	slot->userdata = userdata;
	slot->on_event = on_event;
	slot->is_timer = 0;
	slot->used = 1;
	slot->gen++;
	ret = 0;
end:
	pthread_mutex_unlock(&poll->fds_mutex);
	return ret;
}

int octopus_monitor_delete(octopus_t *poll, int fd)
{
	struct octopus_fd_evt *slot;
	int ret = -1;

	if (fd < 0 || pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	if ((size_t)fd < poll->fds.rsize && poll->fds.arr[fd].used) {
		slot = &poll->fds.arr[fd];
		/* Fails if the fd was already closed, the slot is freed anyway. */
		epoll_ctl(poll->epollfd, EPOLL_CTL_DEL, fd, NULL);
		if (slot->is_timer)
			close(fd);
		slot->used = 0;
		ret = 0;
	}
	pthread_mutex_unlock(&poll->fds_mutex);
	return ret;
}
