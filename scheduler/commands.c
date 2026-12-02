#include "commands.h"
#include "cache.h"
#include "cancel.h"
#include "cron.h"
#include "dependencies.h"
#include "events.h"
#include "outbuf.h"
#include "queue.h"
#include "sched.h"
#include "workers.h"

#define MAX_WORDS 64

// table of all workers
static void cmd_nodes(conn_t *c){
    char out[MAX_TEXT_PAYLOAD];
    int len = snprintf(out, sizeof(out), "Cluster Status\n%-6s%-11s%-21s%-19s%-19s%s\n",
                       "ID", "Status", "Cores (Free/Total)", "RAM (Free/Total)", "GPU (Free/Total)", "Jobs");
    int count = 0;

    for (int i = 0; i < MAX_WORKERS && len < (int)sizeof(out) - 200; i++) {
        worker_t *w = &workers[i];
        if (w->id == 0) continue;
        char cores[32], ram[32], gpu[32];
        snprintf(cores, sizeof(cores), "%d / %d", w->free_cores, w->cores);
        snprintf(ram, sizeof(ram), "%d / %d", w->free_ram_mb, w->ram_mb);
        snprintf(gpu, sizeof(gpu), "%d / %d", w->free_gpus, w->gpus);
        len += snprintf(out + len, sizeof(out) - (size_t)len, "%-6d%-11s%-21s%-19s%-19s%d\n",
                        w->id, worker_state_name(w->state), cores, ram, gpu, w->njobs);
        count++;
    }
    if (count == 0) snprintf(out + len, sizeof(out) - (size_t)len, "(no workers connected)\n");
    conn_send_text(c, MSG_CMD_REPLY, "%s", out);
}

// one of the submit options
static int is_flag(const char *w){
    const char *flags[] = { "-cores", "-ram", "-time", "-prio", "-gpu", "-depends-on",
                            "-group", "-every", "-preemptible", NULL };
    for (int i = 0; flags[i] != NULL; i++) {
        if (strcmp(w, flags[i]) == 0) return 1;
    }
    return 0;
}

// whole number, 0 or more
static int to_int(const char *s, int *out){
    char *end;
    long v = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < 0 || v > 1000000000) return -1;
    *out = (int)v;
    return 0;
}

// submit <binary> [args] -cores n -ram mb -time s -prio p [-gpu n] [-depends-on l] [-group g] [-preemptible] [-every s]
static void cmd_submit(conn_t *c, char *line){
    char *words[MAX_WORDS];
    int n = 0;
    for (char *p = line; *p != '\0' && n < MAX_WORDS; ) {
        while (*p == ' ' || *p == '\t') *p++ = '\0';
        if (*p == '\0') break;
        words[n++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') p += (*p == '\\' && p[1] != '\0') ? 2 : 1;
    }

    job_t tmpl;
    memset(&tmpl, 0, sizeof(tmpl));
    snprintf(tmpl.user, sizeof(tmpl.user), "%s", c->user);

    int i = 1;
    for (; i < n && !is_flag(words[i]); i++) {
        size_t used = strlen(tmpl.cmd);
        snprintf(tmpl.cmd + used, sizeof(tmpl.cmd) - used, "%s%s", used ? " " : "", words[i]);
    }
    if (tmpl.cmd[0] == '\0') {
        conn_send_text(c, MSG_ERROR, "Usage: submit <binary> -cores N -ram MB -time SEC -prio 1-3");
        return;
    }

    int every = 0;
    const char *depends = NULL;
    tmpl.priority = tmpl.cores = tmpl.ram_mb = tmpl.timeout_s = -1;

    for (; i < n; i++) {
        if (strcmp(words[i], "-preemptible") == 0) {
            tmpl.preemptible = 1;
            continue;
        }
        if (!is_flag(words[i]) || i + 1 >= n) {
            conn_send_text(c, MSG_ERROR, "Bad or incomplete option '%s'.", words[i]);
            return;
        }
        const char *flag = words[i];
        const char *value = words[++i];
        if (strcmp(flag, "-depends-on") == 0) {
            depends = value;
            continue;
        }
        int v;
        if (to_int(value, &v) != 0) {
            conn_send_text(c, MSG_ERROR, "%s expects a number, got '%s'.", flag, value);
            return;
        }
        if (strcmp(flag, "-cores") == 0) tmpl.cores = v;
        else if (strcmp(flag, "-ram") == 0) tmpl.ram_mb = v;
        else if (strcmp(flag, "-time") == 0) tmpl.timeout_s = v;
        else if (strcmp(flag, "-prio") == 0) tmpl.priority = v;
        else if (strcmp(flag, "-gpu") == 0) tmpl.gpus = v;
        else if (strcmp(flag, "-group") == 0) tmpl.group_id = v;
        else if (strcmp(flag, "-every") == 0) every = v;
    }

    if (tmpl.cores < 1 || tmpl.ram_mb < 1 || tmpl.timeout_s < 1 || tmpl.priority < 1 || tmpl.priority > 3) {
        conn_send_text(c, MSG_ERROR, "-cores, -ram, -time (all >= 1) and -prio (1-3) are required.");
        return;
    }
    if (every > 0 && depends != NULL) {
        conn_send_text(c, MSG_ERROR, "-every cannot be combined with -depends-on.");
        return;
    }
    char err[128];
    if (depends != NULL && deps_parse(depends, &tmpl, err, sizeof(err)) != 0) {
        conn_send_text(c, MSG_ERROR, "%s", err);
        return;
    }
    if (every > 0) {
        // a template, not a job: the cron module makes the copies
        char reply[256];
        if (cron_register(&tmpl, every, reply, sizeof(reply)) < 0) conn_send_text(c, MSG_ERROR, "%s", reply);
        else conn_send_text(c, MSG_CMD_REPLY, "%s", reply);
        return;
    }
    if (queue_is_full()) {
        log_line("[SCHEDULER] Job from %s rejected: queue full (%d jobs)", c->user, MAX_QUEUE);
        conn_send_text(c, MSG_ERROR, QUEUE_FULL_REPLY);
        return;
    }

    job_t *job = jobs_create(&tmpl);
    if (job == NULL) {
        conn_send_text(c, MSG_ERROR, "Scheduler job table is full.");
        return;
    }
    job->state = deps_initial_state(job);
    cache_prepare_job(job);
    log_line("[SCHEDULER] Job %d SUBMITTED by %s (%s)", job->id, c->user, events_job_state_name(job->state));

    if (job->state == JOB_QUEUED) {
        queue_push(job);
        sched_request_pass();
        conn_send_text(c, MSG_CMD_REPLY, "Job submitted.\nJob ID assigned: %d", job->id);
    } else if (job->state == JOB_WAITING) {
        char list[128] = "";
        for (int d = 0; d < job->ndeps; d++) {
            size_t used = strlen(list);
            snprintf(list + used, sizeof(list) - used, "%s%d", d ? ", " : "", job->deps[d]);
        }
        conn_send_text(c, MSG_CMD_REPLY, "Job submitted (WAITING on Job %s).\nJob ID assigned: %d", list, job->id);
    } else {
        snprintf(job->reason, sizeof(job->reason), "a dependency already failed");
        conn_send_text(c, MSG_CMD_REPLY, "Job submitted but CANCELLED: a dependency already failed.\nJob ID assigned: %d", job->id);
    }
}

// state, owner, telemetry and checkpoint of one job
static void cmd_status(conn_t *c, int id){
    job_t *job = jobs_find(id);
    if (job == NULL) {
        conn_send_text(c, MSG_ERROR, "Job %d does not exist.", id);
        return;
    }

    char out[2048];
    int len = snprintf(out, sizeof(out), "[Job %d] Status: %s\n[Job %d] User: %s\n[Job %d] Command: %s\n",
                       id, events_job_state_name(job->state), id, job->user, id, job->cmd);
    len += snprintf(out + len, sizeof(out) - (size_t)len, "[Job %d] Priority: %d (effective %d)%s\n",
                    id, job->priority, job->state == JOB_QUEUED ? sched_effective_prio(job) : job->priority,
                    job->preemptible ? ", preemptible" : "");

    if (job->state == JOB_RUNNING) {
        len += snprintf(out + len, sizeof(out) - (size_t)len, "Current RAM: %dMB / %dMB Limit\nPage Faults: %ld\nCPU Time: %.1fs\n",
                        job->tel_ram_mb, job->ram_mb, job->tel_page_faults, job->tel_cpu_ms / 1000.0);
    } else if (job->start_time != 0) {
        len += snprintf(out + len, sizeof(out) - (size_t)len, "Peak RAM: %dMB / %dMB Limit\nCPU Time: %.1fs\n",
                        job->peak_ram_mb, job->ram_mb, job->tel_cpu_ms / 1000.0);
    }
    if (job->ckpt_num > 0)
        len += snprintf(out + len, sizeof(out) - (size_t)len, "[Job %d] Checkpoint: #%d, %ld bytes, %lds ago\n",
                        id, job->ckpt_num, job->ckpt_size, (long)(time(NULL) - job->ckpt_time));
    if (job->attempts > 0)
        len += snprintf(out + len, sizeof(out) - (size_t)len, "[Job %d] Lost attempts: %d of %d\n", id, job->attempts, MAX_ATTEMPTS);
    if (job->reason[0] != '\0')
        len += snprintf(out + len, sizeof(out) - (size_t)len, "[Job %d] Reason: %s\n", id, job->reason);

    if (job->state == JOB_RUNNING)
        snprintf(out + len, sizeof(out) - (size_t)len, "[Job %d] Assigned to: Worker %d", id, job->worker_id);
    else if (job->start_time == 0 || job->state == JOB_QUEUED || job->state == JOB_WAITING)
        snprintf(out + len, sizeof(out) - (size_t)len, "[Job %d] Assigned to: None", id);
    else
        snprintf(out + len, sizeof(out) - (size_t)len, "[Job %d] Last ran on: Worker %d", id, job->worker_id);
    conn_send_text(c, MSG_CMD_REPLY, "%s", out);
}

// migrate <id>: sigterm, sigkill 2 s later, then back to queued on another worker
static void cmd_migrate(conn_t *c, int id){
    job_t *job = jobs_find(id);
    if (job == NULL) {
        conn_send_text(c, MSG_ERROR, "Job %d does not exist.", id);
        return;
    }
    if (job->state != JOB_RUNNING || job->kill_pending) {
        conn_send_text(c, MSG_ERROR, "Job %d is not RUNNING (it is %s), cannot migrate.", id,
                       job->kill_pending ? "already being stopped" : events_job_state_name(job->state));
        return;
    }
    worker_t *w = worker_find(job->worker_id);
    if (w == NULL || w->fd < 0) {
        conn_send_text(c, MSG_ERROR, "Worker %d of Job %d is not reachable.", job->worker_id, id);
        return;
    }

    job->kill_pending = KILL_MIGRATE;
    job->excluded_worker = w->id;
    workers_send_text(w, MSG_KILL, "%d %d", id, KILL_MIGRATE);
    log_line("[SCHEDULER] Job %d migrating off Worker %d (requested by %s)", id, w->id, c->user);

    if (job->ckpt_num > 0)
        conn_send_text(c, MSG_CMD_REPLY, "Migrating Job %d off Worker %d. It will resume from checkpoint #%d.", id, w->id, job->ckpt_num);
    else
        conn_send_text(c, MSG_CMD_REPLY, "Migrating Job %d off Worker %d. It has no checkpoint yet, so it restarts from the beginning.", id, w->id);
}

// one command line from a client
void commands_handle(conn_t *c, char *line)
{
    int id = 0;
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = '\0';

    if (strcmp(line, "nodes") == 0) cmd_nodes(c);
    else if (strncmp(line, "submit ", 7) == 0) cmd_submit(c, line);
    else if (sscanf(line, "status %d", &id) == 1) cmd_status(c, id);
    else if (sscanf(line, "migrate %d", &id) == 1) cmd_migrate(c, id);
    else if (outbuf_handle_cmd(c, line)) return;
    else if (cancel_handle_cmd(c->fd, c->user, line)) return;
    else if (cron_handle_cmd(c->fd, c->user, line)) return;
    else conn_send_text(c, MSG_ERROR, "Unknown command '%s'.", line);
}
