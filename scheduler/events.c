#include "events.h"
#include "conn.h"
#include "protocol.h"
#include "queue.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

const char *events_job_state_name(job_state_t state)
{
    switch (state)
    {
    case JOB_QUEUED: 
        return "QUEUED";
    case JOB_WAITING:         
        return "WAITING";
    case JOB_RUNNING:
        return "RUNNING";
    case JOB_COMPLETED:        
        return "COMPLETED";
    case JOB_FAILED:           
        return "FAILED";
    case JOB_FAILED_PERMANENT: 
        return "FAILED_PERMANENT";
    case JOB_CANCELLED:        
        return "CANCELLED";
    case JOB_LOST:             
        return "LOST";
    }
    return "UNKNOWN";
}

// Sends text to all logged in clients with this username
static void send_event_text(const char *user, const char *text)
{
    for (int i = 0; i < MAX_CONNS; i++)
    {
        conn_t *c = conns[i];
        if (c == NULL || c->dead || c->kind != CONN_CLIENT)
        {
            continue;
        }
        if (strcmp(c->user, user) == 0)
        {
            conn_send(c, MSG_EVENT, text, (uint32_t)strlen(text));
        }
    }
}

void events_send_to_owner(const char *user, const char *fmt, ...)
{
    char text[1024];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    send_event_text(user, text);
}

void events_job(const job_t *job, const char *fmt, ...)
{
    char text[1024];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    send_event_text(job->user, text);
}

void events_worker(int worker_id, const char *fmt, ...)
{
    char text[1024];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    // Collect each owner once, so a user with 3 jobs there gets 1 warning
    char users[MAX_CONNS][MAX_USER_LEN];
    int nusers = 0;

    for (int i = 0; i < jobs_count(); i++)
    {
        job_t *job = jobs_at(i);
        if (job->state != JOB_RUNNING || job->worker_id != worker_id)
        {
            continue;
        }

        int seen = 0;
        for (int u = 0; u < nusers; u++)
        {
            if (strcmp(users[u], job->user) == 0) seen = 1;
        }
        if (!seen && nusers < MAX_CONNS)
        {
            snprintf(users[nusers++], MAX_USER_LEN, "%s", job->user);
        }
    }

    for (int u = 0; u < nusers; u++)
    {
        send_event_text(users[u], text);
    }
}

// Finds the client connection that uses this socket
static conn_t *conn_for_fd(int fd)
{
    for (int i = 0; i < MAX_CONNS; i++)
    {
        if (conns[i] != NULL && !conns[i]->dead && conns[i]->fd == fd)
        {
            return conns[i];
        }
    }
    return NULL;
}

void events_reply(int fd, const char *fmt, ...)
{
    char text[MAX_TEXT_PAYLOAD];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    conn_t *c = conn_for_fd(fd);
    if (c != NULL)
    {
        conn_send(c, MSG_CMD_REPLY, text, (uint32_t)strlen(text));
    }
}

void events_error(int fd, const char *fmt, ...)
{
    char text[1024];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    conn_t *c = conn_for_fd(fd);
    if (c != NULL)
    {
        conn_send(c, MSG_ERROR, text, (uint32_t)strlen(text));
    }
}
