#include "cron.h"
#include "cache.h"
#include "events.h"
#include "log.h"
#include "protocol.h"
#include "queue.h"
#include "sched.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static cron_t crons[MAX_CRONS];
static int ncrons = 0;

int cron_register(const job_t *tmpl, int every_s, char *reply, size_t reply_size)
{
    if (ncrons >= MAX_CRONS)
    {
        snprintf(reply, reply_size, "Too many cron templates (max %d).", MAX_CRONS);
        return -1;
    }

    cron_t *cron = &crons[ncrons];
    memset(cron, 0, sizeof(*cron));
    cron->id = ncrons + 1;
    cron->every_s = every_s;
    cron->next_run = time(NULL); // the first copy goes in right away
    cron->tmpl = *tmpl;
    ncrons++;

    log_line("[SCHEDULER] Cron %d registered by %s: every %ds, %s", cron->id, tmpl->user, every_s, tmpl->cmd);
    snprintf(reply, reply_size, "Cron template registered (every %ds).\nTemplate ID assigned: %d", every_s, cron->id);
    sched_request_pass();
    return cron->id;
}

// Drops one copy of the template into the normal job queue
static void inject(cron_t *cron)
{
    if (queue_is_full())
    {
        log_line("[SCHEDULER] Cron %d skipped a run: queue full", cron->id);
        events_send_to_owner(cron->tmpl.user, "Cron %d skipped a run: the job queue is full.", cron->id);
        return;
    }

    job_t *job = jobs_create(&cron->tmpl);
    if (job == NULL)
    {
        return;
    }
    job->state = JOB_QUEUED;
    cache_prepare_job(job);
    queue_push(job);
    cron->runs++;

    log_line("[SCHEDULER] Cron %d injected Job %d (run #%d)", cron->id, job->id, cron->runs);
    events_job(job, "Cron %d injected Job %d (run #%d).", cron->id, job->id, cron->runs);
    sched_request_pass();
}

void cron_tick(void)
{
    time_t now = time(NULL);

    for (int i = 0; i < ncrons; i++)
    {
        cron_t *cron = &crons[i];
        if (cron->cancelled || now < cron->next_run)
        {
            continue;
        }

        // Runs even if the previous copy is still going
        inject(cron);
        cron->next_run += cron->every_s;
        if (cron->next_run <= now)
        {
            cron->next_run = now + cron->every_s; // we fell behind, don't fire a burst
        }
    }
}

static void list_crons(int fd)
{
    char out[MAX_TEXT_PAYLOAD];
    int len = snprintf(out, sizeof(out), "%-5s%-10s%-7s%-12s%s\n", "ID", "Every", "Runs", "User", "Command");
    int shown = 0;

    for (int i = 0; i < ncrons && len < (int)sizeof(out) - MAX_CMD_LEN - 64; i++)
    {
        cron_t *cron = &crons[i];
        if (cron->cancelled)
        {
            continue;
        }
        char every[16];
        snprintf(every, sizeof(every), "%ds", cron->every_s);
        len += snprintf(out + len, sizeof(out) - (size_t)len, "%-5d%-10s%-7d%-12s%s\n", cron->id, every, cron->runs, cron->tmpl.user, cron->tmpl.cmd);
        shown++;
    }

    if (shown == 0)
    {
        snprintf(out + len, sizeof(out) - (size_t)len, "(no cron templates)\n");
    }
    events_reply(fd, "%s", out);
}

int cron_handle_cmd(int fd, const char *user, const char *line)
{
    if (strcmp(line, "crons") == 0)
    {
        list_crons(fd);
        return 1;
    }

    if (strncmp(line, "cancel-cron ", 12) != 0)
    {
        return 0;
    }

    int id = atoi(line + 12);
    if (id < 1 || id > ncrons)
    {
        events_error(fd, "Cron template %d does not exist.", id);
        return 1;
    }

    cron_t *cron = &crons[id - 1];
    if (cron->cancelled)
    {
        events_error(fd, "Cron template %d is already cancelled.", id);
        return 1;
    }

    // Stops future copies only, queued or running copies are left alone
    cron->cancelled = 1;
    log_line("[SCHEDULER] Cron %d cancelled by %s after %d run(s)", id, user, cron->runs);
    events_reply(fd, "Cron template %d cancelled. Jobs it already started are not affected.", id);
    return 1;
}
