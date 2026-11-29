#include "outbuf.h"
#include "events.h"
#include "log.h"
#include "protocol.h"
#include "queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_final(job_state_t s)
{
    return s == JOB_COMPLETED || s == JOB_FAILED || s == JOB_FAILED_PERMANENT || s == JOB_CANCELLED;
}

// Sends "<job_id> <finished>\n<bytes>" to one client
static void send_log_data(conn_t *c, int job_id, int finished, const char *data, size_t len)
{
    char header[32];
    int hlen = snprintf(header, sizeof(header), "%d %d\n", job_id, finished);

    char *frame = malloc((size_t)hlen + len);
    if (frame == NULL)
    {
        return;
    }
    memcpy(frame, header, (size_t)hlen);
    if (len > 0)
    {
        memcpy(frame + hlen, data, len);
    }
    conn_send(c, MSG_LOG_DATA, frame, (uint32_t)(hlen + len));
    free(frame);
}

void outbuf_append(job_t *job, const char *data, size_t len)
{
    if (len == 0)
    {
        return;
    }

    if (job->out_buf == NULL)
    {
        job->out_buf = malloc(OUTPUT_BUF_SIZE);
        if (job->out_buf == NULL)
        {
            return;
        }
        job->out_len = 0;
    }

    // Keep only the newest OUTPUT_BUF_SIZE bytes
    if (len >= OUTPUT_BUF_SIZE)
    {
        memcpy(job->out_buf, data + len - OUTPUT_BUF_SIZE, OUTPUT_BUF_SIZE);
        job->out_len = OUTPUT_BUF_SIZE;
    }
    else
    {
        if (job->out_len + len > OUTPUT_BUF_SIZE)
        {
            size_t drop = job->out_len + len - OUTPUT_BUF_SIZE;
            memmove(job->out_buf, job->out_buf + drop, job->out_len - drop);
            job->out_len -= drop;
        }
        memcpy(job->out_buf + job->out_len, data, len);
        job->out_len += len;
    }

    // Live output for "logs -f"
    for (int i = 0; i < MAX_CONNS; i++)
    {
        conn_t *c = conns[i];
        if (c != NULL && !c->dead && c->kind == CONN_CLIENT && c->follow_job == job->id)
        {
            send_log_data(c, job->id, 0, data, len);
        }
    }
}

void outbuf_job_finished(const job_t *job)
{
    for (int i = 0; i < MAX_CONNS; i++)
    {
        conn_t *c = conns[i];
        if (c != NULL && !c->dead && c->kind == CONN_CLIENT && c->follow_job == job->id)
        {
            send_log_data(c, job->id, 1, NULL, 0);
            c->follow_job = 0;
        }
    }
}

int outbuf_handle_cmd(conn_t *c, const char *line)
{
    int job_id = 0;
    char flag[8] = "";

    if (sscanf(line, "unfollow %d", &job_id) == 1)
    {
        // No reply: the client already went back to its prompt
        if (c->follow_job == job_id)
        {
            c->follow_job = 0;
            log_line("[SCHEDULER] Client '%s' stopped following Job %d logs", c->user, job_id);
        }
        return 1;
    }

    if (strncmp(line, "logs ", 5) != 0)
    {
        return 0;
    }

    int n = sscanf(line, "logs %d %7s", &job_id, flag);
    job_t *job = jobs_find(job_id);
    if (n < 1 || job == NULL)
    {
        events_error(c->fd, "Job %d does not exist.", job_id);
        return 1;
    }

    const char *data = job->out_buf;
    size_t len = job->out_len;

    if (n == 2 && strcmp(flag, "-f") == 0)
    {
        log_line("[SCHEDULER] Client '%s' following Job %d logs", c->user, job_id);

        // Send what we have so far, then live output until the job ends
        int done = is_final(job->state);
        send_log_data(c, job_id, done, data, len);
        c->follow_job = done ? 0 : job_id;
        return 1;
    }

    if (len == 0)
    {
        const char *none = "(no output yet)\n";
        send_log_data(c, job_id, 1, none, strlen(none));
    }
    else
    {
        send_log_data(c, job_id, 1, data, len);
    }
    return 1;
}
