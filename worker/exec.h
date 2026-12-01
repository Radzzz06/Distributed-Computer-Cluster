#ifndef WORKER_EXEC_H
#define WORKER_EXEC_H

#include "../common/types.h"

#include <stddef.h>
#include <stdint.h>

typedef int (*worker_output_callback_t)(
    int job_id,
    const char *data,
    size_t length,
    void *context);

typedef struct
{
    int exit_code;
    int term_signal;
    int timed_out;
    int memory_limit_exceeded;
    int cancelled;
    int kill_reason;    /* KILL_CANCEL, KILL_PREEMPT or KILL_MIGRATE */

    uint64_t current_memory_usage_mb;
    uint64_t peak_memory_usage_mb;
    uint64_t page_faults;
    double cpu_usage_percent;

    char failure_reason[128];

    char output[OUTPUT_BUF_SIZE];
    size_t output_len;
    int output_truncated;
} worker_exec_result_t;

/* Called with the contents of each new checkpoint the job writes. */
typedef void (*worker_checkpoint_callback_t)(
    int job_id,
    const char *data,
    size_t length,
    void *context);

/* Files that come with a job. Any field may be NULL. */
typedef struct
{
    const char *binary_path;    /* cached program to copy into the job dir */

    const char *checkpoint_data;    /* checkpoint to resume from */
    size_t checkpoint_length;

    worker_checkpoint_callback_t checkpoint_callback;
    void *checkpoint_context;
} worker_job_files_t;

/*
 * Execute a job, capture its output, and enforce its timeout.
 * Returns 0 if execution was monitored successfully, -1 on system error.
 */
int worker_execute_job(const job_t *job, worker_exec_result_t *result);

/*
 * Execute a job and forward newly available output through a callback.
 */
int worker_execute_job_with_callback(
    const job_t *job,
    worker_exec_result_t *result,
    worker_output_callback_t callback,
    void *context);

/* Latest resource sample of one running job (for heartbeats). */
typedef struct
{
    int job_id;
    uint64_t memory_mb;
    uint64_t page_faults;
    uint64_t cpu_ms;
} worker_job_usage_t;

/*
 * Copy the telemetry of up to max running jobs into list.
 * Returns how many jobs were copied.
 */
int worker_list_job_usage(worker_job_usage_t *list, int max);

/*
 * Like worker_execute_job_with_callback(), but also places the job's files
 * (the transferred program) in its directory before it starts.
 */
int worker_execute_job_with_files(
    const job_t *job,
    const worker_job_files_t *files,
    worker_exec_result_t *result,
    worker_output_callback_t callback,
    void *context);

/*
 * Request cancellation of a currently executing job.
 * Returns 0 if cancellation was requested, -1 if the job is not active.
 */
int worker_cancel_job(int job_id);

/*
 * Kill a running job for a reason from kill_reason_t. KILL_MIGRATE sends
 * SIGTERM first and SIGKILL after MIGRATE_GRACE_SEC; the others SIGKILL.
 * Returns 0 if the kill was requested, -1 if the job is not active.
 */
int worker_kill_job(int job_id, int reason);

#endif
