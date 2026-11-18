#ifndef WORKER_EXEC_H
#define WORKER_EXEC_H

#include "../common/types.h"

#include <stdint.h>

typedef struct
{
    int exit_code;
    int term_signal;
    int timed_out;

    uint64_t current_memory_usage_mb;
    uint64_t peak_memory_usage_mb;
    uint64_t page_faults;
    double cpu_usage_percent;

    char failure_reason[128];

    char output[OUTPUT_BUF_SIZE];
    size_t output_len;
    int output_truncated;
} worker_exec_result_t;

/*
 * Execute a job, capture its output, and enforce its timeout.
 * Returns 0 if execution was monitored successfully, -1 on system error.
 */
int worker_execute_job(const job_t *job, worker_exec_result_t *result);

#endif
