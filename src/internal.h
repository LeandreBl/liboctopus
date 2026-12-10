#ifndef OCTOPUS_INTERNAL_H_
#define OCTOPUS_INTERNAL_H_

#include "octopus.h"

/* Grows a table indexed by fd or wd so that index fits, zeroing new slots. */
int octopus_grow(void **arr, size_t *size, size_t elem, size_t index);
#define octopus_grow_table(vec, index) \
	octopus_grow((void **)&(vec).arr, &(vec).rsize, sizeof(*(vec).arr), index)

/* Monitors an fd octopus created, and takes it (closed on error). */
int octopus_add_owned(octopus_t *poll, octopus_fd_callback_t callback,
		      void *userdata, int fd, enum octopus_fd_kind kind);

/* Watches the file or dir behind fd: its fd callback runs on mask. */
int octopus_watch_fd(octopus_t *poll, int fd, uint32_t mask);

/* Replaces the mask of that watch. */
int octopus_watch_fd_modify(octopus_t *poll, int fd, int wd, uint32_t mask);

/*
 * Callbacks run with fds_mutex released: begin (locked, depth 1) marks fd
 * or wd running and unlocks, end relocks and wakes the deletes waiting.
 */
void octopus_callback_begin(octopus_t *poll, int fd, int wd);
void octopus_callback_end(octopus_t *poll);

/* Locked once: waits until no other thread runs fd's or wd's callback. */
void octopus_callback_wait(octopus_t *poll, int fd, int wd);

/* Deletes without waiting, locked. */
void octopus_monitor_delete_locked(octopus_t *poll, int fd);
void octopus_del_watch_locked(octopus_t *poll, int wd);

/* Reads the inotify fd, runs the callbacks. Called with fds_mutex held once. */
void octopus_watch_dispatch(octopus_t *poll);

#endif /* !OCTOPUS_INTERNAL_H_ */
