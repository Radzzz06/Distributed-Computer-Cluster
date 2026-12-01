#ifndef CRON_H
#define CRON_H

#include "types.h"

#include <stddef.h>

// Returns the template id, or -1 if the template list is full
int cron_register(const job_t *tmpl, int every_s, char *reply, size_t reply_size);

// Puts a fresh copy of every due template in the queue
void cron_tick(void);

// Handles "crons" and "cancel-cron <id>". Returns 1 if the line was one of them
int cron_handle_cmd(int fd, const char *user, const char *line);

#endif
