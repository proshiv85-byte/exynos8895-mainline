/*
 * What Samsung's gpsd wants of two of its libraries, without the rest:
 *
 * libwrappergps (WRAPPER) is its way to Samsung's rild for network assistance.
 * There is no rild here; without an answer gpsd waits 25 s for it.
 *
 * libhardware_legacy takes wake locks through a binder service that has no
 * vendor side; the kernel's files do the same. No uevents.
 */
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#ifdef WRAPPER
static int client;

void *wrapperOpenClient_RILD(void) { return &client; }
void *wrapperOpenClient_RILD_second(void) { return NULL; }
int wrapperCloseClient_RILD(void) { return 0; }
int wrapperConnect_RILD(void) { return 0; }
int wrapperConnect_RILD_second(void) { return 0; }
int wrapperisConnected_RILD(void) { return 1; }
int wrapperInvokeOemRequestHookRaw(void) { return 0; }
int wrapperRegisterErrorCallback(void) { return 0; }
int wrapperRegisterRequestCompleteHandler(void) { return 0; }
int wrapperRegisterUnsolicitedHandler(void) { return 0; }
#else
static int put(const char *file, const char *id)
{
	int fd = open(file, O_WRONLY | O_CLOEXEC);
	ssize_t n = -1;

	if (fd >= 0) {
		n = write(fd, id, strlen(id));
		close(fd);
	}
	return n < 0 ? -1 : 0;
}

int acquire_wake_lock(int lock, const char *id)
{
	(void)lock;
	return put("/sys/power/wake_lock", id);
}

int release_wake_lock(const char *id)
{
	return put("/sys/power/wake_unlock", id);
}

static int event_fd = -1;

int uevent_init(void)
{
	event_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	return event_fd >= 0;
}

int uevent_get_fd(void) { return event_fd; }

int uevent_next_event(char *buf, int len)
{
	(void)buf;
	(void)len;
	return 0;
}
#endif
