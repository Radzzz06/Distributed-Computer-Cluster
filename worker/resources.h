#ifndef WORKER_RESOURCES_H
#define WORKER_RESOURCES_H

#include <stdint.h>

typedef struct
{
    int total_cores;
    uint64_t total_ram_mb;
    uint64_t available_ram_mb;

    double load_avg_1min;
    double load_avg_5min;
    double load_avg_15min;

    double normalized_load_1min;
    double normalized_load_5min;
    double normalized_load_15min;
} worker_resources_t;

/*
 * Detect the Worker's CPU and memory resources.
 * Returns 0 on success, -1 on failure.
 */
int worker_get_resources(worker_resources_t *resources);

#endif