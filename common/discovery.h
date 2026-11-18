#ifndef DISCOVERY_H
#define DISCOVERY_H

#include <stddef.h>

int discovery_find(
    char *ip,
    size_t ip_size,
    int *port,
    int discovery_port,
    const char *fallback_ip,
    int fallback_port
);

int discovery_serve(int discovery_port, int tcp_port);
#endif
