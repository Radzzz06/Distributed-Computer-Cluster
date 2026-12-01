#include "display.h"
#include "protocol.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// 1 if the last job output we printed ended with '\n'
static int at_line_start = 1;

void display_prompt(void)
{
    printf("client> ");
    fflush(stdout);
}

void display_info(const char *fmt, ...)
{
    va_list ap;

    printf("[Client] ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

void display_help(void)
{
    printf("Commands:\n");
    printf("  nodes                         list all workers\n");
    printf("  submit <binary> [args]        run a job on a worker\n");
    printf("                                -cores N -ram MB -time SEC -prio 1-3      (required)\n");
    printf("                                [-gpu N] [-depends-on 1,g3] [-group N]\n");
    printf("                                [-preemptible] [-every SEC]               (optional)\n");
    printf("  status <job_id>               state of a job\n");
    printf("  logs <job_id> [-f]            output so far (-f keeps following, Ctrl+C stops)\n");
    printf("  cancel <job_id>               cancel a job\n");
    printf("  migrate <job_id>              move a running job to another worker\n");
    printf("  crons                         list recurring jobs\n");
    printf("  cancel-cron <template_id>     stop a recurring job\n");
    printf("  help                          this text\n");
    printf("  exit                          quit the client\n");
fflush(stdout);
}

// Prints len bytes of text, adding a newline if the text didn't end with one
static void print_text(const char *prefix, const char *text, uint32_t len)
{
    if (prefix != NULL) 
    {
        printf("%s", prefix);
    }
    fwrite(text, 1, len, stdout);
    if (len == 0 || text[len - 1] != '\n') 
    {
        printf("\n");
    }
    fflush(stdout);
}

void display_event(const char *text, uint32_t len)
{
    // "\r" moves back over a half-printed "client> " so the event starts cleanly
    printf("\r");
    print_text("[Event] ", text, len);
}

void display_error(const char *text, uint32_t len)
{
    // QUEUE_FULL gets a friendly message
    size_t qlen = strlen(QUEUE_FULL_REPLY);
    if (len >= qlen && strncmp(text, QUEUE_FULL_REPLY, qlen) == 0) 
    {
        display_info("The job queue is full. Job was NOT submitted, try again later.");
        return;
    }
    print_text("[Client] Error: ", text, len);
}

// Short answers that read like client messages get the "[Client]" prefix
static int is_client_style_reply(const char *cmd)
{
    const char *cmds[] = { "submit", "cancel", "migrate", "cancel-cron", NULL };
    for (int i = 0; cmds[i] != NULL; i++) 
    {
        if (strcmp(cmd, cmds[i]) == 0) return 1;
    }
    return 0;
}

void display_reply(const char *text, uint32_t len, const char *last_cmd)
{
    // Replies to "submit" look like "[Client] Job submitted", tables (nodes, crons, status) are printed as they are
    if (!is_client_style_reply(last_cmd)) 
    {
        print_text(NULL, text, len);
        return;
    }

    uint32_t start = 0;
    for (uint32_t i = 0; i <= len; i++)
    {
        if (i == len || text[i] == '\n') 
        {
            if (i > start) 
            {
                printf("[Client] %.*s\n", (int)(i - start), text + start);
            }
            start = i + 1;
        }
    }
    fflush(stdout);
}

int display_log_data(const char *payload, uint32_t len, int *job_id)
{
    // Find the end of the header line
    const char *newline = memchr(payload, '\n', len);
    if (newline == NULL) 
    {
        return -1;
    }

    char header[64];
    size_t hlen = (size_t)(newline - payload);
    if (hlen >= sizeof(header)) 
    {
        return -1;
    }
    memcpy(header, payload, hlen);
    header[hlen] = '\0';

    int finished = 0;
    if (sscanf(header, "%d %d", job_id, &finished) != 2) 
    {
        return -1;
    }

    // Everything after the header is raw output from the job
    const char *data = newline + 1;
    uint32_t dlen = len - (uint32_t)(hlen + 1);
    if (dlen > 0) 
    {
        fwrite(data, 1, dlen, stdout);
        fflush(stdout);
        at_line_start = (data[dlen - 1] == '\n');
    }
    return finished;
}

void display_end_line(void)
{
    if (!at_line_start)
    {
        printf("\n");
        fflush(stdout);
        at_line_start = 1;
    }
}
