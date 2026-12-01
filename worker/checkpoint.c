#define _POSIX_C_SOURCE 200809L

#include "checkpoint.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "protocol.h"

/* Nanoseconds of the modification time have a different name on macOS. */
#ifdef __APPLE__
#define MTIME_NSEC(info) ((info).st_mtimespec.tv_nsec)
#else
#define MTIME_NSEC(info) ((info).st_mtim.tv_nsec)
#endif

int checkpoint_prepare(const char *job_directory, const char *data,
                       size_t length, uid_t owner_uid, gid_t owner_gid,
                       char *dir, size_t dir_size)
{
    char state_path[256];

    snprintf(dir, dir_size, "%s/%s", job_directory, CHECKPOINT_DIR_NAME);

    if (mkdir(dir, 0700) != 0 && errno != EEXIST)
    {
        return -1;
    }

    if (owner_uid != (uid_t)-1 && chown(dir, owner_uid, owner_gid) != 0)
    {
        return -1;
    }

    if (data == NULL)
    {
        return 0;
    }

    /* Place the saved checkpoint so the job resumes from it. */
    snprintf(state_path, sizeof(state_path), "%s/%s", dir,
             CHECKPOINT_FILE_NAME);

    int fd = open(state_path, O_CREAT | O_WRONLY | O_TRUNC, 0600);

    if (fd < 0)
    {
        return -1;
    }

    if (length > 0 && write(fd, data, length) != (ssize_t)length)
    {
        close(fd);
        return -1;
    }

    close(fd);

    if (owner_uid != (uid_t)-1 &&
        chown(state_path, owner_uid, owner_gid) != 0)
    {
        return -1;
    }

    return 0;
}

void checkpoint_stamp(const char *dir, checkpoint_stamp_t *stamp)
{
    char state_path[256];
    struct stat info;

    snprintf(state_path, sizeof(state_path), "%s/%s", dir,
             CHECKPOINT_FILE_NAME);
    memset(stamp, 0, sizeof(*stamp));

    if (stat(state_path, &info) == 0)
    {
        stamp->exists = 1;
        stamp->inode = info.st_ino;
        stamp->size = info.st_size;
        stamp->mtime_sec = info.st_mtime;
        stamp->mtime_nsec = (long)MTIME_NSEC(info);
    }
}

long checkpoint_read_if_changed(const char *dir, checkpoint_stamp_t *stamp,
                                char *buffer, size_t size)
{
    char state_path[256];
    checkpoint_stamp_t now;

    checkpoint_stamp(dir, &now);

    /*
     * Jobs write a temporary file and rename() it to "state", so a new
     * checkpoint shows up as a new inode or a new modification time.
     */
    if (!now.exists ||
        (stamp->exists && now.inode == stamp->inode &&
         now.size == stamp->size && now.mtime_sec == stamp->mtime_sec &&
         now.mtime_nsec == stamp->mtime_nsec))
    {
        return 0;
    }

    snprintf(state_path, sizeof(state_path), "%s/%s", dir,
             CHECKPOINT_FILE_NAME);

    int fd = open(state_path, O_RDONLY);

    if (fd < 0)
    {
        return -1;
    }

    ssize_t length = read(fd, buffer, size);
    close(fd);

    if (length < 0)
    {
        return -1;
    }

    *stamp = now;
    return (long)length;
}
