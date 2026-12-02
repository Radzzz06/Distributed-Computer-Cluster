#include "cache.h"
#include "log.h"
#include "protocol.h"
#include "queue.h"
#include "sha256.h"
#include "workers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// First word of the command is the program path
static void program_path(const job_t *job, char *path, size_t size)
{
    size_t used = 0;
    for (const char *p = job->cmd; *p != '\0' && *p != ' ' && used + 1 < size; p++)
    {
        if (*p == '\\' && p[1] != '\0')
        {
            p++;
        }
        path[used++] = *p;
    }
    path[used] = '\0';
}

void cache_prepare_job(job_t *job)
{
    char path[MAX_CMD_LEN];
    struct stat info;

    job->binary_hash[0] = '\0';
    program_path(job, path, sizeof(path));

    // A bare name like "ls" is found through PATH on the worker, nothing to send
    if (strchr(path, '/') == NULL || stat(path, &info) != 0 || !S_ISREG(info.st_mode))
    {
        return;
    }

    // System programs exist on every worker. macOS also kills copies of its
    // signed system binaries (exit 137), so these always run by path
    const char *system_dirs[] = { "/bin/", "/sbin/", "/usr/bin/", "/usr/sbin/", NULL };
    for (int i = 0; system_dirs[i] != NULL; i++)
    {
        if (strncmp(path, system_dirs[i], strlen(system_dirs[i])) == 0) return;
    }

    if (sha256_file_hex(path, job->binary_hash) != 0)
    {
        job->binary_hash[0] = '\0'; // can't read it, the worker runs it by path
    }
}

int cache_worker_has(const worker_t *w, const char *hash)
{
    if (hash[0] == '\0')
    {
        return 0;
    }
    for (int i = 0; i < w->ncached; i++)
    {
        if (strcmp(w->cached[i], hash) == 0) return 1;
    }
    return 0;
}

static void remember_hash(worker_t *w, const char *hash)
{
    if (cache_worker_has(w, hash))
    {
        return;
    }
    if (w->ncached == MAX_CACHED)
    {
        // list is full, forget the oldest one (worst case we send it again)
        memmove(w->cached[0], w->cached[1], (size_t)(MAX_CACHED - 1) * HASH_LEN);
        w->ncached--;
    }
    snprintf(w->cached[w->ncached++], HASH_LEN, "%s", hash);
}

static void forget_hash(worker_t *w, const char *hash)
{
    for (int i = 0; i < w->ncached; i++)
    {
        if (strcmp(w->cached[i], hash) == 0)
        {
            memmove(w->cached[i], w->cached[i + 1], (size_t)(w->ncached - i - 1) * HASH_LEN);
            w->ncached--;
            return;
        }
    }
}

// Reads the program and sends it in BINARY_CHUNK pieces
static void send_file(job_t *job, worker_t *w)
{
    char path[MAX_CMD_LEN];
    program_path(job, path, sizeof(path));

    FILE *f = fopen(path, "rb");
    if (f == NULL)
    {
        log_line("[SCHEDULER] Job %d: cannot read %s any more, worker runs it by path", job->id, path);
        job->binary_hash[0] = '\0';
        return;
    }

    fseek(f, 0, SEEK_END);
    long total = ftell(f);
    fseek(f, 0, SEEK_SET);

    char *data = malloc(total > 0 ? (size_t)total : 1);
    if (data == NULL || fread(data, 1, (size_t)total, f) != (size_t)total)
    {
        fclose(f);
        free(data);
        job->binary_hash[0] = '\0';
        return;
    }
    fclose(f);

    // The file may have changed since submit, so hash what we actually send
    sha256_buffer_hex(data, (size_t)total, job->binary_hash);

    const char *name = strrchr(path, '/') + 1;
    long offset = 0;
    do
    {
        long piece = total - offset;
        if (piece > (long)BINARY_CHUNK) piece = BINARY_CHUNK;

        char header[512];
        int hlen = snprintf(header, sizeof(header), "%d %s %ld %ld %s\n", job->id, job->binary_hash, offset, total, name);

        char *frame = malloc((size_t)hlen + (size_t)piece);
        if (frame == NULL) break;
        memcpy(frame, header, (size_t)hlen);
        memcpy(frame + hlen, data + offset, (size_t)piece);
        workers_send(w, MSG_BINARY_SEND, frame, (uint32_t)(hlen + piece));
        free(frame);

        offset += piece;
    } while (offset < total);

    free(data);
    remember_hash(w, job->binary_hash);
    log_line("[SCHEDULER] Job %d: sent %s (%ld bytes, sha256 %.8s...) -> Worker %d", job->id, path, total, job->binary_hash, w->id);
}

void cache_send_binary(job_t *job, worker_t *w)
{
    if (job->binary_hash[0] == '\0')
    {
        return; // PATH command, no transfer
    }

    if (cache_worker_has(w, job->binary_hash))
    {
        char path[MAX_CMD_LEN];
        program_path(job, path, sizeof(path));
        workers_send_text(w, MSG_BINARY_CACHED, "%d %s", job->id, job->binary_hash);
        log_line("[SCHEDULER] Job %d: %s already cached (sha256 %.8s...) on Worker %d, not sending", job->id, path, job->binary_hash, w->id);
        return;
    }
    send_file(job, w);
}

void cache_handle_missing(worker_t *w, const char *text)
{
    int job_id = 0;
    char hash[HASH_LEN] = "";
    sscanf(text, "%d %64s", &job_id, hash);

    forget_hash(w, hash);

    job_t *job = jobs_find(job_id);
    if (job == NULL || job->worker_id != w->id || job->state != JOB_RUNNING)
    {
        return;
    }
    // Not the job's fault, so no attempt is used: just send the file
    log_line("[SCHEDULER] Job %d: Worker %d lost its cached copy, sending the full file", job_id, w->id);
    send_file(job, w);
}

void cache_handle_report(worker_t *w, const char *text)
{
    char copy[MAX_TEXT_PAYLOAD];
    snprintf(copy, sizeof(copy), "%s", text);

    w->ncached = 0;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save))
    {
        if (strlen(line) == HASH_LEN - 1)
        {
            remember_hash(w, line);
        }
    }
    log_line("[SCHEDULER] Worker %d cache report: %d program(s)", w->id, w->ncached);
}
