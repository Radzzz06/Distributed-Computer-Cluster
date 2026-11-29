#ifndef WORKER_TELEMETRY_H
#define WORKER_TELEMETRY_H

#include <stddef.h>

/*
 * How busy this machine is right now, 0 to 100:
 * 1-minute load average / online cores * 100, capped at 100 (Section 4D).
 */
int telemetry_cpu_load(void);

/*
 * Build a heartbeat payload (see MSG_HEARTBEAT in protocol.h):
 *   HB <cpu_load> <job_count>\n
 *   T <job_id> <ram_mb> <page_faults> <cpu_ms>\n   (one line per running job)
 * Returns the payload length.
 */
size_t telemetry_build_heartbeat(char *buffer, size_t size);

/* Start the thread that sends a heartbeat every HEARTBEAT_INTERVAL_SEC. */
int telemetry_start_heartbeats(void);

#endif
