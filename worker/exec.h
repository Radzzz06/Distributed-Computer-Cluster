
#ifndef WORKER_EXEC_H
#define WORKER_EXEC_H

#include "../common/types.h"

typedef struct
{
    int exit_code;
    int term_signal;
    int timed_out;
} worker_exec_result_t;

/*
 * Execute a job in a separate process.
 * Returns 0 if execution was successfully monitored, -1 on system error.
 */
int worker_execute_job(const job_t *job, worker_exec_result_t *result);

#endif
