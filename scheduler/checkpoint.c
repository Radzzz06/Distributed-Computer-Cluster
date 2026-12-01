#include "checkpoint.h"
#include "queue.h"
#include "workers.h"

// indexed by job id - 1, like the job table
static char  *ckpt_data[MAX_JOBS];
static size_t ckpt_len[MAX_JOBS];

// keeps only the newest checkpoint of a job
void checkpoint_store(worker_t *w, const char *payload, uint32_t len){
    const char *nl = memchr(payload, '\n', len);
    if (nl == NULL) return;

    job_t *job = jobs_find(atoi(payload));
    if (job == NULL || job->worker_id != w->id) return;

    size_t size = len - (size_t)(nl + 1 - payload);
    if (size > MAX_CHECKPOINT_SIZE) {
        log_line("[SCHEDULER] Job %d checkpoint too big (%zu bytes), ignored", job->id, size);
        return;
    }

    char *copy = malloc(size > 0 ? size : 1);
    if (copy == NULL) return;
    memcpy(copy, nl + 1, size);

    // only the latest one is kept
    free(ckpt_data[job->id - 1]);
    ckpt_data[job->id - 1] = copy;
    ckpt_len[job->id - 1] = size;

    job->ckpt_num++;
    job->ckpt_size = (long)size;
    job->ckpt_time = time(NULL);
    log_line("[SCHEDULER] Job %d checkpoint #%d saved (%zu bytes) from Worker %d", job->id, job->ckpt_num, size, w->id);
}

// sends the saved checkpoint before the job starts again
void checkpoint_push(const job_t *job, worker_t *w){
    char *data = ckpt_data[job->id - 1];
    if (data == NULL) return;

    size_t size = ckpt_len[job->id - 1];
    char head[48];
    int hlen = snprintf(head, sizeof(head), "%d %d\n", job->id, job->ckpt_num);

    char *frame = malloc((size_t)hlen + size);
    if (frame == NULL) return;
    memcpy(frame, head, (size_t)hlen);
    memcpy(frame + hlen, data, size);
    workers_send(w, MSG_CHECKPOINT_PUSH, frame, (uint32_t)(hlen + size));
    free(frame);

    log_line("[SCHEDULER] Job %d: sent checkpoint #%d (%zu bytes) -> Worker %d", job->id, job->ckpt_num, size, w->id);
}
