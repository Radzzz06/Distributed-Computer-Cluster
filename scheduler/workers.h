#ifndef SCHED_WORKERS_H
#define SCHED_WORKERS_H

#include "dependencies.h"
#include "events.h"
#include "outbuf.h"
#include "queue.h"
#include "sched.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "conn.h"
#include "../common/protocol.h"
#include "../common/types.h"


#include "../common/log.h"

extern worker_t workers[MAX_WORKERS];

worker_t   *worker_find(int id);
const char *worker_state_name(worker_state_t s);

int workers_send(worker_t *w, uint8_t type, const void *payload, uint32_t len);
int workers_send_text(worker_t *w, uint8_t type, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

void workers_register(conn_t *c, const register_msg_t *m);
void workers_handle_msg(conn_t *c, uint8_t type, char *text, uint32_t len);
void workers_conn_closed(conn_t *c);

void workers_check_heartbeats(void);

int workers_total_cores(void);

#endif
