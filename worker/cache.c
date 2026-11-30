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

static char cache_dir[PATH_MAX] = DEFAULT_CACHE_DIR;

/* Job threads and the main thread both look into the cache. */
static pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER;

int cache_init(void)
{
    const char *dir = getenv(ENV_CACHE_DIR);

    if (dir != NULL && dir[0] != '\0')
    {
        snprintf(cache_dir, sizeof(cache_dir), "%s", dir);
    }

    if (mkdir(cache_dir, 0755) != 0 && errno != EEXIST)
    {
        wlog("Could not create cache folder %s: %s", cache_dir,
             strerror(errno));
        return -1;
    }

    wlog("Program cache: %s", cache_dir);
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
    pthread_mutex_unlock(&cache_mutex);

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
