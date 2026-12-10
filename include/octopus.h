#ifndef _LIB_OCTOPUS_H_
#define _LIB_OCTOPUS_H_

#include <stdint.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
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

struct octopus_evt {
	octopus_callback_t callback;
	void *userdata;
};

/* One slot per file descriptor, indexed by the fd itself. */
struct octopus_fd_evt {
	octopus_fd_callback_t callback;
	void *userdata;
	enum octopus_event on_event;
	uint32_t gen; /* bumped on each add, drops events of a reused fd */
	int used;
	int is_timer; /* timerfd owned by octopus: drained then closed */
};

struct loctopus_s {
	clist(struct octopus_evt) * events; /* pending, run by the next wait */
	pthread_mutex_t events_mutex;

	lvector(struct octopus_fd_evt) fds;
	pthread_mutex_t fds_mutex; /* recursive: callbacks run under it */

	int epollfd;
}; /* octopus_t */

int octopus_create(octopus_t *poll);

int octopus_add_event(octopus_t *poll, octopus_callback_t callback,
		      void *userdata);

/* Returns the timerfd (to give to octopus_del_delayed_event), -1 on error. */
int octopus_add_delayed_event(octopus_t *poll,
			      octopus_delay_callback_t callback, void *userdata,
			      const struct itimerspec *timer);

int octopus_del_delayed_event(octopus_t *poll, int timerfd);

int octopus_monitor_add(octopus_t *poll, octopus_fd_callback_t callback,
			void *userdata, int fd, enum octopus_event on_event);

int octopus_monitor_delete(octopus_t *poll, int fd);

int octopus_wait(octopus_t *poll, long timeout);

void octopus_destroy(octopus_t *poll);

#endif /* !_LIB_OCTOPUS_H_ */
