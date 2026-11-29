#ifndef OUTBUF_H
#define OUTBUF_H

#include "conn.h"
#include "types.h"

#include <stddef.h>

// Per-job output buffer (last 64 KB) and "logs -f" subscribers

// Adds output from the worker and forwards it to everyone following the job
void outbuf_append(job_t *job, const char *data, size_t len);

// Job reached a final state: send the "finished" flag to followers and stop following
void outbuf_job_finished(const job_t *job);

// Handles "logs <id>", "logs <id> -f" and "unfollow <id>". Returns 1 if it was one of them
int outbuf_handle_cmd(conn_t *c, const char *line);

#endif
