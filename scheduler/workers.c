#include "workers.h"
#include "cache.h"
#include "checkpoint.h"
#include "dependencies.h"
#include "events.h"
#include "outbuf.h"
#include "queue.h"
#include "sched.h"

worker_t workers[MAX_WORKERS];
static int next_worker_id = FIRST_WORKER_ID;

// seconds on a clock that never jumps
static double mono_now(void){
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

// state name for logs and nodes
const char *worker_state_name(worker_state_t s){
    switch (s) {
    case WORKER_ALIVE:     return "ALIVE";
    case WORKER_SUSPECTED: return "SUSPECTED";
    case WORKER_DEAD:      return "DEAD";
    case WORKER_DRAINING:  return "DRAINING";
    }
    return "?";
}

// worker with this id, or null
worker_t *worker_find(int id){
    if (id <= 0) return NULL;
    for (int i = 0; i < MAX_WORKERS; i++) {
        if (workers[i].id == id) return &workers[i];
    }
    return NULL;
}

// free slot, or the slot of the oldest dead worker
static worker_t *alloc_slot(void){
    worker_t *dead = NULL;
    for (int i = 0; i < MAX_WORKERS; i++) {
        if (workers[i].id == 0) return &workers[i];
        if (workers[i].state == WORKER_DEAD && (dead == NULL || workers[i].id < dead->id)) dead = &workers[i];
    }
    return dead;
}

// sends a frame on the worker's connection
int workers_send(worker_t *w, uint8_t type, const void *payload, uint32_t len){
    conn_t *c = conn_by_fd(w->fd);
    if (c == NULL) return -1;
    return conn_send(c, type, payload, len);
}

// workers_send with a printf style payload
int workers_send_text(worker_t *w, uint8_t type, const char *fmt, ...){
    char buf[MAX_TEXT_PAYLOAD];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    return workers_send(w, type, buf, (uint32_t)n);
}

// first message of a worker: its capacity
void workers_register(conn_t *c, const register_msg_t *m){
    if (m->cores == 0 || m->ram_mb == 0 || m->cores > 4096 || m->ram_mb > 100000000 || m->gpus > 1024) {
        conn_send_text(c, MSG_ERROR, "Worker capacity out of range (1-4096 cores, 1-100000000 MB RAM, 0-1024 GPUs).");
        conn_close(c);
        return;
    }
    worker_t *w = alloc_slot();
    if (w == NULL) {
        conn_send_text(c, MSG_ERROR, "Cluster is full (%d workers).", MAX_WORKERS);
        conn_close(c);
        return;
    }

    memset(w, 0, sizeof(*w));
    w->id = next_worker_id++;
    w->fd = c->fd;
    w->state = WORKER_ALIVE;
    w->cores = w->free_cores = (int)m->cores;
    w->ram_mb = w->free_ram_mb = (int)m->ram_mb;
    w->gpus = w->free_gpus = (int)m->gpus;
    w->last_heartbeat = time(NULL);
    w->last_seen = mono_now();

    c->kind = CONN_WORKER;
    c->worker_id = w->id;

    register_ok_msg_t ok = { .worker_id = (uint32_t)w->id };
    conn_send(c, MSG_REGISTER_OK, &ok, sizeof(ok));
    log_line("[SCHEDULER] Worker %d connected. Cores: %d, RAM: %dMB, GPU: %d", w->id, w->cores, w->ram_mb, w->gpus);
}

// hb <cpu_load> <njobs>\nt <job_id> <ram_mb> <page_faults> <cpu_ms> (one line per running job)
static void handle_heartbeat(worker_t *w, char *text){
    w->last_heartbeat = time(NULL);
    w->last_seen = mono_now();
    w->missed_heartbeats = 0;
    if (w->state == WORKER_SUSPECTED) {
        w->state = WORKER_ALIVE;
        log_line("[SCHEDULER] Worker %d SUSPECTED -> ALIVE (heartbeat received)", w->id);
    }

    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
        int load, count, id, ram;
        long faults, cpu_ms;
        if (sscanf(line, "HB %d %d", &load, &count) == 2) {
            w->cpu_load = load;
        } else if (sscanf(line, "T %d %d %ld %ld", &id, &ram, &faults, &cpu_ms) == 4) {
            job_t *job = jobs_find(id);
            if (job == NULL || job->worker_id != w->id || job->state != JOB_RUNNING) continue;
            job->tel_ram_mb = ram;
            job->tel_page_faults = faults;
            job->tel_cpu_ms = cpu_ms;
            if (ram > job->peak_ram_mb) job->peak_ram_mb = ram;
        }
    }
    sched_request_pass();
}

// <job_id>\n<raw output>
static void handle_output(worker_t *w, const char *text, uint32_t len){
    const char *nl = memchr(text, '\n', len);
    if (nl == NULL) return;
    job_t *job = jobs_find(atoi(text));
    if (job == NULL || job->worker_id != w->id) return;
    outbuf_append(job, nl + 1, len - (size_t)(nl + 1 - text));
}

// final state: log, event, logs -f footer, dependencies
static void finish_job(job_t *job, job_state_t state, const char *reason){
    job->state = state;
    snprintf(job->reason, sizeof(job->reason), "%s", reason);

    if (state == JOB_COMPLETED) {
        log_line("[SCHEDULER] Job %d RUNNING -> COMPLETED on Worker %d", job->id, job->worker_id);
        events_job(job, "Job %d COMPLETED successfully.", job->id);
    } else {
        log_line("[SCHEDULER] Job %d RUNNING -> %s (%s)", job->id, events_job_state_name(state), reason);
        events_job(job, "Job %d %s. Reason: %s.", job->id, events_job_state_name(state), reason);
    }
    outbuf_job_finished(job);
    deps_on_job_finished(job);
}

// <job_id> <ok|fail|killed> <kill_reason> <peak_ram_mb>\n<diagnosis>
static void handle_done(worker_t *w, char *text){
    int id, kill_reason = 0, peak_mb = 0;
    char result[16];
    if (sscanf(text, "%d %15s %d %d", &id, result, &kill_reason, &peak_mb) < 2) return;
    char *nl = strchr(text, '\n');
    const char *diagnosis = nl ? nl + 1 : "";

    job_t *job = jobs_find(id);
    if (job == NULL || job->worker_id != w->id) {
        log_line("[SCHEDULER] Worker %d reported unknown Job %d, ignoring", w->id, id);
        return;
    }
    // resources are held while running, or while a cancel kill is in flight
    int holding = job->state == JOB_RUNNING || (job->state == JOB_CANCELLED && job->kill_pending);
    if (!holding) return;

    sched_release_resources(job);
    // short jobs can end before any heartbeat, so the final report has the peak too
    if (peak_mb > job->peak_ram_mb) job->peak_ram_mb = peak_mb;

    if (job->state == JOB_CANCELLED) {
        job->kill_pending = 0;
        log_line("[SCHEDULER] Job %d kill confirmed by Worker %d", id, w->id);
    } else if (strcmp(result, JOB_RESULT_KILLED) == 0 && kill_reason == KILL_PREEMPT) {
        // a preemption is not a fault, so no attempt is used
        job->state = JOB_QUEUED;
        queue_push(job);
        log_line("[SCHEDULER] Job %d RUNNING -> QUEUED (preempted by Job %d)", id, job->hold_for_job);
        events_job(job, "Job %d preempted by a priority 1 job, moved back to QUEUED.", id);
    } else if (strcmp(result, JOB_RESULT_KILLED) == 0 && kill_reason == KILL_MIGRATE) {
        // migration is not a fault either, no attempt used
        job->state = JOB_QUEUED;
        queue_push(job);
        log_line("[SCHEDULER] Job %d RUNNING -> QUEUED (migrated off Worker %d)", id, w->id);
        if (job->ckpt_num > 0)
            events_job(job, "Job %d stopped on Worker %d and moved back to QUEUED; it resumes from checkpoint #%d.", id, w->id, job->ckpt_num);
        else
            events_job(job, "Job %d stopped on Worker %d and moved back to QUEUED; it restarts from the beginning.", id, w->id);
    } else if (strcmp(result, JOB_RESULT_OK) == 0) {
        finish_job(job, JOB_COMPLETED, "");
    } else {
        finish_job(job, JOB_FAILED, diagnosis[0] ? diagnosis : "unknown failure");
    }
    job->kill_pending = 0;
    sched_request_pass();
}

// every message from a registered worker
void workers_handle_msg(conn_t *c, uint8_t type, char *text, uint32_t len){
    worker_t *w = worker_find(c->worker_id);
    if (w == NULL) return;

    switch (type) {
    case MSG_HEARTBEAT:  handle_heartbeat(w, text); break;
    case MSG_JOB_OUTPUT: handle_output(w, text, len); break;
    case MSG_JOB_DONE:   handle_done(w, text); break;
    case MSG_BINARY_MISSING: cache_handle_missing(w, text); break;
    case MSG_CACHE_REPORT:   cache_handle_report(w, text); break;
    case MSG_CHECKPOINT_DATA: checkpoint_store(w, text, len); break;
    case MSG_DRAIN_NOTICE:
        if (w->state != WORKER_DRAINING) {
            log_line("[SCHEDULER] Worker %d %s -> DRAINING (drain started on the worker)", w->id, worker_state_name(w->state));
            w->state = WORKER_DRAINING;
        }
        break;
    default:
        log_line("[SCHEDULER] Worker %d sent unhandled message type %d", w->id, type);
    }
}

// socket closed, missed heartbeats decide if it is dead
void workers_conn_closed(conn_t *c){
    worker_t *w = worker_find(c->worker_id);
    if (w == NULL) return;
    w->fd = -1;

    // a drained worker leaving is not a failure, its jobs are done
    if (w->state == WORKER_DRAINING && w->njobs == 0) {
        w->state = WORKER_DEAD;
        log_line("[SCHEDULER] Worker %d DRAINING -> DEAD (drained and disconnected)", w->id);
    }
}

// running -> lost -> queued, or FAILED_PERMANENT after MAX_ATTEMPTS
static void rescue_job(job_t *job){
    if (job->state == JOB_CANCELLED) {
        job->kill_pending = 0;
        return;
    }
    if (job->kill_pending == KILL_PREEMPT || job->kill_pending == KILL_MIGRATE) {
        // it was being moved anyway, so this costs no attempt
        job->kill_pending = 0;
        job->state = JOB_QUEUED;
        queue_push(job);
        log_line("[SCHEDULER] Job %d RUNNING -> QUEUED (worker died during preempt/migrate)", job->id);
        return;
    }

    job->state = JOB_LOST;
    job->attempts++;
    if (job->attempts >= MAX_ATTEMPTS) {
        char why[64];
        snprintf(why, sizeof(why), "worker died on all %d attempts", MAX_ATTEMPTS);
        finish_job(job, JOB_FAILED_PERMANENT, why);
        return;
    }
    job->state = JOB_QUEUED;
    queue_push(job);
    log_line("[SCHEDULER] Job %d RUNNING -> LOST -> QUEUED (attempt %d of %d lost)", job->id, job->attempts, MAX_ATTEMPTS);
    events_job(job, "Job %d (attempt %d) moved back to QUEUED.", job->id, job->attempts);
}

// three missed heartbeats: rescue its jobs
static void mark_dead(worker_t *w){
    log_line("[SCHEDULER] Worker %d -> DEAD (%d missed heartbeats)", w->id, HEARTBEAT_MISSES_DEAD);
    events_worker(w->id, "WARNING: Worker %d DEAD.", w->id);
    w->state = WORKER_DEAD;

    for (int i = 0; i < jobs_count(); i++) {
        job_t *job = jobs_at(i);
        int on_worker = job->worker_id == w->id &&
                        (job->state == JOB_RUNNING || (job->state == JOB_CANCELLED && job->kill_pending));
        if (on_worker) rescue_job(job);
    }
    w->njobs = 0;
    w->free_cores = w->cores;
    w->free_ram_mb = w->ram_mb;
    w->free_gpus = w->gpus;

    // if it is still connected (frozen laptop), make it re-register
    conn_close(conn_by_fd(w->fd));
    sched_request_pass();
}

// counts missed heartbeats, called every loop
void workers_check_heartbeats(void){
    double now = mono_now();

    for (int i = 0; i < MAX_WORKERS; i++) {
        worker_t *w = &workers[i];
        if (w->id == 0 || w->state == WORKER_DEAD) continue;

        // half a second of slack so a slightly late heartbeat is not a miss
        int missed = (int)((now - w->last_seen - 0.5) / HEARTBEAT_INTERVAL_SEC);
        if (missed <= w->missed_heartbeats) continue;
        w->missed_heartbeats = missed;

        if (missed >= HEARTBEAT_MISSES_DEAD) {
            mark_dead(w);
        } else if (w->state == WORKER_ALIVE) {
            w->state = WORKER_SUSPECTED;
            log_line("[SCHEDULER] Worker %d ALIVE -> SUSPECTED (missed heartbeat)", w->id);
            events_worker(w->id, "WARNING: Worker %d SUSPECTED (missed heartbeat).", w->id);
        }
    }
}

// cores of every worker that is not dead
int workers_total_cores(void){
    int total = 0;
    for (int i = 0; i < MAX_WORKERS; i++) {
        if (workers[i].id != 0 && workers[i].state != WORKER_DEAD) total += workers[i].cores;
    }
    return total;
}
