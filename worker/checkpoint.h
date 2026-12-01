#ifndef WORKER_CHECKPOINT_H
#define WORKER_CHECKPOINT_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>

/*
 * Job checkpoints (Section 14). Each job gets $OSN_CHECKPOINT_DIR, and
 * saves its progress there in a file called "state".
 */

/* What the state file looked like the last time we checked. */
typedef struct
{
    int exists;
    ino_t inode;
    off_t size;
    time_t mtime_sec;
    long mtime_nsec;
} checkpoint_stamp_t;

/*
 * Create <job_directory>/checkpoint. If data is given, write it as the
 * state file so the job resumes from it. When owner_uid is not -1, the
 * folder and file are given to that user (nobody).
 * The folder path is written to dir. Returns 0 on success.
 */
int checkpoint_prepare(const char *job_directory, const char *data,
                       size_t length, uid_t owner_uid, gid_t owner_gid,
                       char *dir, size_t dir_size);

/* Remember how the state file looks now. */
void checkpoint_stamp(const char *dir, checkpoint_stamp_t *stamp);

/*
 * If the state file changed since *stamp, read it into buffer (at most
 * size bytes), update *stamp and return its length. Returns 0 if nothing
 * changed and -1 if it could not be read.
 */
long checkpoint_read_if_changed(const char *dir, checkpoint_stamp_t *stamp,
                                char *buffer, size_t size);

#endif
