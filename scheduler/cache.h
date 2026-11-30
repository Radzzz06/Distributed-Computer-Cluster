#ifndef CACHE_H
#define CACHE_H

#include "types.h"

// Scheduler side

// Hashes the job's program if it is a file we can read. PATH commands (like ls) get no hash
void cache_prepare_job(job_t *job);

// 1 if the worker already has the program with this hash
int cache_worker_has(const worker_t *w, const char *hash);

// Sends the whole program, or the tiny "already cached" message, to the chosen worker
void cache_send_binary(job_t *job, worker_t *w);

// Worker said a cached file is gone: "<job_id> <hash>". Drops the hash and sends the full file
void cache_handle_missing(worker_t *w, const char *text);

// Worker's list of hashes (one per line) after a restart or an eviction
void cache_handle_report(worker_t *w, const char *text);

#endif
