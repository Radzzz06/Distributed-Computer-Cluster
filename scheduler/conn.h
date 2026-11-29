#ifndef SCHED_CONN_H
#define SCHED_CONN_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../common/protocol.h"
#include "../common/types.h"
#include "../common/log.h"

#define MAX_CONNS 256

#define READ_CHUNK 65536
#define MAX_WRITE_BACKLOG (128u * 1024u * 1024u)

typedef enum { CONN_UNKNOWN, CONN_WORKER, CONN_CLIENT } conn_kind_t;

typedef struct conn {
    int            fd;
    conn_kind_t    kind;
    int            dead;
    unsigned char *rbuf;
    size_t         rlen, rcap;
    unsigned char *wbuf;
    size_t         wlen, woff, wcap;
    int            worker_id;
    char           user[MAX_USER_LEN];
    int            follow_job;
    char           addr[48];
} conn_t;

extern conn_t *conns[MAX_CONNS];

void conn_accept(int listen_fd);

int conn_send(conn_t *c, uint8_t type, const void *payload, uint32_t plen);
int conn_send_text(conn_t *c, uint8_t type, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

conn_t *conn_by_fd(int fd);

void conn_close(conn_t *c);
void conn_reap(void);

int  conn_fill_pollfds(struct pollfd *pfds, conn_t **map);
void conn_handle_poll(conn_t *c, short revents);

#endif
