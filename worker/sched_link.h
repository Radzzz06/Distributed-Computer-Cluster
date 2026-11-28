#ifndef WORKER_SCHED_LINK_H
#define WORKER_SCHED_LINK_H

#include <stddef.h>
#include <stdint.h>

/*
 * The worker's one TCP connection to the scheduler.
 *
 * Several threads send on it (main loop, heartbeat thread, one thread per
 * job), so every send goes through a mutex and a whole frame is written at
 * once. Only the main thread reads from it.
 */

/* Start using fd as the scheduler connection. */
void sched_link_attach(int fd);

/* Stop using the connection: wakes up blocked senders and closes the fd. */
void sched_link_detach(void);

/* 1 while a connection is attached. */
int sched_link_is_up(void);

/* The fd attached right now, or -1. Only the main thread reads from it. */
int sched_link_fd(void);

/* Worker ID given by the scheduler (0 before registration). */
void sched_link_set_worker_id(int worker_id);
int sched_link_worker_id(void);

/* Send one frame. Returns 0 on success, -1 if the link is down or broken. */
int sched_link_send(uint8_t type, const void *payload, uint32_t length);

/* Send a frame whose payload is formatted text. */
int sched_link_send_text(uint8_t type, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Send a frame made of a text header followed by raw bytes. */
int sched_link_send_with_data(uint8_t type, const char *header,
                              const void *data, size_t data_length);

/*
 * Log one line through log_line() with the worker tag:
 * "[WORKER]" before registration, "[WORKER <id>]" after.
 */
void wlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
