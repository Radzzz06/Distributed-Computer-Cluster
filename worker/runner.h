#ifndef WORKER_RUNNER_H
#define WORKER_RUNNER_H

#include <stdint.h>

/*
 * Jobs assigned by the scheduler. Each job runs in its own thread, which
 * forks the job process, streams its output and sends the final report.
 */

/*
 * Handle MSG_JOB_ASSIGN:
 *   <id> <cores> <ram_mb> <gpus> <timeout_s> <hash> <user>\n<cmd>
 * Returns 0 if the job was started, -1 if the message was bad.
 */
int runner_handle_assign(const char *payload, uint32_t length);

/* Number of jobs that are running right now. */
int runner_active_count(void);

#endif
