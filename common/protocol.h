#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdint.h>

#define DEFAULT_TCP_PORT       5050
#define DISCOVERY_PORT         9999
#define DISCOVERY_REQ          "OSN_DISCOVER"
#define DISCOVERY_REPLY        "OSN_SCHEDULER"
#define DISCOVERY_REPLY_FORMAT "OSN_SCHEDULER %d"
#define DISCOVERY_RETRIES      3
#define DISCOVERY_TIMEOUT_SEC  2

#define HEARTBEAT_INTERVAL_SEC 2
#define MAX_FRAME_SIZE         (1u << 20)
#define MAX_TEXT_PAYLOAD       65536

#define BINARY_CHUNK           (256u * 1024u)
#define MAX_CHECKPOINT_SIZE    (512u * 1024u)

#define HEARTBEAT_MISSES_DEAD  3
#define AGING_INTERVAL_SEC     10
#define OUTPUT_POLL_MS         500
#define CHECKPOINT_POLL_MS     500
#define MIGRATE_GRACE_SEC      2
#define FIRST_WORKER_ID        1001
#define QUEUE_FULL_REPLY       "QUEUE_FULL"

#define JOB_RESULT_OK          "OK"
#define JOB_RESULT_FAIL        "FAIL"
#define JOB_RESULT_KILLED      "KILLED"

#define JOB_DIR_FMT            "/tmp/osn_job_%d"
#define JOB_OUTPUT_NAME        "output.log"
#define CHECKPOINT_DIR_NAME    "checkpoint"
#define CHECKPOINT_FILE_NAME   "state"
#define ENV_CHECKPOINT_DIR     "OSN_CHECKPOINT_DIR"
#define ENV_CACHE_DIR          "OSN_CACHE_DIR"
#define ENV_CACHE_SIZE_MB      "OSN_CACHE_SIZE_MB"
#define DEFAULT_CACHE_DIR      "cache"
#define DEFAULT_CACHE_SIZE_MB  512

typedef struct {
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t gpus;
} register_msg_t;

typedef struct {
    uint32_t worker_id;
} register_ok_msg_t;

// format: <1 byte for type> <4 bytes for length> <payload?

typedef enum {
    // worker -> scheduler
    MSG_REGISTER = 1, // register_msg_t (12 bytes) - in host byte order
    MSG_HEARTBEAT, // HB <cpu_load> <countofjobs> \nT <id> <ram_mb> <page_faults> <cpu_ms> for all running jobs
    MSG_JOB_OUTPUT, // <job_id>\n <raw output bytes>
    MSG_JOB_DONE, // <job_id> <result> <kill_reason> <peak_ram_mb>\n<diagnosis> (0 if none)
    MSG_BINARY_MISSING, // <job_id>
    MSG_CACHE_REPORT, // hash per line
    MSG_CHECKPOINT_DATA, // <job_id> <ckpt_num>\n <raw bytes>
    MSG_DRAIN_NOTICE, // empty

    // scheduler -> worker
    MSG_REGISTER_OK = 40, // register_ok_msg_t (4 bytes) - host byte order
    MSG_JOB_ASSIGN, // <id> <cores> <ram_mb> <gpus> <timeout_s> <hash> <user>\n<cmd>
    MSG_KILL, // <job_id> <reason>
    MSG_BINARY_SEND, // <job_id> <hash> <offset> <total> <name>\n<raw bytes>
    MSG_BINARY_CACHED, // <job_id> <hash>
    MSG_CHECKPOINT_PUSH, // <job_id> <ckpt_num>\n<raw bytes>

    // client -> scheduler
    MSG_LOGIN = 80, //username\0
    MSG_CMD, // MSG_CMD: one command line as typed: nodes, submit <binary>
    // <flags>, status <id>, logs <id> [-f], unfollow <id>, cancel <id>, migrate <id>, crons, cancel-cron <id>

    //scheduler -> client
    MSG_LOGIN_OK = 120, //empty
    MSG_CMD_REPLY, // multiple lines
    MSG_EVENT, // text w no prefix, client prints[Event] before
    MSG_LOG_DATA, // <job_id> <0|1>\n<raw bytes> / 1 means finished
    MSG_ERROR // one line (full queue/bad login/reg)
} msg_type_t;

typedef enum {
    KILL_CANCEL = 1,
    KILL_PREEMPT,
    KILL_MIGRATE,
    KILL_TIMEOUT
} kill_reason_t;


#endif
