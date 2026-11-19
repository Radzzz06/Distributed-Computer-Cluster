#ifndef WORKER_RESOURCES_H
#define WORKER_RESOURCES_H

#include <stdint.h>
#include <sys/types.h>
#include <time.h>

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

typedef struct
{
    uint64_t memory_usage_bytes;
    uint64_t memory_usage_mb;
    uint64_t page_faults;
    double cpu_usage_percent;

    /* Internal sampling data used to calculate CPU usage. */
    uint64_t previous_cpu_time_ns;
    struct timespec previous_sample_time;
    int initialized;
} worker_process_usage_t;

/*
 * Detect the Worker's CPU and memory resources.
 * Returns 0 on success, -1 on failure.
 */
int worker_get_resources(worker_resources_t *resources);
/*
 * Detect the CPU and memory usage of a running process.
 * Returns 0 on success, -1 on failure.
 */
int worker_get_process_usage(pid_t pid, worker_process_usage_t *usage);
#endif