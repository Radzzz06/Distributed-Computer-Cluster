#define _POSIX_C_SOURCE 200809L

#include "runner.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "exec.h"
#include "protocol.h"
#include "sched_link.h"

static pthread_mutex_t runner_mutex = PTHREAD_MUTEX_INITIALIZER;
static int active_count = 0;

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

static void *job_thread(void *arg)
{
    job_t *job = arg;
    worker_exec_result_t *result = malloc(sizeof(*result));
    int status = -1;

    if (result != NULL)
    {
        status = worker_execute_job_with_callback(job, result, send_output,
                                                  NULL);
    }

    send_done(job, result, result != NULL ? status : -1);

    free(result);
    free(job);

    pthread_mutex_lock(&runner_mutex);
    active_count--;
    pthread_mutex_unlock(&runner_mutex);

    return NULL;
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
    pthread_t thread;
    job_t *job = malloc(sizeof(*job));

    if (job == NULL)
    {
        return -1;
    }

    if (parse_assign(payload, length, job) != 0)
    {
        wlog("Ignoring malformed job assignment.");
        free(job);
        return -1;
    }

    wlog("Job %d ASSIGNED, forking...", job->id);

    pthread_mutex_lock(&runner_mutex);
    active_count++;
    pthread_mutex_unlock(&runner_mutex);

    if (pthread_create(&thread, NULL, job_thread, job) != 0)
    {
        pthread_mutex_lock(&runner_mutex);
        active_count--;
        pthread_mutex_unlock(&runner_mutex);

        sched_link_send_text(MSG_JOB_DONE, "%d %s 0\n%s", job->id,
                             JOB_RESULT_FAIL, "Worker could not start a job thread");
        free(job);
        return -1;
    }

    pthread_detach(thread);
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
