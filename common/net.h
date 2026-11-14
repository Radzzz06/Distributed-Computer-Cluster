#ifndef NET_H
#define NET_H

#include <stddef.h>
#include <stdint.h>

#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

int send_all(int fd, const void *buf, size_t n);
int recv_all(int fd, void *buf, size_t n);

int msg_send(int fd, uint8_t type, const void *payload, uint32_t plen);

int msg_recv(
    int fd,
    uint8_t *type,
    void **payload,
    uint32_t *plen
);

int net_listen(int port);
int net_connect(const char *host, int port);

#endif