#include <limits.h>
#include <stdio.h>
#include <unistd.h>

#include "internal.h"

/* ponytail: IN_MASK_CREATE, one watch per inode (the kernel merges them). */
static int add_watch(octopus_t *poll, octopus_watch_callback_t callback,
		     void *userdata, const char *path, uint32_t mask, int fd)
{
	struct octopus_watch *watch;
	int wd;

	if (pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	wd = inotify_add_watch(poll->inotifyfd, path, mask | IN_MASK_CREATE);
	if (wd != -1
	    && octopus_grow_table(poll->watches, (size_t)wd) == -1) {
		inotify_rm_watch(poll->inotifyfd, wd);
		wd = -1;
	}
	if (wd != -1) {
		watch = &poll->watches.arr[wd];
		watch->callback = callback;
		watch->userdata = userdata;
		watch->fd = fd;
		watch->used = 1;
	}
	pthread_mutex_unlock(&poll->fds_mutex);
	return wd;
}

int octopus_add_watch(octopus_t *poll, octopus_watch_callback_t callback,
		      void *userdata, const char *path, uint32_t mask)
{
	return add_watch(poll, callback, userdata, path, mask, -1);
}

int octopus_watch_fd(octopus_t *poll, int fd, uint32_t mask)
{
	char path[64];

	/* inotify wants a path: this one resolves to the fd's file. */
	snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
	return add_watch(poll, NULL, NULL, path, mask, fd);
}

int octopus_watch_fd_modify(octopus_t *poll, int fd, int wd, uint32_t mask)
{
	char path[64];

	snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
	/* Same inode without IN_MASK_CREATE: the kernel replaces the mask. */
	return inotify_add_watch(poll->inotifyfd, path, mask) == wd ? 0 : -1;
}

void octopus_del_watch_locked(octopus_t *poll, int wd)
{
	/* Fails if the kernel already dropped it (file deleted). */
	inotify_rm_watch(poll->inotifyfd, wd);
	poll->watches.arr[wd].used = 0;
}

int octopus_del_watch(octopus_t *poll, int wd)
{
	int ret = -1;

	if (wd < 0 || pthread_mutex_lock(&poll->fds_mutex) != 0)
		return -1;
	if ((size_t)wd < poll->watches.rsize && poll->watches.arr[wd].used) {
		/* Removed first: no new callback starts while we wait. */
		octopus_del_watch_locked(poll, wd);
		octopus_callback_wait(poll, -1, wd);
		ret = 0;
	}
	pthread_mutex_unlock(&poll->fds_mutex);
	return ret;
}

static void run_watch(octopus_t *poll, const struct inotify_event *event);

/* The kernel queue overflowed, events were lost: every watch is told. */
static void run_overflow(octopus_t *poll, const struct inotify_event *event)
{
	struct inotify_event copy = *event;

	for (size_t wd = 1; wd < poll->watches.rsize; ++wd) {
		if (!poll->watches.arr[wd].used)
			continue;
		copy.wd = (int)wd;
		run_watch(poll, &copy);
	}
}

static void run_watch(octopus_t *poll, const struct inotify_event *event)
{
	struct octopus_watch watch;
	struct octopus_fd_evt slot;

	if (event->wd == -1 && (event->mask & IN_Q_OVERFLOW)) {
		run_overflow(poll, event);
		return;
	}
	if (event->wd < 0 || (size_t)event->wd >= poll->watches.rsize
	    || !poll->watches.arr[event->wd].used)
		return;
	watch = poll->watches.arr[event->wd];
	/* The kernel removed the watch (deleted file, unmounted fs). */
	if (event->mask & IN_IGNORED)
		poll->watches.arr[event->wd].used = 0;
	if (watch.fd < 0) {
		if (watch.callback == NULL)
			return;
		octopus_callback_begin(poll, -1, event->wd);
		watch.callback(poll, event, watch.userdata);
		octopus_callback_end(poll);
		return;
	}
	/* A copy: the callback may grow (move) the fd table. */
	slot = poll->fds.arr[watch.fd];
	if (event->mask & IN_IGNORED) {
		poll->fds.arr[watch.fd].wd = 0;
	} else if (slot.callback != NULL) {
		octopus_callback_begin(poll, watch.fd, event->wd);
		slot.callback(poll, watch.fd, event->mask, slot.userdata);
		octopus_callback_end(poll);
	}
}

void octopus_watch_dispatch(octopus_t *poll)
{
	char buf[4096 + sizeof(struct inotify_event) + NAME_MAX + 1]
		__attribute__((aligned(__alignof__(struct inotify_event))));
	const struct inotify_event *event;
	ssize_t len;

	while ((len = read(poll->inotifyfd, buf, sizeof(buf))) > 0)
		for (char *p = buf; p < buf + len;
		     p += sizeof(*event) + event->len) {
			event = (const struct inotify_event *)p;
			run_watch(poll, event);
		}
}
