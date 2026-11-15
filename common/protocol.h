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


// payloads:
// MSG_REGISTER: register_msg_t (12 bytes)
// MSG_REGISTER_OK: register_ok_msg_t (4 bytes)
// MSG_LOGIN: \0 ending username (<= MAX_USER_LEN, 32 bytes)
// MSG_LOGIN_OK: empty
// MSG_ERROR: readable error text (\0 ending string)
// Discovery reply: UDP text message formatted as "OSN_SCHEDULER <tcp_port>"

typedef struct {
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t gpus;
} register_msg_t;

typedef struct {
    uint32_t worker_id;
} register_ok_msg_t;

typedef enum {
    // worker -> scheduler
    MSG_REGISTER = 1,    
    MSG_HEARTBEAT,       
    MSG_JOB_OUTPUT,      
    MSG_JOB_DONE,        
    MSG_BINARY_MISSING,  
    MSG_CACHE_REPORT,    
    MSG_CHECKPOINT_DATA, 
    MSG_DRAIN_NOTICE,    

    // scheduler -> worker
    MSG_REGISTER_OK = 40,
    MSG_JOB_ASSIGN,      
    MSG_KILL,            
    MSG_BINARY_SEND,     
    MSG_BINARY_CACHED,   
    MSG_CHECKPOINT_PUSH, 

    // client -> scheduler
    MSG_LOGIN = 80,      
    MSG_CMD,

    //scheduler -> client
    MSG_LOGIN_OK = 120,
    MSG_CMD_REPLY,       
    MSG_EVENT,           
    MSG_LOG_DATA,        
    MSG_ERROR
} msg_type_t;

typedef enum {
    KILL_CANCEL = 1,
    KILL_PREEMPT,
    KILL_MIGRATE,
    KILL_TIMEOUT
} kill_reason_t;


#endif
