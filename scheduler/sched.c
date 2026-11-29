#include "sched.h"
#include "events.h"
#include "queue.h"
#include "workers.h"

static sched_algo_t algo = ALGO_FIFO;
static int pass_requested = 0;

// fifo or priority, picked once at start up
void sched_init(sched_algo_t a){
    algo = a;
}

// name for the start up log
const char *sched_algo_name(void){
    return algo == ALGO_PRIORITY ? "PRIORITY" : "FIFO";
}

// ask for a pass on the next loop
void sched_request_pass(void){
    pass_requested = 1;
}

// priority after aging
int sched_effective_prio(const job_t *job){
    if (algo != ALGO_PRIORITY) return job->priority;
    // every 10 s in the queue improves the priority by one, down to 1
    int waited = (int)(time(NULL) - job->queued_time);
    int prio = job->priority - waited / AGING_INTERVAL_SEC;
    return prio < 1 ? 1 : prio;
}

// sort order for step 1 of the pass
static int compare_jobs(const void *a, const void *b){
    const job_t *x = *(job_t *const *)a;
    const job_t *y = *(job_t *const *)b;
    if (algo == ALGO_PRIORITY) {
        int px = sched_effective_prio(x), py = sched_effective_prio(y);
        if (px != py) return px - py;
    }
    // lower id = submitted earlier
    return x->id - y->id;
}

// enough free cores, ram and gpus
static int fits(const worker_t *w, const job_t *job){
    return w->free_cores >= job->cores && w->free_ram_mb >= job->ram_mb && w->free_gpus >= job->gpus;
}

// step 2: alive, connected and it fits
static int qualifies(const worker_t *w, const job_t *job){
    return w->id != 0 && w->state == WORKER_ALIVE && w->fd >= 0 && fits(w, job);
}

// 1 if worker a should be chosen over worker b
static int better_worker(const worker_t *a, const worker_t *b){
    if ((int)a->cpu_load != (int)b->cpu_load) return a->cpu_load < b->cpu_load;
    if (a->njobs != b->njobs) return a->njobs < b->njobs;
    return a->id < b->id;
}

// why win was picked over other, for the log
static void describe_choice(const worker_t *win, const worker_t *other, char *buf, size_t size){
    if ((int)win->cpu_load != (int)other->cpu_load)
        snprintf(buf, size, "CPU %d%% vs %d%%", (int)win->cpu_load, (int)other->cpu_load);
    else if (win->njobs != other->njobs)
        snprintf(buf, size, "%d running jobs vs %d", win->njobs, other->njobs);
    else
        snprintf(buf, size, "tie, lower ID");
}

// job ended or moved, give its resources back
void sched_release_resources(job_t *job){
    worker_t *w = worker_find(job->worker_id);
    if (w == NULL) return;
    w->free_cores += job->cores;
    w->free_ram_mb += job->ram_mb;
    w->free_gpus += job->gpus;
    if (w->njobs > 0) w->njobs--;
}

// marks the job running and sends it to the worker
static void start_job(job_t *job, worker_t *w){
    queue_remove(job->id);
    job->state = JOB_RUNNING;
    job->worker_id = w->id;
    job->start_time = time(NULL);
    job->excluded_worker = 0;

    w->free_cores -= job->cores;
    w->free_ram_mb -= job->ram_mb;
    w->free_gpus -= job->gpus;
    w->njobs++;

    char head[256];
    snprintf(head, sizeof(head), "%d %d %d %d %d %s %s\n", job->id, job->cores, job->ram_mb, job->gpus,
             job->timeout_s, job->binary_hash[0] ? job->binary_hash : "-", job->user);
    workers_send_text(w, MSG_JOB_ASSIGN, "%s%s", head, job->cmd);

    log_line("[SCHEDULER] Job %d QUEUED -> RUNNING on Worker %d", job->id, w->id);
    if (job->attempts > 0)
        events_job(job, "Job %d (attempt %d) RUNNING on Worker %d.", job->id, job->attempts + 1, w->id);
    else
        events_job(job, "Job %d RUNNING on Worker %d.", job->id, w->id);
}

// steps 2 and 3 of the pass. returns 1 if the job was started.
static int match_and_start(job_t *job){
    worker_t *best = NULL, *second = NULL;

    for (int i = 0; i < MAX_WORKERS; i++) {
        worker_t *w = &workers[i];
        if (!qualifies(w, job)) continue;
        if (best == NULL || better_worker(w, best)) {
            second = best;
            best = w;
        } else if (second == NULL || better_worker(w, second)) {
            second = w;
        }
    }
    if (best == NULL) return 0;

    if (second != NULL) {
        char why[128];
        describe_choice(best, second, why, sizeof(why));
        log_line("[SCHEDULER] Job %d -> Worker %d (chosen over %d: %s)", job->id, best->id, second->id, why);
    } else {
        log_line("[SCHEDULER] Job %d -> Worker %d (only qualifying worker)", job->id, best->id);
    }
    start_job(job, best);
    return 1;
}

// one scheduling pass over the queued jobs
static void run_pass(void){
    job_t *order[MAX_JOBS];
    int n = 0;

    // step 1: order the queued jobs
    for (int i = 0; i < queue_len(); i++) {
        job_t *job = queue_at(i);
        if (job != NULL && job->state == JOB_QUEUED) order[n++] = job;
    }
    qsort(order, (size_t)n, sizeof(order[0]), compare_jobs);

    for (int i = 0; i < n; i++) {
        job_t *job = order[i];
        if (match_and_start(job)) continue;

        // step 4: no worker qualifies
        if (algo == ALGO_FIFO) break;
    }
}

// called every loop, runs at most one pass
void sched_run_if_needed(void){
    if (!pass_requested) return;
    pass_requested = 0;
    run_pass();
}
