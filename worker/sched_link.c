#define _POSIX_C_SOURCE 200809L

#include "sched_link.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "log.h"
#include "net.h"

/*
 * send_mutex keeps whole frames from different threads apart.
 * state_mutex protects link_fd and worker_id and is never held while
 * blocking, so detach can always read the fd and shut the socket down.
 */
static pthread_mutex_t send_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static int link_fd = -1;
static int worker_id = 0;

void sched_link_attach(int fd)
{
    pthread_mutex_lock(&state_mutex);
    link_fd = fd;
    worker_id = 0;
    pthread_mutex_unlock(&state_mutex);
}

void sched_link_detach(void)
{
    int fd;

    pthread_mutex_lock(&state_mutex);
    fd = link_fd;
    link_fd = -1;
    worker_id = 0;    /* the next registration gives a new ID */
    pthread_mutex_unlock(&state_mutex);

    if (fd < 0)
    {
        return;
    }

    /* Wake any thread blocked inside send(), then wait for it to leave. */
    shutdown(fd, SHUT_RDWR);

    pthread_mutex_lock(&send_mutex);
    close(fd);
    pthread_mutex_unlock(&send_mutex);
}

int sched_link_is_up(void)
{
    return sched_link_fd() >= 0;
}

int sched_link_fd(void)
{
    int fd;

    pthread_mutex_lock(&state_mutex);
    fd = link_fd;
    pthread_mutex_unlock(&state_mutex);

    return fd;
}

void sched_link_set_worker_id(int id)
{
    pthread_mutex_lock(&state_mutex);
    worker_id = id;
    pthread_mutex_unlock(&state_mutex);
}

int sched_link_worker_id(void)
{
    int id;

    pthread_mutex_lock(&state_mutex);
    id = worker_id;
    pthread_mutex_unlock(&state_mutex);

    return id;
}

int sched_link_send(uint8_t type, const void *payload, uint32_t length)
{
    int result = -1;
    int fd;

    pthread_mutex_lock(&send_mutex);

    fd = sched_link_fd();
    if (fd >= 0)
    {
        result = msg_send(fd, type, payload, length);
    }

    pthread_mutex_unlock(&send_mutex);
    return result;
}

int sched_link_send_text(uint8_t type, const char *fmt, ...)
{
    char text[MAX_TEXT_PAYLOAD];
    va_list ap;
    int length;

    va_start(ap, fmt);
    length = vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    if (length < 0)
    {
        return -1;
    }

    if ((size_t)length >= sizeof(text))
    {
        length = (int)sizeof(text) - 1;
    }

    return sched_link_send(type, text, (uint32_t)length);
}

int sched_link_send_with_data(uint8_t type, const char *header,
                              const void *data, size_t data_length)
{
    size_t header_length = strlen(header);
    size_t total = header_length + data_length;
    char *frame;
    int result;

    if (total > MAX_FRAME_SIZE)
    {
        errno = EMSGSIZE;
        return -1;
    }

    frame = malloc(total > 0 ? total : 1);
    if (frame == NULL)
    {
        return -1;
    }

    memcpy(frame, header, header_length);
    if (data_length > 0)
    {
        memcpy(frame + header_length, data, data_length);
    }

    result = sched_link_send(type, frame, (uint32_t)total);
    free(frame);

    return result;
}

void wlog(const char *fmt, ...)
{
    char message[3800];
    va_list ap;
    int id = sched_link_worker_id();

    va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);

    if (id > 0)
    {
        log_line("[WORKER %d] %s", id, message);
    }
    else
    {
        log_line("[WORKER] %s", message);
    }
}
