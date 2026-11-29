#ifndef SCHED_QUEUE_H
#define SCHED_QUEUE_H

#include "../common/types.h"

// every job the scheduler knows about, looked up by id
job_t *jobs_create(const job_t *tmpl);
job_t *jobs_find(int id);
int    jobs_count(void);
job_t *jobs_at(int i);

// the bounded queue of queued jobs (MAX_QUEUE entries for new submissions)
int    queue_is_full(void);
int    queue_push(job_t *job);
void   queue_remove(int job_id);
int    queue_len(void);
job_t *queue_at(int i);

#endif
