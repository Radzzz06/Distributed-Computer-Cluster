#define _POSIX_C_SOURCE 200809L

#include "cache.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "protocol.h"
#include "sched_link.h"
#include "sha256.h"

#define MAX_CACHE_ENTRIES 256

/* When each program was last used, and how many running jobs use it. */
typedef struct
{
    char hash[SHA256_HEX_LEN];
    long last_used;
    int in_use;
} cache_entry_t;

static char cache_dir[PATH_MAX] = DEFAULT_CACHE_DIR;
static long cache_limit_bytes = DEFAULT_CACHE_SIZE_MB * 1024L * 1024L;

static cache_entry_t entries[MAX_CACHE_ENTRIES];
static int entry_count = 0;
static long use_counter = 0;

/* Job threads and the main thread both look into the cache. */
static pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER;

int cache_init(void)
{
    const char *dir = getenv(ENV_CACHE_DIR);

    if (dir != NULL && dir[0] != '\0')
    {
        snprintf(cache_dir, sizeof(cache_dir), "%s", dir);
    }

    const char *size = getenv(ENV_CACHE_SIZE_MB);

    if (size != NULL && atol(size) > 0)
    {
        cache_limit_bytes = atol(size) * 1024L * 1024L;
    }

    if (mkdir(cache_dir, 0755) != 0 && errno != EEXIST)
    {
        wlog("Could not create cache folder %s: %s", cache_dir,
             strerror(errno));
        return -1;
    }

    wlog("Program cache: %s (limit %ld MB)", cache_dir,
         cache_limit_bytes / (1024L * 1024L));
    return 0;
}

/* A finished cache entry is "<64 hex chars>_<name>", never "*.part". */
static int is_cache_entry(const char *file_name)
{
    size_t length = strlen(file_name);

    if (length < SHA256_HEX_LEN + 1 || file_name[SHA256_HEX_LEN - 1] != '_')
    {
        return 0;
    }

    return !(length > 5 && strcmp(file_name + length - 5, ".part") == 0);
}

/*
 * Find the entry for a hash, adding it if needed. Programs found on disk
 * after a restart start with last_used 0, so they are evicted first.
 * Call with cache_mutex held.
 */
static cache_entry_t *get_entry(const char *hash)
{
    for (int i = 0; i < entry_count; i++)
    {
        if (strcmp(entries[i].hash, hash) == 0)
        {
            return &entries[i];
        }
    }

    if (entry_count == MAX_CACHE_ENTRIES)
    {
        return NULL;
    }

    cache_entry_t *entry = &entries[entry_count++];
    memset(entry, 0, sizeof(*entry));
    snprintf(entry->hash, sizeof(entry->hash), "%s", hash);
    return entry;
}

void cache_mark_used(const char *hash)
{
    pthread_mutex_lock(&cache_mutex);
    cache_entry_t *entry = get_entry(hash);

    if (entry != NULL)
    {
        entry->last_used = ++use_counter;
        entry->in_use++;
    }

    pthread_mutex_unlock(&cache_mutex);
}

void cache_release(const char *hash)
{
    pthread_mutex_lock(&cache_mutex);
    cache_entry_t *entry = get_entry(hash);

    if (entry != NULL && entry->in_use > 0)
    {
        entry->in_use--;
    }

    pthread_mutex_unlock(&cache_mutex);
}

/*
 * Delete least recently used programs until the folder fits the limit.
 * Never deletes keep_hash (just stored) or a program a job is using.
 * Returns how many programs were deleted. Call with cache_mutex held.
 */
static int evict_until_fits(const char *keep_hash)
{
    int evicted = 0;

    while (1)
    {
        DIR *dir = opendir(cache_dir);
        struct dirent *item;
        long total = 0;
        long oldest = 0;
        char victim[PATH_MAX] = "";
        char victim_name[NAME_MAX + 1] = "";

        if (dir == NULL)
        {
            return evicted;
        }

        while ((item = readdir(dir)) != NULL)
        {
            char path[PATH_MAX];
            char hash[SHA256_HEX_LEN];
            struct stat info;

            if (!is_cache_entry(item->d_name))
            {
                continue;
            }

            snprintf(path, sizeof(path), "%s/%s", cache_dir, item->d_name);

            if (stat(path, &info) != 0)
            {
                continue;
            }

            total += (long)info.st_size;

            memcpy(hash, item->d_name, SHA256_HEX_LEN - 1);
            hash[SHA256_HEX_LEN - 1] = '\0';
            cache_entry_t *entry = get_entry(hash);

            if (strcmp(hash, keep_hash) == 0 ||
                (entry != NULL && entry->in_use > 0))
            {
                continue;
            }

            long last_used = entry != NULL ? entry->last_used : 0;

            if (victim[0] == '\0' || last_used < oldest)
            {
                oldest = last_used;
                snprintf(victim, sizeof(victim), "%s", path);
                snprintf(victim_name, sizeof(victim_name), "%s",
                         item->d_name + SHA256_HEX_LEN);
            }
        }

        closedir(dir);

        if (total <= cache_limit_bytes || victim[0] == '\0')
        {
            return evicted;
        }

        unlink(victim);
        evicted++;
        wlog("Cache over %ld MB: evicted %s (least recently used).",
             cache_limit_bytes / (1024L * 1024L), victim_name);
    }
}

int cache_find(const char *hash, char *path, size_t size)
{
    DIR *dir;
    struct dirent *entry;
    int found = -1;

    pthread_mutex_lock(&cache_mutex);
    dir = opendir(cache_dir);

    while (dir != NULL && (entry = readdir(dir)) != NULL)
    {
        if (is_cache_entry(entry->d_name) &&
            strncmp(entry->d_name, hash, SHA256_HEX_LEN - 1) == 0)
        {
            snprintf(path, size, "%s/%s", cache_dir, entry->d_name);
            found = 0;
            break;
        }
    }

    if (dir != NULL)
    {
        closedir(dir);
    }

    pthread_mutex_unlock(&cache_mutex);
    return found;
}

int cache_store_chunk(const char *hash, const char *name, long offset,
                      long total, const char *data, size_t length)
{
    char part_path[PATH_MAX];
    char final_path[PATH_MAX];
    char actual[SHA256_HEX_LEN];
    int fd;

    /* Keep only the last path part, so a name can never leave the cache. */
    const char *base = strrchr(name, '/');
    base = base != NULL ? base + 1 : name;

    snprintf(part_path, sizeof(part_path), "%s/%s_%s.part", cache_dir, hash,
             base);
    snprintf(final_path, sizeof(final_path), "%s/%s_%s", cache_dir, hash,
             base);

    fd = open(part_path, O_CREAT | O_WRONLY | (offset == 0 ? O_TRUNC : 0),
              0700);

    if (fd < 0)
    {
        return -1;
    }

    if (length > 0 &&
        pwrite(fd, data, length, (off_t)offset) != (ssize_t)length)
    {
        close(fd);
        unlink(part_path);
        return -1;
    }

    close(fd);

    if (offset + (long)length < total)
    {
        return 0;
    }

    /* Whole file is here: check that it really is the program we expect. */
    if (sha256_file_hex(part_path, actual) != 0 || strcmp(actual, hash) != 0)
    {
        wlog("Received program %s does not match its hash, dropping it.",
             base);
        unlink(part_path);
        return -1;
    }

    pthread_mutex_lock(&cache_mutex);
    chmod(part_path, 0755);
    int result = rename(part_path, final_path) == 0 ? 1 : -1;
    int evicted = result == 1 ? evict_until_fits(hash) : 0;
    pthread_mutex_unlock(&cache_mutex);

    /* Tell the scheduler what we still have, so it won't say "cached". */
    if (evicted > 0)
    {
        cache_send_report();
    }

    return result;
}

void cache_send_report(void)
{
    char report[MAX_TEXT_PAYLOAD];
    size_t length = 0;
    DIR *dir;
    struct dirent *entry;

    pthread_mutex_lock(&cache_mutex);
    dir = opendir(cache_dir);

    while (dir != NULL && (entry = readdir(dir)) != NULL)
    {
        if (is_cache_entry(entry->d_name) &&
            length + SHA256_HEX_LEN + 1 < sizeof(report))
        {
            memcpy(report + length, entry->d_name, SHA256_HEX_LEN - 1);
            length += SHA256_HEX_LEN - 1;
            report[length++] = '\n';
        }
    }

    if (dir != NULL)
    {
        closedir(dir);
    }

    pthread_mutex_unlock(&cache_mutex);

    sched_link_send(MSG_CACHE_REPORT, report, (uint32_t)length);
}
