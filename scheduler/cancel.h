#ifndef CANCEL_H
#define CANCEL_H

#include <stddef.h>

// Job cancellation, scheduler side

// Cancels a job in any active state. Writes a message for the user into reply.Returns 0 if cancelled, -1 if not possible (unknown id, already finished).
int cancel_job(int job_id, const char *by_user, char *reply, size_t reply_size);

// Handles "cancel <id>". Returns 1 if the line was a cancel command, else 0.
int cancel_handle_cmd(int fd, const char *user, const char *line);

#endif
