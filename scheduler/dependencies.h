#ifndef DEPS_H
#define DEPS_H

#include "types.h"

#include <stddef.h>

// Job dependencies and groups

// Returns 0 if ok, -1 if an id/group doesn't exist (message written to err)
int deps_parse(const char *list, job_t *job, char *err, size_t err_size);

// State a new job should start in: QUEUED (no deps or all done), WAITING, or CANCELLED (a dep already failed)
job_state_t deps_initial_state(const job_t *job);

// Call whenever ANY job reaches a final state (COMPLETED, FAILED, FAILED_PERMANENT, CANCELLED), wakes up or cancels the jobs waiting on it
void deps_on_job_finished(const job_t *job);

#endif

