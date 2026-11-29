#include "cancel.h"
#include "dependencies.h"
#include "events.h"
#include "log.h"
#include "net.h"
#include "outbuf.h"
#include "protocol.h"
#include "queue.h"     
#include "sched.h"      
#include "workers.h"   

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static void release_preempt_hold(int job_id)
{
    for (int i = 0; i < jobs_count(); i++) 
    {
        job_t *job = jobs_at(i);
        if (job->hold_for_job == job_id) 
        {
            job->hold_for_job = 0;
        }
    }
}

// Asks the worker to kill a running job
static void send_kill(const job_t *job)
{
    worker_t *w = worker_find(job->worker_id);
    if (w == NULL || w->state == WORKER_DEAD) 
    {
        return; // worker is gone, nothing to kill
    }

    // Goes through the worker's queued connection, the socket is non-blocking
    workers_send_text(w, MSG_KILL, "%d %d", job->id, KILL_CANCEL);
}

int cancel_job(int job_id, const char *by_user, char *reply, size_t reply_size)
{
    job_t *job = jobs_find(job_id);
    if (job == NULL) 
    {
        snprintf(reply, reply_size, "Job %d does not exist.", job_id);
        return -1;
    }

    job_state_t old = job->state;

    switch (old) 
    {
    case JOB_QUEUED:
    case JOB_LOST:
        queue_remove(job_id);
        log_line("[SCHEDULER] Job %d %s -> CANCELLED (requested by %s)",job_id, events_job_state_name(old), by_user);
        break;

    case JOB_WAITING:
        log_line("[SCHEDULER] Job %d WAITING -> CANCELLED (requested by %s)", job_id, by_user);
        break;

    case JOB_RUNNING:
        send_kill(job);
        job->kill_pending = 1;
        log_line("[SCHEDULER] Job %d RUNNING -> CANCELLED (kill sent, requested by %s)",job_id, by_user);
        break;

    default:
        snprintf(reply, reply_size, "Job %d already finished (%s), nothing to cancel.",job_id, events_job_state_name(old));
        return -1;
    }

    job->state = JOB_CANCELLED;
    snprintf(job->reason, sizeof(job->reason), "cancelled by %s", by_user);

    // The owner gets the event, even if someone else cancelled it
    events_job(job, "Job %d %s -> CANCELLED (requested by %s).",job_id, events_job_state_name(old), by_user);

    outbuf_job_finished(job); // end any "logs -f" on this job
    release_preempt_hold(job_id);
    deps_on_job_finished(job); // cascade to jobs waiting on this one
    sched_request_pass(); // resources/queue changed

    snprintf(reply, reply_size, "Job %d cancelled (was %s).", job_id, events_job_state_name(old));
    return 0;
}

int cancel_handle_cmd(int fd, const char *user, const char *line)
{
    if (strncmp(line, "cancel ", 7) != 0)
    {
        return 0;   // not our command ("cancel-cron" has no space after "cancel")
    }

    int job_id = atoi(line + 7);
    char reply[256];

    if (cancel_job(job_id, user, reply, sizeof(reply)) == 0) 
    {
        events_reply(fd, "%s", reply);
    } else 
    {
        events_error(fd, "%s", reply);
    }
    return 1;
}
