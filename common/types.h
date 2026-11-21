#ifndef TYPES_H
#define TYPES_H
#include <stddef.h>
#include <time.h>
#include <stdint.h>

#define MAX_QUEUE        1024
#define MAX_WORKERS      64
#define MAX_JOBS         8192
#define MAX_USER_LEN     32
#define MAX_CMD_LEN      512
#define MAX_DEPS         16
#define HASH_LEN         65      // hex SHA-256 + NUL 
#define MAX_CACHED       64
#define MAX_ATTEMPTS     3
#define OUTPUT_BUF_SIZE  (64 * 1024)
#define MAX_CRONS        256

typedef enum {
    JOB_QUEUED, JOB_WAITING, JOB_RUNNING, JOB_COMPLETED,
    JOB_FAILED, JOB_FAILED_PERMANENT, JOB_CANCELLED, JOB_LOST
} job_state_t;

typedef enum { 
    WORKER_ALIVE, WORKER_SUSPECTED, WORKER_DEAD, WORKER_DRAINING 
} worker_state_t;

typedef struct {
    int         id;
    char        user[MAX_USER_LEN];
    char        cmd[MAX_CMD_LEN];
    job_state_t state;
    int         priority;       // 1 best      
    int         cores, ram_mb, timeout_s;
    int         gpus;
    int         preemptible;
    int         attempts;          
    int         deps[MAX_DEPS];
    int         ndeps;
    int         group_id;
    int         worker_id;
    int         excluded_worker;
    char        binary_hash[HASH_LEN];
    int         ckpt_num;
    long        ckpt_size;
    time_t      ckpt_time;
    time_t      submit_time, start_time;
    char       *out_buf;
    size_t      out_len;

    time_t      queued_time;
    int         holding;
    int         kill_pending;
    int         hold_for_job;
    int         quota_logged_for;
    int         tel_ram_mb;
    long        tel_page_faults;
    long        tel_cpu_ms;
    int         peak_ram_mb;
    char        reason[128];
} job_t;

typedef struct {
    int            id;
    int            fd;
    worker_state_t state;
    int            cores, ram_mb;
    int            free_cores, free_ram_mb;
    int            gpus, free_gpus;
    double         cpu_load;
    int            njobs;
    time_t         last_heartbeat;
    double         last_seen;
    int            missed_heartbeats;
    char           cached[MAX_CACHED][HASH_LEN];
    int            ncached;
} worker_t;

typedef struct {
    int    id;
    int    every_s;
    int    runs;
    int    cancelled;
    time_t next_run;
    job_t  tmpl;
} cron_t;

#endif
