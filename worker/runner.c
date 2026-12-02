#define _POSIX_C_SOURCE 200809L

#include "runner.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cache.h"
#include "exec.h"
#include "protocol.h"
#include "sched_link.h"
#include "sha256.h"

/* One assigned job and the cached program it runs from (if any). */
typedef struct
{
    job_t job;
    char binary_path[PATH_MAX];
    int checkpoints_sent;

    char *checkpoint;           /* checkpoint to resume from, or NULL */
    size_t checkpoint_length;
} run_t;

/* A checkpoint the scheduler pushed for a job that is about to start. */
typedef struct
{
    int job_id;
    char *data;
    size_t length;
} pushed_checkpoint_t;

#define MAX_PENDING 64

static pthread_mutex_t runner_mutex = PTHREAD_MUTEX_INITIALIZER;
static int active_count = 0;

/*
 * Jobs whose program has not arrived yet. Only the main thread touches
 * this list, so it needs no lock.
 */
static run_t *pending[MAX_PENDING];
static int pending_count = 0;

static pushed_checkpoint_t pushed[MAX_PENDING];
static int pushed_count = 0;

static void free_run(run_t *run)
{
    free(run->checkpoint);
    free(run);
}

int runner_active_count(void)
{
    int count;

    pthread_mutex_lock(&runner_mutex);
    count = active_count;
    pthread_mutex_unlock(&runner_mutex);

    return count;
}

/* Forward new output to the scheduler: "<job_id>\n<raw bytes>". */
static int send_output(int job_id, const char *data, size_t length,
                       void *context)
{
    char header[32];
    (void)context;

    snprintf(header, sizeof(header), "%d\n", job_id);

    /* A dropped link must not stop the job; the reconnect code handles it. */
    sched_link_send_with_data(MSG_JOB_OUTPUT, header, data, length);
    return 0;
}

/*
 * Send MSG_JOB_DONE: "<job_id> <result> <kill_reason> <peak_ram_mb>\n<diagnosis>".
 * The peak matters for short jobs that end before any heartbeat.
 */
static void send_done(const job_t *job, const worker_exec_result_t *result,
                      int exec_status)
{
    const char *outcome = JOB_RESULT_FAIL;
    int kill_reason = 0;
    char diagnosis[256];

    if (exec_status != 0)
    {
        snprintf(diagnosis, sizeof(diagnosis),
                 "Worker could not start the job: %s", strerror(errno));
    }
    else
    {
        snprintf(diagnosis, sizeof(diagnosis), "%s", result->failure_reason);

        if (result->cancelled)
        {
            outcome = JOB_RESULT_KILLED;
            kill_reason = result->kill_reason;
        }
        else if (result->timed_out)
        {
            kill_reason = KILL_TIMEOUT;
        }
        else if (result->exit_code == 0 && result->term_signal == 0 &&
                 !result->memory_limit_exceeded)
        {
            outcome = JOB_RESULT_OK;
        }
    }

    if (strcmp(outcome, JOB_RESULT_OK) == 0)
    {
        wlog("Job %d COMPLETED.", job->id);
    }
    else if (strcmp(outcome, JOB_RESULT_KILLED) == 0)
    {
        wlog("Job %d killed (%s).", job->id, diagnosis);
    }
    else
    {
        wlog("[ERROR] Job %d Failed. Diagnosis: %s.", job->id, diagnosis);
    }

    unsigned long long peak_mb = 0;

    if (result != NULL)
    {
        peak_mb = (unsigned long long)result->peak_memory_usage_mb;
    }

    sched_link_send_text(MSG_JOB_DONE, "%d %s %d %llu\n%s", job->id, outcome,
                         kill_reason, peak_mb, diagnosis);
}

/* Forward a new checkpoint: "<job_id> <ckpt_num>\n<raw bytes>". */
static void send_checkpoint(int job_id, const char *data, size_t length,
                            void *context)
{
    run_t *run = context;
    char header[48];

    run->checkpoints_sent++;
    snprintf(header, sizeof(header), "%d %d\n", job_id,
             run->checkpoints_sent);

    if (sched_link_send_with_data(MSG_CHECKPOINT_DATA, header, data,
                                  length) == 0)
    {
        wlog("Job %d checkpoint #%d sent (%zu bytes).", job_id,
             run->checkpoints_sent, length);
    }
}

static void job_finished(void)
{
    pthread_mutex_lock(&runner_mutex);
    active_count--;
    pthread_mutex_unlock(&runner_mutex);
}

static void *job_thread(void *arg)
{
    run_t *run = arg;
    worker_exec_result_t *result = malloc(sizeof(*result));
    worker_job_files_t files;
    int status = -1;

    memset(&files, 0, sizeof(files));
    files.checkpoint_callback = send_checkpoint;
    files.checkpoint_context = run;
    files.checkpoint_data = run->checkpoint;
    files.checkpoint_length = run->checkpoint_length;

    if (run->binary_path[0] != '\0')
    {
        files.binary_path = run->binary_path;
    }

    if (result != NULL)
    {
        status = worker_execute_job_with_files(&run->job, &files, result,
                                               send_output, NULL);
    }

    send_done(&run->job, result, result != NULL ? status : -1);

    if (run->binary_path[0] != '\0')
    {
        cache_release(run->job.binary_hash);
    }

    free(result);
    free_run(run);
    job_finished();

    return NULL;
}

/* Report a job that never got to start, and forget it. */
static void fail_unstarted(run_t *run, const char *outcome, int kill_reason,
                           const char *diagnosis)
{
    wlog("Job %d not started: %s.", run->job.id, diagnosis);
    sched_link_send_text(MSG_JOB_DONE, "%d %s %d 0\n%s", run->job.id, outcome,
                         kill_reason, diagnosis);
    free_run(run);
    job_finished();
}

static void start_run(run_t *run)
{
    pthread_t thread;

    wlog("Job %d ASSIGNED, forking...", run->job.id);

    if (run->binary_path[0] != '\0')
    {
        cache_mark_used(run->job.binary_hash);
    }

    if (pthread_create(&thread, NULL, job_thread, run) != 0)
    {
        if (run->binary_path[0] != '\0')
        {
            cache_release(run->job.binary_hash);
        }
        fail_unstarted(run, JOB_RESULT_FAIL, 0,
                       "Worker could not start a job thread");
        return;
    }

    pthread_detach(thread);
}

/* Start every waiting job whose program is now in the cache. */
static void start_waiting_jobs(const char *hash)
{
    int i = 0;

    while (i < pending_count)
    {
        run_t *run = pending[i];

        if (strcmp(run->job.binary_hash, hash) != 0 ||
            cache_find(hash, run->binary_path, sizeof(run->binary_path)) != 0)
        {
            i++;
            continue;
        }

        pending[i] = pending[--pending_count];
        start_run(run);
    }
}

/* Parse "<id> <cores> <ram_mb> <gpus> <timeout_s> <hash> <user>\n<cmd>". */
static int parse_assign(const char *payload, uint32_t length, job_t *job)
{
    char header[256];
    const char *newline = memchr(payload, '\n', length);
    size_t header_length;
    size_t command_length;

    if (newline == NULL)
    {
        return -1;
    }

    header_length = (size_t)(newline - payload);
    command_length = length - header_length - 1;

    if (header_length >= sizeof(header) || command_length == 0 ||
        command_length >= sizeof(job->cmd))
    {
        return -1;
    }

    memcpy(header, payload, header_length);
    header[header_length] = '\0';

    memset(job, 0, sizeof(*job));

    if (sscanf(header, "%d %d %d %d %d %64s %31s", &job->id, &job->cores,
               &job->ram_mb, &job->gpus, &job->timeout_s, job->binary_hash,
               job->user) != 7 || job->id <= 0)
    {
        return -1;
    }

    /* "-" means the command is run by name, nothing was transferred. */
    if (strcmp(job->binary_hash, "-") == 0)
    {
        job->binary_hash[0] = '\0';
    }

    memcpy(job->cmd, newline + 1, command_length);
    job->cmd[command_length] = '\0';
    return 0;
}

int runner_handle_assign(const char *payload, uint32_t length)
{
    run_t *run = calloc(1, sizeof(*run));

    if (run == NULL)
    {
        return -1;
    }

    if (parse_assign(payload, length, &run->job) != 0)
    {
        wlog("Ignoring malformed job assignment.");
        free(run);
        return -1;
    }

    pthread_mutex_lock(&runner_mutex);
    active_count++;
    pthread_mutex_unlock(&runner_mutex);

    /* The scheduler sends a saved checkpoint just before the assignment. */
    for (int i = 0; i < pushed_count; i++)
    {
        if (pushed[i].job_id == run->job.id)
        {
            run->checkpoint = pushed[i].data;
            run->checkpoint_length = pushed[i].length;
            pushed[i] = pushed[--pushed_count];
            wlog("Job %d will resume from its checkpoint (%zu bytes).",
                 run->job.id, run->checkpoint_length);
            break;
        }
    }

    /* A PATH command, or a program we already have: start right away. */
    if (run->job.binary_hash[0] == '\0' ||
        cache_find(run->job.binary_hash, run->binary_path,
                   sizeof(run->binary_path)) == 0)
    {
        start_run(run);
        return 0;
    }

    if (pending_count >= MAX_PENDING)
    {
        fail_unstarted(run, JOB_RESULT_FAIL, 0, "Too many jobs waiting");
        return -1;
    }

    wlog("Job %d ASSIGNED, waiting for its program to arrive.", run->job.id);
    pending[pending_count++] = run;
    return 0;
}

int runner_handle_binary(const char *payload, uint32_t length)
{
    char header[512];
    char hash[SHA256_HEX_LEN];
    char name[256];
    int job_id;
    long offset;
    long total;
    const char *newline = memchr(payload, '\n', length);
    size_t header_length;

    if (newline == NULL ||
        (header_length = (size_t)(newline - payload)) >= sizeof(header))
    {
        return -1;
    }

    memcpy(header, payload, header_length);
    header[header_length] = '\0';

    if (sscanf(header, "%d %64s %ld %ld %255s", &job_id, hash, &offset,
               &total, name) != 5)
    {
        wlog("Ignoring malformed program transfer.");
        return -1;
    }

    int stored = cache_store_chunk(hash, name, offset, total, newline + 1,
                                   length - header_length - 1);

    if (stored == 1)
    {
        wlog("Stored program %s (%ld bytes) in the cache.", name, total);
        start_waiting_jobs(hash);
    }
    else if (stored < 0)
    {
        /* Fail every job that was waiting for this program. */
        for (int i = pending_count - 1; i >= 0; i--)
        {
            if (strcmp(pending[i]->job.binary_hash, hash) == 0)
            {
                run_t *run = pending[i];
                pending[i] = pending[--pending_count];
                fail_unstarted(run, JOB_RESULT_FAIL, 0,
                               "Program transfer failed");
            }
        }
    }

    return stored < 0 ? -1 : 0;
}

int runner_handle_cached(const char *payload, uint32_t length)
{
    char text[128];
    char hash[SHA256_HEX_LEN];
    char path[PATH_MAX];
    int job_id;

    if (length >= sizeof(text))
    {
        return -1;
    }

    memcpy(text, payload, length);
    text[length] = '\0';

    if (sscanf(text, "%d %64s", &job_id, hash) != 2)
    {
        return -1;
    }

    /* The scheduler thinks we have it; if the file is gone, say so. */
    if (cache_find(hash, path, sizeof(path)) != 0)
    {
        wlog("Job %d: cached program is missing, asking for the full file.",
             job_id);
        sched_link_send_text(MSG_BINARY_MISSING, "%d %s", job_id, hash);
    }

    return 0;
}

int runner_handle_kill(const char *payload, uint32_t length)
{
    char text[64];
    int job_id;
    int reason;

    if (length >= sizeof(text))
    {
        return -1;
    }

    memcpy(text, payload, length);
    text[length] = '\0';

    if (sscanf(text, "%d %d", &job_id, &reason) != 2)
    {
        wlog("Ignoring malformed kill request.");
        return -1;
    }

    if (worker_kill_job(job_id, reason) != 0)
    {
        /* Maybe it is still waiting for its program. */
        for (int i = 0; i < pending_count; i++)
        {
            if (pending[i]->job.id == job_id)
            {
                run_t *run = pending[i];
                pending[i] = pending[--pending_count];
                fail_unstarted(run, JOB_RESULT_KILLED, reason,
                               "Killed before it started");
                return 0;
            }
        }

        wlog("Kill for Job %d ignored: it is not running here.", job_id);
        return -1;
    }

    wlog("Job %d kill requested (%s).", job_id,
         reason == KILL_MIGRATE ? "migrate" :
         reason == KILL_PREEMPT ? "preempt" : "cancel");
    return 0;
}

void runner_stop_all(void)
{
    worker_job_usage_t jobs[256];

    /* Jobs still waiting for a program are simply dropped. */
    while (pending_count > 0)
    {
        free_run(pending[--pending_count]);
        job_finished();
    }

    while (pushed_count > 0)
    {
        free(pushed[--pushed_count].data);
    }

    /* Ask again each round: a job thread may only just have started. */
    while (runner_active_count() > 0)
    {
        int count = worker_list_job_usage(jobs, 256);
        struct timespec delay = {0, 100000000L};

        for (int i = 0; i < count; i++)
        {
            worker_kill_job(jobs[i].job_id, KILL_CANCEL);
        }

        nanosleep(&delay, NULL);
    }
}

int runner_handle_checkpoint(const char *payload, uint32_t length)
{
    char header[64];
    int job_id;
    int number;
    const char *newline = memchr(payload, '\n', length);
    size_t header_length;

    if (newline == NULL ||
        (header_length = (size_t)(newline - payload)) >= sizeof(header))
    {
        return -1;
    }

    memcpy(header, payload, header_length);
    header[header_length] = '\0';

    if (sscanf(header, "%d %d", &job_id, &number) != 2 ||
        pushed_count >= MAX_PENDING)
    {
        return -1;
    }

    size_t data_length = length - header_length - 1;
    char *data = malloc(data_length > 0 ? data_length : 1);

    if (data == NULL)
    {
        return -1;
    }

    memcpy(data, newline + 1, data_length);

    pushed[pushed_count].job_id = job_id;
    pushed[pushed_count].data = data;
    pushed[pushed_count].length = data_length;
    pushed_count++;

    wlog("Received checkpoint #%d for Job %d.", number, job_id);
    return 0;
}
