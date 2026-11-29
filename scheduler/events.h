#ifndef EVENTS_H
#define EVENTS_H

#include "types.h"


// Name of a job state
const char *events_job_state_name(job_state_t state);

// Sends one event line to every client logged in as user
void events_send_to_owner(const char *user, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Sends an event to the owner of this job
void events_job(const job_t *job, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Sends a warning to every user who has a job running on this worker
void events_worker(int worker_id, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Answer to a command, to the client on this socket
void events_reply(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void events_error(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#endif
