#include "queue.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static job_t *all_jobs[MAX_JOBS];
static int njobs = 0;
static int next_job_id = 1;

// job ids waiting to run. new submissions stop at MAX_QUEUE, but jobs the
// scheduler puts back itself (lost, preempted, migrated) always fit.
static int queued[MAX_JOBS];
static int nqueued = 0;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;

// makes a new job from tmpl and gives it the next id
job_t *jobs_create(const job_t *tmpl){
    if (njobs >= MAX_JOBS) return NULL;

    job_t *job = calloc(1, sizeof(*job));
    if (job == NULL) return NULL;

    if (tmpl != NULL) *job = *tmpl;
    job->id = next_job_id++;
    job->submit_time = time(NULL);
    job->queued_time = job->submit_time;
    job->out_buf = NULL;
    job->out_len = 0;

    all_jobs[njobs++] = job;
    return job;
}

// job with this id, or null
job_t *jobs_find(int id){
    // ids start at 1 and are never reused, so the table is sorted by id
    if (id <= 0 || id > njobs) return NULL;
    return all_jobs[id - 1];
}

// how many jobs exist
int jobs_count(void){
    return njobs;
}

// i-th job in the table
job_t *jobs_at(int i){
    if (i < 0 || i >= njobs) return NULL;
    return all_jobs[i];
}

// 1 when a new submission must get queue full
int queue_is_full(void){
    pthread_mutex_lock(&queue_lock);
    int full = nqueued >= MAX_QUEUE;
    pthread_mutex_unlock(&queue_lock);
    return full;
}

// adds a job once, jobs we put back always fit
int queue_push(job_t *job){
    int result = 0;

    pthread_mutex_lock(&queue_lock);
    for (int i = 0; i < nqueued; i++) {
        if (queued[i] == job->id) {
            pthread_mutex_unlock(&queue_lock);
            return 0;
        }
    }
    if (nqueued < MAX_JOBS) queued[nqueued++] = job->id;
    else result = -1;
    pthread_mutex_unlock(&queue_lock);

    job->queued_time = time(NULL);
    return result;
}

// takes a job out of the queue
void queue_remove(int job_id){
    pthread_mutex_lock(&queue_lock);
    for (int i = 0; i < nqueued; i++) {
        if (queued[i] == job_id) {
            memmove(&queued[i], &queued[i + 1], (size_t)(nqueued - i - 1) * sizeof(int));
            nqueued--;
            break;
        }
    }
    pthread_mutex_unlock(&queue_lock);
}

// how many jobs are waiting
int queue_len(void){
    pthread_mutex_lock(&queue_lock);
    int n = nqueued;
    pthread_mutex_unlock(&queue_lock);
    return n;
}

// i-th waiting job
job_t *queue_at(int i){
    pthread_mutex_lock(&queue_lock);
    int id = (i >= 0 && i < nqueued) ? queued[i] : 0;
    pthread_mutex_unlock(&queue_lock);
    return jobs_find(id);
}
