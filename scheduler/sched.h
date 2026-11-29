#ifndef SCHED_SCHED_H
#define SCHED_SCHED_H

#include "../common/types.h"

typedef enum { ALGO_FIFO, ALGO_PRIORITY } sched_algo_t;

void sched_init(sched_algo_t algo);
const char *sched_algo_name(void);

// something changed (submit, job done, heartbeat...), run a pass soon
void sched_request_pass(void);
// runs a pass if one was requested
void sched_run_if_needed(void);

int sched_effective_prio(const job_t *job);

// gives the job's cores, ram and gpus back to its worker
void sched_release_resources(job_t *job);

#endif
