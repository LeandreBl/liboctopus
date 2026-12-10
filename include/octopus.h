#ifndef _LIB_OCTOPUS_H_
#define _LIB_OCTOPUS_H_

#include <stdint.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <sys/types.h>
#include <pthread.h>
#include <clist.h>
#include <lvector.h>

typedef struct loctopus_s octopus_t;
typedef void (*octopus_callback_t)(octopus_t *poll, void *userdata);
typedef void (*octopus_fd_callback_t)(octopus_t *poll, int fd, void *userdata);
typedef void (*octopus_delay_callback_t)(octopus_t *poll, int timerfd,
					 void *userdata);

enum octopus_event {
	OCTOPUS_EVENT_READ = EPOLLIN,
	OCTOPUS_EVENT_WRITE = EPOLLOUT,
};

typedef void (*octopus_watch_callback_t)(octopus_t *poll,
					 const struct inotify_event *event,
					 void *userdata);
typedef void (*octopus_signal_callback_t)(octopus_t *poll,
					  const struct signalfd_siginfo *info,
					  void *userdata);

struct octopus_evt {
	octopus_callback_t callback;
	void *userdata;
};

/* What octopus does with an fd it created itself (closed on delete). */
enum octopus_fd_kind {
	OCTOPUS_FD_USER, /* yours: never read nor closed by octopus */
	OCTOPUS_FD_COUNTER, /* timerfd, eventfd: 8 bytes drained */
	OCTOPUS_FD_SIGNAL, /* signalfd: read, callback once per signal */
	OCTOPUS_FD_PROCESS, /* pidfd: callback once, then deleted */
	OCTOPUS_FD_INOTIFY, /* the inotify fd of the watches */
};

/* One per inotify watch, indexed by its wd. */
struct octopus_watch {
	octopus_watch_callback_t callback;
	void *userdata;
	int fd; /* >= 0: a monitored file, its fd callback runs instead */
	int used;
};

/* One slot per file descriptor, indexed by the fd itself. */
struct octopus_fd_evt {
	octopus_fd_callback_t callback; /* cast back by kind */
	void *userdata;
	enum octopus_event on_event;
	enum octopus_fd_kind kind;
	uint32_t gen; /* bumped on each add, drops events of a reused fd */
	int used;
	int wd; /* > 0: regular file or dir (refused by epoll), inotify watch */
};

struct loctopus_s {
	clist(struct octopus_evt) * events; /* pending, run by the next wait */
	int waiting; /* a wait is blocked: add_event must wake it up */
	int wakefd; /* eventfd for that */
	pthread_mutex_t events_mutex;

	lvector(struct octopus_fd_evt) fds;
	lvector(struct octopus_watch) watches;
	int inotifyfd;
	pthread_mutex_t fds_mutex; /* recursive: callbacks run under it */

	int epollfd;
}; /* octopus_t */

int octopus_create(octopus_t *poll);

/* Thread-safe: from another thread, it wakes a blocked octopus_wait up. */
int octopus_add_event(octopus_t *poll, octopus_callback_t callback,
		      void *userdata);

/* Returns the timerfd (to give to octopus_del_delayed_event), -1 on error. */
int octopus_add_delayed_event(octopus_t *poll,
			      octopus_delay_callback_t callback, void *userdata,
			      const struct itimerspec *timer);

int octopus_del_delayed_event(octopus_t *poll, int timerfd);

/*
 * Blocks the signals of mask in the calling thread (block them in every
 * thread, e.g. before creating any) and calls callback once per signal.
 * Returns the signalfd, to delete with octopus_monitor_delete; -1 on error.
 */
int octopus_add_signal(octopus_t *poll, octopus_signal_callback_t callback,
		       void *userdata, const sigset_t *mask);

/*
 * Calls callback once when the process pid exits, then deletes it. The
 * callback gets a pidfd (waitid(P_PIDFD, ...) reaps the child). Returns
 * the pidfd, -1 on error.
 */
int octopus_add_process(octopus_t *poll, octopus_fd_callback_t callback,
			void *userdata, pid_t pid);

/*
 * Calls callback for each inotify event (mask: IN_MODIFY, IN_CREATE...) on
 * path, a file or a directory. Returns the watch descriptor, to delete with
 * octopus_del_watch; -1 on error, also when the inode is already watched
 * (by a watch or a monitored file).
 */
int octopus_add_watch(octopus_t *poll, octopus_watch_callback_t callback,
		      void *userdata, const char *path, uint32_t mask);

int octopus_del_watch(octopus_t *poll, int wd);

/*
 * Any fd: socket, pipe, tty, inotify, eventfd... For a regular file or a
 * directory (that epoll refuses), callback runs when it changes: written,
 * attributes, entries created, deleted or moved, itself deleted or moved.
 */
int octopus_monitor_add(octopus_t *poll, octopus_fd_callback_t callback,
			void *userdata, int fd, enum octopus_event on_event);

/* Also closes the fds octopus created (timers, signals, processes). */
int octopus_monitor_delete(octopus_t *poll, int fd);

int octopus_wait(octopus_t *poll, long timeout);

void octopus_destroy(octopus_t *poll);

#endif /* !_LIB_OCTOPUS_H_ */
