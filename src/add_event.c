#include <sys/eventfd.h>

#include "octopus.h"

static int evt_create(struct octopus_evt *evt, octopus_callback_t callback,
		      void *userdata, int *ok)
{
	evt->callback = callback;
	evt->userdata = userdata;
	*ok = 0;
	return 0;
}

int octopus_add_event(octopus_t *poll, octopus_callback_t callback,
		      void *userdata)
{
	int ok = -1;

	if (pthread_mutex_lock(&poll->events_mutex) != 0)
		return -1;
	clist_emplace_back(poll->events, NULL, evt_create, callback, userdata,
			   &ok);
	if (ok == 0 && poll->waiting)
		eventfd_write(poll->wakefd, 1);
	pthread_mutex_unlock(&poll->events_mutex);
	return ok;
}
