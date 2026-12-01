#ifndef SCHED_CHECKPOINT_H
#define SCHED_CHECKPOINT_H

#include "../common/types.h"

// latest checkpoint of each job, kept in memory

// MSG_CHECKPOINT_DATA from the worker: "<job_id> <ckpt_num>\n<raw bytes>"
void checkpoint_store(worker_t *w, const char *payload, uint32_t len);

// sends the saved checkpoint (if any) to the worker the job is starting on
void checkpoint_push(const job_t *job, worker_t *w);

#endif
