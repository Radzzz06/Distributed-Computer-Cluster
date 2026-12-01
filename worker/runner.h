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

/*
 * Handle MSG_BINARY_SEND: "<job_id> <hash> <offset> <total> <name>\n<bytes>".
 * Jobs waiting for this program start once the last chunk is stored.
 */
int runner_handle_binary(const char *payload, uint32_t length);

/*
 * Handle MSG_BINARY_CACHED: "<job_id> <hash>". If the cached file has
 * disappeared, ask the scheduler for the whole file again.
 */
int runner_handle_cached(const char *payload, uint32_t length);

/*
 * Handle MSG_CHECKPOINT_PUSH: "<job_id> <ckpt_num>\n<bytes>". The data is
 * kept until the job is assigned, then placed in its OSN_CHECKPOINT_DIR.
 */
int runner_handle_checkpoint(const char *payload, uint32_t length);

/*
 * Handle MSG_KILL: "<job_id> <reason>".
 * Returns 0 if the job was told to stop, -1 if it is not running here.
 */
int runner_handle_kill(const char *payload, uint32_t length);

/* Number of jobs that are running right now. */
int runner_active_count(void);

/* Kill every running job and wait until all of them have finished. */
void runner_stop_all(void);

#endif
