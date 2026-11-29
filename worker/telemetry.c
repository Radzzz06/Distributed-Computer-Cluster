#define _POSIX_C_SOURCE 200809L

#include "telemetry.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "protocol.h"
#include "sched_link.h"

int telemetry_cpu_load(void)
{
    double load[1];
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    double percent;

    if (cores < 1 || getloadavg(load, 1) != 1)
    {
        return 0;
    }

    percent = load[0] / (double)cores * 100.0;

    if (percent < 0.0)
    {
        percent = 0.0;
    }

    if (percent > 100.0)
    {
        percent = 100.0;
    }

    return (int)(percent + 0.5);
}

size_t telemetry_build_heartbeat(char *buffer, size_t size)
{
    int length;

    if (buffer == NULL || size == 0)
    {
        return 0;
    }

    /* Per-job telemetry lines are added once the worker runs jobs. */
    length = snprintf(buffer, size, "HB %d %d\n", telemetry_cpu_load(), 0);

    if (length < 0)
    {
        buffer[0] = '\0';
        return 0;
    }

    return (size_t)length < size ? (size_t)length : size - 1;
}

static void *heartbeat_thread(void *arg)
{
    char payload[MAX_TEXT_PAYLOAD];
    (void)arg;

    while (1)
    {
        struct timespec delay = {HEARTBEAT_INTERVAL_SEC, 0};

        while (nanosleep(&delay, &delay) != 0 && errno == EINTR)
        {
        }

        /* Heartbeats only make sense once the scheduler gave us an ID. */
        if (!sched_link_is_up() || sched_link_worker_id() <= 0)
        {
            continue;
        }

        size_t length = telemetry_build_heartbeat(payload, sizeof(payload));
        sched_link_send(MSG_HEARTBEAT, payload, (uint32_t)length);
    }

    return NULL;
}

int telemetry_start_heartbeats(void)
{
    pthread_t thread;

    if (pthread_create(&thread, NULL, heartbeat_thread, NULL) != 0)
    {
        return -1;
    }

    pthread_detach(thread);
    return 0;
}
