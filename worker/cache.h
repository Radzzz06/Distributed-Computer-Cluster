#ifndef WORKER_CACHE_H
#define WORKER_CACHE_H

#include <stddef.h>

/*
 * The worker's program cache (Section 13). Programs are stored in the
 * cache folder ($OSN_CACHE_DIR, default "cache") as "<sha256>_<name>".
 */

/* Create the cache folder. Returns 0 on success. */
int cache_init(void);

/*
 * Find the cached program with this hash and write its path.
 * Returns 0 if it exists, -1 if not.
 */
int cache_find(const char *hash, char *path, size_t size);

/*
 * Store one chunk of a program sent by the scheduler. When the cache is
 * over $OSN_CACHE_SIZE_MB, least recently used programs are deleted.
 * Returns 1 when the whole file arrived and its hash matched,
 * 0 if more chunks are expected, -1 on error.
 */
int cache_store_chunk(const char *hash, const char *name, long offset,
                      long total, const char *data, size_t length);

/* A job starts from this program: it is now the most recently used. */
void cache_mark_used(const char *hash);

/* A job using this program finished, so it may be evicted again. */
void cache_release(const char *hash);

/* Send MSG_CACHE_REPORT: every hash in the cache, one per line. */
void cache_send_report(void);

#endif
