/*
 * Runs a command with a timeout: its output is read through a pipe and
 * prefixed, its exit comes from a pidfd, it is killed if it runs too long,
 * Ctrl+C is forwarded to it.
 *
 *   ./run_command 2 sh -c 'echo start; sleep 5; echo never'
 */
#include <octopus.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

struct run {
	pid_t pid;
	int status;
	bool exited;
	bool output_closed;
};

static void on_output(octopus_t *poll, int fd, uint32_t events,
		      void *userdata)
{
	struct run *run = userdata;
	char buf[4096];
	ssize_t len;

	(void)events;
	len = read(fd, buf, sizeof(buf));
	if (len <= 0) {
		/* EOF: the command (and its children) closed the pipe. */
		octopus_monitor_delete(poll, fd);
		close(fd);
		run->output_closed = true;
		return;
	}
	printf("[cmd] %.*s", (int)len, buf);
}

static void on_child_exit(octopus_t *poll, int pidfd, uint32_t events,
		    void *userdata)
{
	struct run *run = userdata;
	siginfo_t info;

	(void)poll;
	(void)events;
	/* Reaps the child; octopus then deletes and closes the pidfd. */
	if (waitid(P_PIDFD, (id_t)pidfd, &info, WEXITED) == 0)
		run->status = info.si_code == CLD_EXITED ? info.si_status
							 : 128 + info.si_status;
	run->exited = true;
}

static void on_timeout(octopus_t *poll, int timerfd, uint32_t events,
		       void *userdata)
{
	struct run *run = userdata;

	(void)events;
	octopus_del_delayed_event(poll, timerfd);
	if (!run->exited) {
		printf("timeout: killing %d\n", run->pid);
		kill(run->pid, SIGKILL);
	}
}

static void on_signal(octopus_t *poll, const struct signalfd_siginfo *info,
		      void *userdata)
{
	struct run *run = userdata;

	(void)poll;
	if (!run->exited)
		kill(run->pid, (int)info->ssi_signo);
}

int main(int argc, char **argv)
{
	struct run run = {.status = -1};
	struct itimerspec timeout = {0};
	octopus_t poll;
	sigset_t mask;
	int out[2];

	if (argc < 3) {
		fprintf(stderr, "usage: %s SECONDS COMMAND [ARGS...]\n", argv[0]);
		return 2;
	}
	timeout.it_value.tv_sec = atoi(argv[1]);
	/* Blocked before fork: unblocked in the child before exec. */
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	if (pipe(out) == -1)
		return 1;
	run.pid = fork();
	if (run.pid == -1)
		return 1;
	if (run.pid == 0) {
		sigprocmask(SIG_UNBLOCK, &mask, NULL);
		dup2(out[1], STDOUT_FILENO);
		close(out[0]);
		close(out[1]);
		execvp(argv[2], &argv[2]);
		_exit(127);
	}
	close(out[1]);
	if (octopus_create(&poll) == -1)
		return 1;
	octopus_monitor_add(&poll, on_output, &run, out[0],
			    OCTOPUS_EVENT_DEFAULT);
	octopus_add_process(&poll, on_child_exit, &run, run.pid);
	octopus_add_delayed_event(&poll, on_timeout, &run, &timeout);
	octopus_add_signal(&poll, on_signal, &run, &mask);
	/* Done when it exited and all its output was read. */
	while (!run.exited || !run.output_closed)
		if (octopus_wait(&poll, -1) == -1)
			break;
	printf("exit status: %d\n", run.status);
	octopus_destroy(&poll);
	return run.status;
}
