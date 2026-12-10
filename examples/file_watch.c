/*
 * Like `tail -f FILE` plus a directory watch: prints what is appended to a
 * log file, and the files created, deleted or moved in a directory.
 *
 *   ./file_watch /tmp/app.log /tmp/inbox
 *   then: echo hello >> /tmp/app.log; touch /tmp/inbox/new
 */
#include <fcntl.h>
#include <octopus.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static void on_log(octopus_t *poll, int fd, uint32_t events, void *userdata)
{
	char buf[4096];
	struct stat st;
	ssize_t len;

	(void)poll;
	(void)userdata;
	if (events & OCTOPUS_FILE_Q_OVERFLOW)
		printf("(events lost, reading what's new anyway)\n");
	/* The fd offset stays at the end: each read gets the new lines. */
	while ((len = read(fd, buf, sizeof(buf))) > 0)
		printf("log: %.*s", (int)len, buf);
	/* Truncated (log rotation): start again from the top (a heuristic,
	 * like tail -f: missed if it grew back past the offset meanwhile). */
	if (len == 0 && fstat(fd, &st) == 0
	    && lseek(fd, 0, SEEK_CUR) > st.st_size)
		lseek(fd, 0, SEEK_SET);
}

static void on_dir(octopus_t *poll, const struct inotify_event *event,
		   void *userdata)
{
	const char *what = "?";

	(void)poll;
	(void)userdata;
	if (event->mask & OCTOPUS_FILE_CREATE)
		what = "created";
	else if (event->mask & OCTOPUS_FILE_DELETE)
		what = "deleted";
	else if (event->mask & OCTOPUS_FILE_MOVED_FROM)
		what = "moved out";
	else if (event->mask & OCTOPUS_FILE_MOVED_TO)
		what = "moved in";
	else if (event->mask & OCTOPUS_FILE_Q_OVERFLOW)
		what = "(events lost)";
	printf("dir: %s %s%s\n", event->len ? event->name : "", what,
	       event->mask & OCTOPUS_FILE_ISDIR ? " (directory)" : "");
}

int main(int argc, char **argv)
{
	octopus_t poll;
	int log;

	if (argc != 3) {
		fprintf(stderr, "usage: %s LOG_FILE DIRECTORY\n", argv[0]);
		return 2;
	}
	log = open(argv[1], O_RDONLY | O_CREAT | O_CLOEXEC, 0644);
	if (log == -1 || octopus_create(&poll) == -1)
		return 1;
	/* Start at the end, like tail -f. */
	lseek(log, 0, SEEK_END);
	/* A regular file: the events are inotify ones (here: written). */
	if (octopus_monitor_add(&poll, on_log, NULL, log,
				OCTOPUS_FILE_MODIFY) == -1
	    || octopus_add_watch(&poll, on_dir, NULL, argv[2],
				 OCTOPUS_FILE_CREATE | OCTOPUS_FILE_DELETE
					 | OCTOPUS_FILE_MOVE
					 | OCTOPUS_FILE_ONLYDIR) == -1) {
		perror("watch");
		return 1;
	}
	while (octopus_wait(&poll, -1) == 0)
		;
	octopus_destroy(&poll);
	close(log);
	return 0;
}
