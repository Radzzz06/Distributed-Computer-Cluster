#include "sched.h"
#include "cache.h"
#include "checkpoint.h"
#include "events.h"
#include "queue.h"
#include "workers.h"

static sched_algo_t algo = ALGO_FIFO;
static int pass_requested = 0;

// cores held by each user's running jobs, rebuilt at the start of every pass
typedef struct {
    char user[MAX_USER_LEN];
    int  cores;
} user_usage_t;

static user_usage_t usage[MAX_JOBS];
static int nusage = 0;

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

// effective priority each queued job had at the last pass, so a promotion is logged once
static int last_prio[MAX_JOBS + 1];

// log every aging promotion (priority only)
static void log_aging(job_t **order, int n){
    if (algo != ALGO_PRIORITY) return;
    for (int i = 0; i < n; i++) {
        job_t *job = order[i];
        if (job->id < 1 || job->id > MAX_JOBS) continue;
        int prio = sched_effective_prio(job);
        if (prio < job->priority && prio != last_prio[job->id]) {
            int waited = (int)(time(NULL) - job->queued_time);
            log_line("[SCHEDULER] Job %d aged: priority %d -> %d (waited %ds)", job->id, job->priority, prio, waited);
        }
        last_prio[job->id] = prio;
    }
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

// 1 if worker a should be chosen over worker b:
// idle > binary cached > lower cpu > fewer jobs
static int better_worker(const worker_t *a, const worker_t *b, const job_t *job){
    int idle_a = a->njobs == 0, idle_b = b->njobs == 0;
    if (idle_a != idle_b) return idle_a;
    int cached_a = cache_worker_has(a, job->binary_hash), cached_b = cache_worker_has(b, job->binary_hash);
    if (cached_a != cached_b) return cached_a;
    if ((int)a->cpu_load != (int)b->cpu_load) return a->cpu_load < b->cpu_load;
    if (a->njobs != b->njobs) return a->njobs < b->njobs;
    return a->id < b->id;
}

// why win was picked over other, for the log
static void describe_choice(const worker_t *win, const worker_t *other, const job_t *job, char *buf, size_t size){
    int idle_w = win->njobs == 0, idle_o = other->njobs == 0;
    int cached_w = cache_worker_has(win, job->binary_hash), cached_o = cache_worker_has(other, job->binary_hash);

    if (idle_w != idle_o)
        snprintf(buf, size, "idle vs busy");
    else if (cached_w != cached_o)
        snprintf(buf, size, "binary cached vs not cached, both %s", idle_w ? "idle" : "busy");
    else if ((int)win->cpu_load != (int)other->cpu_load)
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

// cores held by this user's running jobs
static int *user_cores(const char *user){
    for (int i = 0; i < nusage; i++) {
        if (strcmp(usage[i].user, user) == 0) return &usage[i].cores;
    }
    snprintf(usage[nusage].user, MAX_USER_LEN, "%s", user);
    usage[nusage].cores = 0;
    return &usage[nusage++].cores;
}

// rebuilds the per user core counts
static void count_user_cores(void){
    nusage = 0;
    for (int i = 0; i < jobs_count(); i++) {
        job_t *job = jobs_at(i);
        if (job->state == JOB_RUNNING) *user_cores(job->user) += job->cores;
    }
}

// more than 50% of the cores of all non-dead workers (exactly 50% is fine)
static int over_quota(const char *user){
    return *user_cores(user) * 2 > workers_total_cores();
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
    *user_cores(job->user) += job->cores;

    // after the worker is chosen: saved checkpoint first, then the program
    // (or "already cached"), then the assignment itself
    checkpoint_push(job, w);
    cache_send_binary(job, w);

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
        if (best == NULL || better_worker(w, best, job)) {
            second = best;
            best = w;
        } else if (second == NULL || better_worker(w, second, job)) {
            second = w;
        }
    }
    if (best == NULL) return 0;

    // a migrated job avoids the worker it left, if another one qualifies
    if (second != NULL && best->id == job->excluded_worker) {
        log_line("[SCHEDULER] Job %d -> Worker %d (chosen over %d: job was migrated off it)", job->id, second->id, best->id);
        start_job(job, second);
        return 1;
    }

    if (second != NULL) {
        char why[128];
        describe_choice(best, second, job, why, sizeof(why));
        log_line("[SCHEDULER] Job %d -> Worker %d (chosen over %d: %s)", job->id, best->id, second->id, why);
    } else {
        log_line("[SCHEDULER] Job %d -> Worker %d (only qualifying worker)", job->id, best->id);
    }
    start_job(job, best);
    return 1;
}

// victims: lowest priority (highest number) first, newest first among equals
static int compare_victims(const void *a, const void *b){
    const job_t *x = *(job_t *const *)a;
    const job_t *y = *(job_t *const *)b;
    if (x->priority != y->priority) return y->priority - x->priority;
    return y->id - x->id;
}

// finds preemptible jobs on w to kill so job fits. returns how many, or -1 if impossible.
static int pick_victims(worker_t *w, const job_t *job, job_t **victims){
    if (w->id == 0 || w->state != WORKER_ALIVE || w->fd < 0) return -1;
    if (w->cores < job->cores || w->ram_mb < job->ram_mb || w->gpus < job->gpus) return -1;

    job_t *candidates[MAX_JOBS];
    int n = 0;
    for (int i = 0; i < jobs_count(); i++) {
        job_t *j = jobs_at(i);
        if (j->state == JOB_RUNNING && j->worker_id == w->id && j->preemptible && !j->kill_pending) candidates[n++] = j;
    }
    qsort(candidates, (size_t)n, sizeof(candidates[0]), compare_victims);

    // take victims one by one until the job fits, and no more
    int cores = w->free_cores, ram = w->free_ram_mb, gpus = w->free_gpus;
    int count = 0;
    while (cores < job->cores || ram < job->ram_mb || gpus < job->gpus) {
        if (count == n) return -1;
        cores += candidates[count]->cores;
        ram += candidates[count]->ram_mb;
        gpus += candidates[count]->gpus;
        victims[count] = candidates[count];
        count++;
    }
    return count;
}

// step 4a: a priority 1 job with no match kills just enough preemptible jobs
static void try_preempt(job_t *job){
    for (int i = 0; i < jobs_count(); i++) {
        job_t *j = jobs_at(i);
        if (j->hold_for_job == job->id && j->kill_pending == KILL_PREEMPT) return; // kills already on the way
    }

    job_t *best[MAX_JOBS], *victims[MAX_JOBS];
    int best_count = -1;
    worker_t *best_worker = NULL;

    for (int i = 0; i < MAX_WORKERS; i++) {
        int count = pick_victims(&workers[i], job, victims);
        if (count > 0 && (best_count < 0 || count < best_count)) {
            best_count = count;
            best_worker = &workers[i];
            memcpy(best, victims, (size_t)count * sizeof(victims[0]));
        }
    }
    if (best_worker == NULL) return;

    for (int i = 0; i < best_count; i++) {
        job_t *v = best[i];
        v->kill_pending = KILL_PREEMPT;
        v->hold_for_job = job->id;
        workers_send_text(best_worker, MSG_KILL, "%d %d", v->id, KILL_PREEMPT);
        log_line("[SCHEDULER] Job %d preempts Job %d (priority %d) on Worker %d", job->id, v->id, v->priority, best_worker->id);
    }
}

// preempted jobs wait until the priority 1 job that took their place has started
static int held_back(job_t *job){
    if (job->hold_for_job == 0) return 0;
    job_t *holder = jobs_find(job->hold_for_job);
    if (holder != NULL && holder->state == JOB_QUEUED) return 1;
    job->hold_for_job = 0;   // it started, was cancelled or failed: release the hold
    return 0;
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
    log_aging(order, n);
    qsort(order, (size_t)n, sizeof(order[0]), compare_jobs);
    count_user_cores();

    for (int i = 0; i < n; i++) {
        job_t *job = order[i];
        if (held_back(job)) continue;

        // user quota: skip a user over 50% if another user (not over quota) is waiting
        if (over_quota(job->user)) {
            job_t *other = NULL;
            for (int k = 0; k < n && other == NULL; k++) {
                job_t *o = order[k];
                if (o->state == JOB_QUEUED && strcmp(o->user, job->user) != 0 && !over_quota(o->user)) other = o;
            }
            if (other != NULL) {
                if (job->quota_logged_for != other->id) {
                    log_line("[SCHEDULER] Skipping Job %d (user %s, quota exceeded) in favor of Job %d (user %s)",
                             job->id, job->user, other->id, other->user);
                    job->quota_logged_for = other->id;
                }
                continue;
            }
        }
        if (match_and_start(job)) continue;

        // step 4: no worker qualifies
        if (job->priority == 1) try_preempt(job);
        if (algo == ALGO_FIFO) break;
    }
}

// called every loop, runs at most one pass
void sched_run_if_needed(void){
    if (!pass_requested) return;
    pass_requested = 0;
    run_pass();
}
