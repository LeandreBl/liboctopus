# liboctopus

requires lvector, clist

`make tests_run` builds and runs the tests (criterion, ASan + UBSan); it expects the
clist and lvector checkouts in `~/clist` and `~/lvector` (override with
`make tests_run CLIST=... LVECTOR=...`).

- any fd works with `octopus_monitor_add` (sockets, pipes, ttys,
  eventfd...) with `OCTOPUS_EVENT_READ`/`WRITE`; for a regular file or a
  directory, that epoll refuses, pass an `octopus_file_event` mask instead
  (inotify: `OCTOPUS_FILE_MODIFY | OCTOPUS_FILE_CREATE`...,
  `OCTOPUS_FILE_CHANGES` for any change), the callback runs on each event;
- fd callbacks get what happened (`events`): `OCTOPUS_EVENT_READ`,
  `WRITE`, `HANGUP`, `ERROR`... or the inotify mask for a file; 
  `OCTOPUS_EVENT_DEFAULT` picks the default (`READ`, `OCTOPUS_FILE_CHANGES` for a
  file); timers, signals and processes need none;
- `OCTOPUS_EVENT_PRIORITY` (`EPOLLPRI`, to ask for explicitly) reports an
  exceptional condition apart from normal data: mostly a sysfs/procfs file
  that changed (a GPIO `value`, `/proc/self/mounts`: `lseek` to 0 and read
  it again), or TCP urgent data (`send(..., MSG_OOB)` on the other side,
  `recv(fd, &c, 1, MSG_OOB)` to read the byte);
- a callback must consume what made its fd ready, or it runs again on
  every wait (level-triggered, like epoll): `OCTOPUS_EVENT_EDGE` only calls
  on new data (read until `EAGAIN`), `OCTOPUS_EVENT_ONESHOT` calls once
  until `octopus_monitor_modify` rearms it;
- an fd closed without `octopus_monitor_delete` is replaced when its number
  is monitored again;
- `octopus_wait` from a callback fails (`EDEADLK`); from another thread
  during a wait, it waits for it to end;
- the inotify queue overflowing (events lost) is reported to every watch
  with `OCTOPUS_FILE_Q_OVERFLOW`;
- `octopus_monitor_modify` changes the events of a monitored fd or file
  (e.g. READ to WRITE while output is pending);
- `octopus_add_watch` watches a path with an `octopus_file_event` mask, the callback
  gets each `struct inotify_event` (`octopus_del_watch` to stop); one watch
  per inode;
- octopus creates and owns timers (`octopus_add_delayed_event`), signals
  (`octopus_add_signal`, signalfd) and child processes
  (`octopus_add_process`, pidfd, deleted once exited);
  `octopus_monitor_delete` closes them;
- `octopus_add_event` is thread-safe and wakes a blocked `octopus_wait` up;
- callbacks run without any octopus lock held; they may add or delete any fd, timer or event, including their own;
- `octopus_add_delayed_event` returns the timerfd, to pass to
  `octopus_del_delayed_event` (the timer is closed by the delete or by
  `octopus_destroy`);
- events added by a callback run on the next `octopus_wait`, which then
  does not block.


code example
```c
#include <stdio.h>
#include <octopus.h>
#include <unistd.h>
#include <stdbool.h>

static void print_message(octopus_t *poll, void *userdata)
{
	/* This message will be printed after all monitored file descriptor are processed */
	printf("All events have been processed !\n");
}

static void display_output(octopus_t *poll, int fd, uint32_t events,
			   void *userdata)
{
	ssize_t rd;
	size_t total = 0;
	char buff[512];
	bool *running = userdata;

	do {
		rd = read(fd, buff, sizeof(buff));
		if (rd < 0)
			return;
		total += rd;
	} while (rd == sizeof(buff));
	printf("read: %zu bytes\n", total);

	/* If there is no data to read (after a ctrl + D for example) */
	if (total == 0)
		*running = false;
}

int main(void)
{
	octopus_t poll;
	bool running;

	/* Create an octopus instance */
	if (octopus_create(&poll) == -1)
		return -1;

	/* Tells octopus to monitor this file descriptor, and call the "display_output" callback if there is any readable data */
	if (octopus_monitor_add(&poll, &display_output, &running, 0, OCTOPUS_EVENT_READ) == -1) {
		fprintf(stderr, "monitor add failed\n");
		goto end;
	}

	running = true;
	while (running == true) {

		/* Add an event, that will be processed after all monitored file descriptor */
		if (octopus_add_event(&poll, &print_message, NULL) == -1) {
			fprintf(stderr, "add event failed\n");
			goto end;
		}

		/* Wait for any event to happend, here -1 means that we don't want to timeout */
		if (octopus_wait(&poll, -1) == -1) {
			fprintf(stderr, "Wait failed\n");
			goto end;
		}
	}
end:
	octopus_destroy(&poll);
	return 0;
}
```

## Examples

`make examples` builds them in `examples/bin/` (from the sources, nothing to
install):

- `timers.c`: retry with exponential backoff, heartbeat, debounced save
  (a timerfd rearmed with `timerfd_settime`), cancelled timer, deadline;
- `echo_server.c`: TCP echo server, an idle timeout per client, clients
  deleting themselves from their callbacks, Ctrl+C shutdown (signalfd);
- `run_command.c`: runs a command with a timeout, reads its output through
  a pipe, gets its exit status from a pidfd, forwards Ctrl+C;
- `file_watch.c`: `tail -f` of a log file plus a directory watch (inotify);
- `threads.c`: worker threads handing results to the loop
  (`octopus_add_event`), and a thread deleting a stream while its slow
  callback runs, then freeing its state right away.

## Limits

- Linux only, kernel >= 5.3 (pidfd);
- one inotify watch per file or directory (a second one fails);
- `octopus_monitor_delete` / `octopus_del_watch` from another thread wait
  for the fd's running callback (so its userdata can be freed after): don't
  call them while holding a lock that callback takes;
- signals given to `octopus_add_signal` must be blocked in every thread,
  and unblocked in a forked child before `exec`;
- after `fork`, the child must not use the parent's `octopus_t`.
