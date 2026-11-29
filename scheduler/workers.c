#include "workers.h"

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

// every message from a registered worker
void workers_handle_msg(conn_t *c, uint8_t type, char *text, uint32_t len){
    (void)c; (void)text; (void)len;
    log_line("[SCHEDULER] Worker %d sent unhandled message type %d", c->worker_id, type);
}

// socket closed, missed heartbeats decide if it is dead
void workers_conn_closed(conn_t *c){
    worker_t *w = worker_find(c->worker_id);
    if (w != NULL) w->fd = -1;
}

// counts missed heartbeats, called every loop
void workers_check_heartbeats(void){}

// cores of every worker that is not dead
int workers_total_cores(void){
    int total = 0;
    for (int i = 0; i < MAX_WORKERS; i++) {
        if (workers[i].id != 0 && workers[i].state != WORKER_DEAD) total += workers[i].cores;
    }
    return total;
}
