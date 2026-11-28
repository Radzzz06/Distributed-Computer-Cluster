// WAITING if all deps COMPLETED then QUEUED
// WAITING if any dep FAILED / FAILED_PERMANENT / CANCELLED, then CANCELLED (and cascade)

#include "dependencies.h"
#include "events.h"
#include "log.h"
#include "outbuf.h"
#include "queue.h"    
#include "sched.h"     

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int is_failure(job_state_t s)
{
    return s == JOB_FAILED || s == JOB_FAILED_PERMANENT || s == JOB_CANCELLED;
}

// Adds a dependency once (skips duplicates), returns -1 if the list is full
static int add_dep(job_t *job, int dep_id)
{
    for (int i = 0; i < job->ndeps; i++) 
    {
        if (job->deps[i] == dep_id) return 0;
    }
    if (job->ndeps >= MAX_DEPS) return -1;
    job->deps[job->ndeps++] = dep_id;
    return 0;
}

int deps_parse(const char *list, job_t *job, char *err, size_t err_size)
{
    char copy[256];
    snprintf(copy, sizeof(copy), "%s", list);
    job->ndeps = 0;

    char *save = NULL;
    char *item = strtok_r(copy, ",", &save);

    while (item != NULL) 
    {
        if (item[0] == 'g') 
        {
            int group = atoi(item + 1);
            int found = 0;

            for (int i = 0; i < jobs_count(); i++)
            {
                job_t *other = jobs_at(i);
                if (other->group_id == group && other->id != job->id) 
                {
                    found = 1;
                    if (add_dep(job, other->id) != 0)
                    {
                        snprintf(err, err_size, "Too many dependencies (max %d).", MAX_DEPS);
                        return -1;
                    }
                }
            }
            if (group <= 0 || !found) 
            {
                snprintf(err, err_size, "Group %s does not exist.", item + 1);
                return -1;
            }
        } 
        else 
        {
            // single job id
            int dep_id = atoi(item);
            if (dep_id <= 0 || dep_id == job->id || jobs_find(dep_id) == NULL)
            {
                snprintf(err, err_size, "Job %s does not exist.", item);
                return -1;
            }
            if (add_dep(job, dep_id) != 0) 
            {
                snprintf(err, err_size, "Too many dependencies (max %d).", MAX_DEPS);
                return -1;
            }
        }
        item = strtok_r(NULL, ",", &save);
    }
    return 0;
}

job_state_t deps_initial_state(const job_t *job)
{
    int all_done = 1;

    for (int i = 0; i < job->ndeps; i++) 
    {
        job_t *dep = jobs_find(job->deps[i]);
        if (dep == NULL || is_failure(dep->state)) 
        {
            return JOB_CANCELLED;   // can never be satisfied
        }
        if (dep->state != JOB_COMPLETED) 
        {
            all_done = 0;
        }
    }
    return all_done ? JOB_QUEUED : JOB_WAITING;
}

// See if this job list dep_id as a dependency
static int depends_on(const job_t *job, int dep_id)
{
    for (int i = 0; i < job->ndeps; i++) 
    {
        if (job->deps[i] == dep_id) return 1;
    }
    return 0;
}

void deps_on_job_finished(const job_t *finished)
{
    for (int i = 0; i < jobs_count(); i++) 
    {
        job_t *job = jobs_at(i);

        if (job->state != JOB_WAITING || !depends_on(job, finished->id)) 
        {
            continue;
        }

        if (is_failure(finished->state)) 
        {
            // A dependency failed, this job can never run
            job->state = JOB_CANCELLED;
            snprintf(job->reason, sizeof(job->reason), "dependency Job %d %s",finished->id, events_job_state_name(finished->state));

            log_line("[SCHEDULER] Job %d WAITING -> CANCELLED (%s)", job->id, job->reason);
            events_job(job, "Job %d WAITING -> CANCELLED (%s).", job->id, job->reason);
            outbuf_job_finished(job);

            // Cascade, anything waiting on THIS job gets cancelled too
            deps_on_job_finished(job);
            continue;
        }

        if (finished->state == JOB_COMPLETED && deps_initial_state(job) == JOB_QUEUED) 
        {
            // Every dependency is COMPLETED now
            job->state = JOB_QUEUED;
            job->queued_time = time(NULL); // aging starts from now
            queue_push(job);

            log_line("[SCHEDULER] Job %d WAITING -> QUEUED (dependencies satisfied)", job->id);
            events_job(job, "Job %d moved from WAITING to QUEUED (dependency satisfied).", job->id);
            sched_request_pass();
        }
    }
}
