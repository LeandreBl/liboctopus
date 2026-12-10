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
/*
 * events: what happened, octopus_event bits (OCTOPUS_EVENT_READ, _HANGUP...),
 * or for a regular file or a directory the inotify event's mask
 * (octopus_file_event bits).
 */
typedef void (*octopus_fd_callback_t)(octopus_t *poll, int fd,
				      uint32_t events, void *userdata);
/* A timer: events is always OCTOPUS_EVENT_READ. */
typedef octopus_fd_callback_t octopus_delay_callback_t;

/* For sockets, pipes, ttys, eventfd... (epoll), to combine with |. */
enum octopus_event {
	/* READ, or OCTOPUS_FILE_CHANGES for a regular file or a directory */
	OCTOPUS_EVENT_DEFAULT = 0,
	OCTOPUS_EVENT_READ = EPOLLIN,
	OCTOPUS_EVENT_WRITE = EPOLLOUT,
	/*
	 * Exceptional condition, apart from normal data: a sysfs/procfs file
	 * changed (a GPIO value, /proc/self/mounts...; read it back from
	 * offset 0), TCP urgent data (send(MSG_OOB), read it with
	 * recv(fd, &c, 1, MSG_OOB)), a pty in packet mode. Not reported
	 * unless asked for.
	 */
	OCTOPUS_EVENT_PRIORITY = EPOLLPRI,
	OCTOPUS_EVENT_PEER_CLOSED = EPOLLRDHUP, /* socket: peer shut writing */
	/*
	 * Edge-triggered: the callback runs when new data arrives, not while
	 * some is left. It must read until EAGAIN (non-blocking fd), or the
	 * rest waits for the next arrival.
	 */
	OCTOPUS_EVENT_EDGE = EPOLLET,
	/* Disabled after one callback, until octopus_monitor_modify. */
	OCTOPUS_EVENT_ONESHOT = EPOLLONESHOT,
	/* Always reported, no need to ask for them */
	OCTOPUS_EVENT_HANGUP = EPOLLHUP,
	OCTOPUS_EVENT_ERROR = EPOLLERR,
};

/* For regular files and directories (inotify), to combine with |. */
enum octopus_file_event {
	/* Events */
	OCTOPUS_FILE_ACCESS = IN_ACCESS, /* read */
	OCTOPUS_FILE_MODIFY = IN_MODIFY, /* written */
	OCTOPUS_FILE_ATTRIB = IN_ATTRIB, /* permissions, timestamps, links */
	OCTOPUS_FILE_CLOSE_WRITE = IN_CLOSE_WRITE,
	OCTOPUS_FILE_CLOSE_NOWRITE = IN_CLOSE_NOWRITE,
	OCTOPUS_FILE_CLOSE = IN_CLOSE,
	OCTOPUS_FILE_OPEN = IN_OPEN,
	OCTOPUS_FILE_MOVED_FROM = IN_MOVED_FROM, /* entry moved out of dir */
	OCTOPUS_FILE_MOVED_TO = IN_MOVED_TO, /* entry moved into dir */
	OCTOPUS_FILE_MOVE = IN_MOVE,
	OCTOPUS_FILE_CREATE = IN_CREATE, /* entry created in dir */
	OCTOPUS_FILE_DELETE = IN_DELETE, /* entry deleted from dir */
	OCTOPUS_FILE_DELETE_SELF = IN_DELETE_SELF,
	OCTOPUS_FILE_MOVE_SELF = IN_MOVE_SELF,
	OCTOPUS_FILE_ALL = IN_ALL_EVENTS,
	/* Every change, without reads, opens and closes without write. */
	OCTOPUS_FILE_CHANGES = IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE | IN_MOVE
			       | IN_CREATE | IN_DELETE | IN_DELETE_SELF
			       | IN_MOVE_SELF,
	/* Options */
	OCTOPUS_FILE_ONLYDIR = IN_ONLYDIR, /* fail if not a directory */
	OCTOPUS_FILE_DONT_FOLLOW = IN_DONT_FOLLOW, /* path: not the link target */
	OCTOPUS_FILE_EXCL_UNLINK = IN_EXCL_UNLINK, /* skip unlinked entries */
	OCTOPUS_FILE_ONESHOT = IN_ONESHOT, /* one event, then removed */
	/* Only in the received event->mask */
	OCTOPUS_FILE_ISDIR = IN_ISDIR, /* the entry is a directory */
	OCTOPUS_FILE_IGNORED = IN_IGNORED, /* watch removed */
	OCTOPUS_FILE_UNMOUNT = IN_UNMOUNT, /* filesystem unmounted */
	OCTOPUS_FILE_Q_OVERFLOW = IN_Q_OVERFLOW, /* events were lost */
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
	uint32_t on_event; /* octopus_event, octopus_file_event for files */
	enum octopus_fd_kind kind;
	uint32_t gen; /* bumped on each add, drops events of a reused fd */
	int used;
	int wd; /* > 0: regular file or dir (refused by epoll), inotify watch */
};

struct loctopus_s {
	clist(struct octopus_evt) * events; /* pending, run by the next wait */
	int waiting; /* a wait is blocked: add_event must wake it up */
	int in_wait; /* octopus_wait running, in thread waiter */
	pthread_t waiter;
	pthread_mutex_t wait_mutex; /* one octopus_wait at a time */
	int wakefd; /* eventfd for that */
	pthread_mutex_t events_mutex;

	lvector(struct octopus_fd_evt) fds;
	lvector(struct octopus_watch) watches;
	int inotifyfd;
	pthread_mutex_t fds_mutex; /* recursive, released during callbacks */
	int running_fd; /* callback running for this fd (-1: none) */
	int running_wd; /* or for this watch (-1: none) */
	pthread_t dispatcher; /* the thread running it */
	pthread_cond_t callback_done; /* a delete from another thread waits */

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
 * Calls callback for each inotify event (mask: octopus_file_event, e.g.
 * OCTOPUS_FILE_MODIFY | OCTOPUS_FILE_CREATE) on path, a file or a directory. Returns the watch descriptor, to delete with
 * octopus_del_watch; -1 on error, also when the inode is already watched
 * (by a watch or a monitored file).
 */
int octopus_add_watch(octopus_t *poll, octopus_watch_callback_t callback,
		      void *userdata, const char *path, uint32_t mask);

/* Same guarantee as octopus_monitor_delete. */
int octopus_del_watch(octopus_t *poll, int wd);

/*
 * Any fd: socket, pipe, tty, inotify, eventfd... with on_event an
 * octopus_event mask. For a regular file or a directory (that epoll
 * refuses), on_event is an octopus_file_event mask instead, callback runs
 * once per inotify event. OCTOPUS_EVENT_DEFAULT: OCTOPUS_EVENT_READ, or
 * OCTOPUS_FILE_CHANGES (any change) for a file or a directory.
 */
int octopus_monitor_add(octopus_t *poll, octopus_fd_callback_t callback,
			void *userdata, int fd, uint32_t on_event);

/*
 * Changes the events of a monitored fd (on_event as for monitor_add), e.g.
 * READ to WRITE while output is pending. -1 for fds octopus created.
 */
int octopus_monitor_modify(octopus_t *poll, int fd, uint32_t on_event);

/*
 * Also closes the fds octopus created (timers, signals, processes). Once it
 * returns, the fd's callback is not running and won't run (from another
 * thread, it waits for a running one to end): its userdata can be freed.
 * Fine from the fd's own callback.
 */
int octopus_monitor_delete(octopus_t *poll, int fd);

/*
 * Runs the callbacks of the ready fds, then the pending events. timeout in
 * ms, -1: no timeout. Called from another thread during a wait, it waits
 * for it to end; from a callback, it fails (errno EDEADLK).
 */
int octopus_wait(octopus_t *poll, long timeout);

void octopus_destroy(octopus_t *poll);

#endif /* !_LIB_OCTOPUS_H_ */
