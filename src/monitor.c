#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "internal.h"

int octopus_grow(void **arr, size_t *size, size_t elem, size_t index)
{
	size_t old = *size;
	size_t new = old ? old : 64;
	void *p;

	while (new <= index)
		new *= 2;
	if (new == old)
		return 0;
	p = realloc(*arr, new * elem);
	if (p == NULL)
		return -1;
	memset((char *)p + old * elem, 0, (new - old) * elem);
	*arr = p;
	*size = new;
	return 0;
}

int octopus_monitor_add(octopus_t *poll, octopus_fd_callback_t callback,
			void *userdata, int fd, uint32_t on_event)
{
	struct octopus_fd_evt *slot;
	struct epoll_event epevent = {.events = on_event};
	int ret = -1;
	int wd = 0;

	if (fd < 0 || pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	if (octopus_grow_table(poll->fds, (size_t)fd) == -1)
		goto end;
	slot = &poll->fds.arr[fd];
	/* Octopus' own fds are open as long as they are used. */
	if (slot->used && slot->kind != OCTOPUS_FD_USER)
		goto end;
	epevent.data.u64 = (uint64_t)(slot->gen + 1) << 32 | (uint32_t)fd;
	if (on_event == OCTOPUS_EVENT_DEFAULT)
		epevent.events = OCTOPUS_EVENT_READ;
	/*
	 * A used slot: still registered in epoll (EEXIST) is an error, else the
	 * fd was closed without delete and its number reused: replaced. A file
	 * can't be told apart: its watch is always replaced.
	 */
	if (epoll_ctl(poll->epollfd, EPOLL_CTL_ADD, fd, &epevent) == -1) {
		if (errno != EPERM)
			goto end;
		if (slot->used && slot->wd > 0) {
			octopus_del_watch_locked(poll, slot->wd);
			slot->used = 0;
		}
		if (on_event == OCTOPUS_EVENT_DEFAULT)
			on_event = OCTOPUS_FILE_CHANGES;
		wd = octopus_watch_fd(poll, fd, on_event);
		if (wd == -1)
			goto end;
	}
	if (slot->used && slot->wd > 0)
		octopus_del_watch_locked(poll, slot->wd);
	slot->wd = wd;
	slot->callback = callback;
	slot->userdata = userdata;
	slot->on_event = on_event != OCTOPUS_EVENT_DEFAULT ? on_event
							  : OCTOPUS_EVENT_READ;
	slot->kind = OCTOPUS_FD_USER;
	slot->used = 1;
	slot->gen++;
	ret = 0;
end:
	pthread_mutex_unlock(&poll->fds_mutex);
	return ret;
}

int octopus_monitor_modify(octopus_t *poll, int fd, uint32_t on_event)
{
	struct octopus_fd_evt *slot;
	struct epoll_event epevent = {.events = on_event};
	int ret = -1;

	if (fd < 0 || pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	if ((size_t)fd >= poll->fds.rsize || !poll->fds.arr[fd].used
	    || poll->fds.arr[fd].kind != OCTOPUS_FD_USER)
		goto end;
	slot = &poll->fds.arr[fd];
	epevent.data.u64 = (uint64_t)slot->gen << 32 | (uint32_t)fd;
	if (on_event == OCTOPUS_EVENT_DEFAULT)
		on_event = slot->wd > 0 ? OCTOPUS_FILE_CHANGES : OCTOPUS_EVENT_READ;
	epevent.events = on_event;
	if (slot->wd > 0)
		ret = octopus_watch_fd_modify(poll, fd, slot->wd, on_event);
	else
		ret = epoll_ctl(poll->epollfd, EPOLL_CTL_MOD, fd, &epevent);
	if (ret == 0)
		slot->on_event = on_event;
end:
	pthread_mutex_unlock(&poll->fds_mutex);
	return ret;
}

void octopus_monitor_delete_locked(octopus_t *poll, int fd)
{
	struct octopus_fd_evt *slot = &poll->fds.arr[fd];

	/* Fails if the fd was already closed, the slot is freed anyway. */
	if (slot->wd > 0)
		octopus_del_watch_locked(poll, slot->wd);
	else
		epoll_ctl(poll->epollfd, EPOLL_CTL_DEL, fd, NULL);
	if (slot->kind != OCTOPUS_FD_USER)
		close(fd);
	slot->used = 0;
}

int octopus_monitor_delete(octopus_t *poll, int fd)
{
	struct octopus_fd_evt *slot;
	int owned;
	int wd;

	if (fd < 0 || pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	if ((size_t)fd >= poll->fds.rsize || !poll->fds.arr[fd].used) {
		pthread_mutex_unlock(&poll->fds_mutex);
		return -1;
	}
	slot = &poll->fds.arr[fd];
	owned = slot->kind != OCTOPUS_FD_USER;
	wd = slot->wd;
	/* Unregistered first: no new callback starts while we wait. */
	slot->kind = OCTOPUS_FD_USER;
	octopus_monitor_delete_locked(poll, fd);
	octopus_callback_wait(poll, fd, wd);
	/* Closed after: the running callback may still read it. */
	if (owned)
		close(fd);
	pthread_mutex_unlock(&poll->fds_mutex);
	return 0;
}
