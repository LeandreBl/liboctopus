/*
 * TCP echo server: one callback per client socket, an idle timeout per
 * client (a timer rearmed on each message), clean shutdown on Ctrl+C.
 *
 *   ./echo_server 7777        then: nc localhost 7777
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <octopus.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#define IDLE_TIMEOUT 10 /* seconds */

struct client {
	int fd;
	int timerfd;
};

static void close_client(octopus_t *poll, struct client *client,
			 const char *why)
{
	printf("client %d: %s\n", client->fd, why);
	/* Both callbacks are deleted before client is freed. */
	octopus_monitor_delete(poll, client->fd);
	octopus_del_delayed_event(poll, client->timerfd);
	close(client->fd);
	free(client);
}

static void on_idle(octopus_t *poll, int timerfd, uint32_t events,
		    void *userdata)
{
	(void)timerfd;
	(void)events;
	close_client(poll, userdata, "idle, disconnected");
}

static void on_client(octopus_t *poll, int fd, uint32_t events,
		      void *userdata)
{
	struct client *client = userdata;
	struct itimerspec idle = {.it_value = {IDLE_TIMEOUT, 0}};
	char buf[4096];
	ssize_t len;

	if (events & (OCTOPUS_EVENT_HANGUP | OCTOPUS_EVENT_ERROR)) {
		close_client(poll, client, "hung up");
		return;
	}
	/* Level-triggered: what isn't read now calls again on next wait. */
	len = read(fd, buf, sizeof(buf));
	if (len <= 0) {
		close_client(poll, client, len == 0 ? "closed" : "error");
		return;
	}
	/* ponytail: blocking write, a write buffer + OCTOPUS_EVENT_WRITE if
	 * clients read slower than they send. */
	if (write(fd, buf, (size_t)len) != len) {
		close_client(poll, client, "write failed");
		return;
	}
	timerfd_settime(client->timerfd, 0, &idle, NULL);
}

static void on_accept(octopus_t *poll, int fd, uint32_t events,
		      void *userdata)
{
	struct itimerspec idle = {.it_value = {IDLE_TIMEOUT, 0}};
	struct client *client;

	(void)events;
	(void)userdata;
	client = malloc(sizeof(*client));
	if (client == NULL)
		return;
	client->fd = accept(fd, NULL, NULL);
	if (client->fd == -1) {
		free(client);
		return;
	}
	client->timerfd = octopus_add_delayed_event(poll, on_idle, client,
						    &idle);
	if (client->timerfd == -1
	    || octopus_monitor_add(poll, on_client, client, client->fd,
				   OCTOPUS_EVENT_READ
					   | OCTOPUS_EVENT_PEER_CLOSED) == -1) {
		if (client->timerfd != -1)
			octopus_del_delayed_event(poll, client->timerfd);
		close(client->fd);
		free(client);
		return;
	}
	printf("client %d: connected\n", client->fd);
}

static void on_signal(octopus_t *poll, const struct signalfd_siginfo *info,
		      void *userdata)
{
	(void)poll;
	printf("signal %u: shutting down\n", info->ssi_signo);
	*(bool *)userdata = false;
}

int main(int argc, char **argv)
{
	struct sockaddr_in addr = {
		.sin_family = AF_INET,
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};
	octopus_t poll;
	sigset_t mask;
	bool running = true;
	int one = 1;
	int server;

	addr.sin_port = htons(argc > 1 ? atoi(argv[1]) : 7777);
	server = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (server == -1
	    || setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one))
	    || bind(server, (struct sockaddr *)&addr, sizeof(addr))
	    || listen(server, 16)) {
		perror("listen");
		return 1;
	}
	if (octopus_create(&poll) == -1)
		return 1;
	octopus_monitor_add(&poll, on_accept, NULL, server,
			    OCTOPUS_EVENT_DEFAULT);
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	octopus_add_signal(&poll, on_signal, &running, &mask);
	printf("listening on port %d\n", ntohs(addr.sin_port));
	while (running)
		if (octopus_wait(&poll, -1) == -1 && errno != EINTR)
			break;
	/* ponytail: clients still connected are not freed, the process ends. */
	octopus_destroy(&poll);
	close(server);
	return 0;
}
