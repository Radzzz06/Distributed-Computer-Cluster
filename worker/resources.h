#ifndef WORKER_RESOURCES_H
#define WORKER_RESOURCES_H

#include <stdint.h>

typedef struct
{
    int total_cores;
    uint64_t total_ram_mb;
} worker_resources_t;

/*
 * Detect the Worker's CPU and total RAM.
 * Returns 0 on success, -1 on failure.
 */
int worker_get_resources(worker_resources_t *resources);

#endif