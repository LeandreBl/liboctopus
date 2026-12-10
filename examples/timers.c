/*
 * Timers: a job that fails and is retried with exponential backoff, a
 * periodic heartbeat, a debounced save, a cancelled timer and a global
 * deadline that stops the loop.
 *
 *   ./timers
 */
#include <octopus.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

static struct itimerspec in_ms(long ms)
{
	struct itimerspec t = {
		.it_value = {ms / 1000, (ms % 1000) * 1000000},
	};

	return t;
}

static struct itimerspec every_ms(long ms)
{
	struct itimerspec t = in_ms(ms);

	t.it_interval = t.it_value;
	return t;
}

/* Retry with backoff: one-shot timers, each one deleted by its callback. */
struct job {
	int attempt;
	long delay_ms;
};

static void try_job(octopus_t *poll, int timerfd, uint32_t events,
		    void *userdata)
{
	struct job *job = userdata;
	struct itimerspec next;

	(void)events;
	/* A one-shot timer stays registered: delete it from its callback. */
	octopus_del_delayed_event(poll, timerfd);
	job->attempt++;
	if (job->attempt < 4) {
		printf("job: attempt %d failed, retry in %ld ms\n",
		       job->attempt, job->delay_ms);
		next = in_ms(job->delay_ms);
		job->delay_ms *= 2;
		octopus_add_delayed_event(poll, try_job, job, &next);
		return;
	}
	printf("job: attempt %d succeeded\n", job->attempt);
}

static void heartbeat(octopus_t *poll, int timerfd, uint32_t events,
		      void *userdata)
{
	int *beats = userdata;

	(void)poll;
	(void)timerfd;
	(void)events;
	printf("heartbeat %d\n", ++*beats);
}

/* Debounce: each change pushes the save back, it runs once it's quiet. */
struct editor {
	int savefd;
	int changes;
};

static void save(octopus_t *poll, int timerfd, uint32_t events, void *userdata)
{
	struct editor *editor = userdata;
	struct itimerspec off = {0};

	(void)poll;
	(void)events;
	printf("saved after %d changes\n", editor->changes);
	editor->changes = 0;
	/* Disarmed, kept for the next changes (a timerfd can be rearmed). */
	timerfd_settime(timerfd, 0, &off, NULL);
}

static void edit(octopus_t *poll, int timerfd, uint32_t events, void *userdata)
{
	struct editor *editor = userdata;
	struct itimerspec later = in_ms(300);

	(void)poll;
	(void)timerfd;
	(void)events;
	editor->changes++;
	timerfd_settime(editor->savefd, 0, &later, NULL);
}

static void never(octopus_t *poll, int timerfd, uint32_t events,
		  void *userdata)
{
	(void)poll;
	(void)timerfd;
	(void)events;
	(void)userdata;
	printf("cancelled timer fired: bug\n");
}

static void deadline(octopus_t *poll, int timerfd, uint32_t events,
		     void *userdata)
{
	(void)poll;
	(void)timerfd;
	(void)events;
	printf("deadline reached, stopping\n");
	*(bool *)userdata = false;
}

int main(void)
{
	octopus_t poll;
	struct job job = {.attempt = 0, .delay_ms = 100};
	struct editor editor = {0};
	struct itimerspec t;
	struct itimerspec off = {0};
	bool running = true;
	int beats = 0;
	int editfd;
	int fd;

	if (octopus_create(&poll) == -1)
		return 1;
	/* it_value 0 disarms a timerfd: 1 ms to start now. */
	t = in_ms(1);
	octopus_add_delayed_event(&poll, try_job, &job, &t);
	t = every_ms(500);
	octopus_add_delayed_event(&poll, heartbeat, &beats, &t);

	/* Edits every 100 ms for 1 s: one save, 300 ms after the last. */
	editor.savefd = octopus_add_delayed_event(&poll, save, &editor, &off);
	t = every_ms(100);
	editfd = octopus_add_delayed_event(&poll, edit, &editor, &t);

	t = in_ms(1000);
	fd = octopus_add_delayed_event(&poll, never, NULL, &t);
	octopus_del_delayed_event(&poll, fd);

	t = in_ms(2500);
	octopus_add_delayed_event(&poll, deadline, &running, &t);
	while (running) {
		if (octopus_wait(&poll, -1) == -1)
			break;
		/* The edits stop after 1 s (10 of them). */
		if (editfd != -1 && editor.changes == 10) {
			octopus_del_delayed_event(&poll, editfd);
			editfd = -1;
		}
	}
	/* Closes the timers still there. */
	octopus_destroy(&poll);
	return 0;
}
