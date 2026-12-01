#define _POSIX_C_SOURCE 200809L

#include "exec.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include "checkpoint.h"
#include "protocol.h"
#include "resources.h"

extern char **environ;

/*
 * How often a running job is sampled. macOS ignores RLIMIT_AS, so there
 * the worker watches resident memory itself and has to look more often,
 * or a program that grabs a lot of memory quickly can finish in between.
 */
#ifdef __APPLE__
#define SAMPLE_INTERVAL_NS 50000000L
#else
#define SAMPLE_INTERVAL_NS 500000000L
#endif

typedef enum
{
    CHILD_STAGE_SETPGID,
    CHILD_STAGE_CHDIR,
    CHILD_STAGE_OPEN_OUTPUT,
    CHILD_STAGE_DUP2,
    CHILD_STAGE_SETGID,
    CHILD_STAGE_SETUID,
    CHILD_STAGE_RESOURCE_LIMITS,
    CHILD_STAGE_EXECVP
} child_failure_stage_t;

typedef struct
{
    child_failure_stage_t stage;
    int error_number;
} child_failure_t;

typedef struct
{
    int job_id;
    int cancel_requested;    /* kill reason (KILL_CANCEL, ...), 0 if none */
    int active;

    /* Latest telemetry sample, sent with the heartbeats. */
    uint64_t memory_mb;
    uint64_t page_faults;
    uint64_t cpu_ms;
} active_job_t;

static active_job_t active_jobs[MAX_JOBS];
static pthread_mutex_t active_jobs_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Register a job so another thread can request its cancellation. */
static int register_active_job(int job_id)
{
    int free_slot = -1;

    pthread_mutex_lock(&active_jobs_mutex);

    for (int i = 0; i < MAX_JOBS; i++)
    {
        if (active_jobs[i].active && active_jobs[i].job_id == job_id)
        {
            pthread_mutex_unlock(&active_jobs_mutex);
            errno = EEXIST;
            return -1;
        }

        if (!active_jobs[i].active && free_slot == -1)
        {
            free_slot = i;
        }
    }

    if (free_slot == -1)
    {
        pthread_mutex_unlock(&active_jobs_mutex);
        errno = ENOSPC;
        return -1;
    }

    memset(&active_jobs[free_slot], 0, sizeof(active_jobs[free_slot]));
    active_jobs[free_slot].job_id = job_id;
    active_jobs[free_slot].active = 1;

    pthread_mutex_unlock(&active_jobs_mutex);
    return 0;
}

/* Check whether another thread requested cancellation. */
static int cancellation_requested(int job_id)
{
    int requested = 0;

    pthread_mutex_lock(&active_jobs_mutex);

    for (int i = 0; i < MAX_JOBS; i++)
    {
        if (active_jobs[i].active && active_jobs[i].job_id == job_id)
        {
            requested = active_jobs[i].cancel_requested;
            break;
        }
    }

    pthread_mutex_unlock(&active_jobs_mutex);
    return requested;
}

/* Remove a job from the registry and return its final cancellation state. */
static int unregister_active_job(int job_id)
{
    int requested = 0;

    pthread_mutex_lock(&active_jobs_mutex);

    for (int i = 0; i < MAX_JOBS; i++)
    {
        if (active_jobs[i].active && active_jobs[i].job_id == job_id)
        {
            requested = active_jobs[i].cancel_requested;
            active_jobs[i].active = 0;
            break;
        }
    }

    pthread_mutex_unlock(&active_jobs_mutex);
    return requested;
}

/* Remember the latest resource sample of a running job. */
static void store_job_usage(int job_id, const worker_process_usage_t *usage)
{
    pthread_mutex_lock(&active_jobs_mutex);

    for (int i = 0; i < MAX_JOBS; i++)
    {
        if (active_jobs[i].active && active_jobs[i].job_id == job_id)
        {
            active_jobs[i].memory_mb = usage->memory_usage_mb;
            active_jobs[i].page_faults = usage->page_faults;
            active_jobs[i].cpu_ms = usage->previous_cpu_time_ns / 1000000ULL;
            break;
        }
    }

    pthread_mutex_unlock(&active_jobs_mutex);
}

int worker_list_job_usage(worker_job_usage_t *list, int max)
{
    int count = 0;

    pthread_mutex_lock(&active_jobs_mutex);

    for (int i = 0; i < MAX_JOBS && count < max; i++)
    {
        if (active_jobs[i].active)
        {
            list[count].job_id = active_jobs[i].job_id;
            list[count].memory_mb = active_jobs[i].memory_mb;
            list[count].page_faults = active_jobs[i].page_faults;
            list[count].cpu_ms = active_jobs[i].cpu_ms;
            count++;
        }
    }

    pthread_mutex_unlock(&active_jobs_mutex);
    return count;
}

int worker_cancel_job(int job_id)
{
    return worker_kill_job(job_id, KILL_CANCEL);
}

int worker_kill_job(int job_id, int reason)
{
    pthread_mutex_lock(&active_jobs_mutex);

    for (int i = 0; i < MAX_JOBS; i++)
    {
        if (active_jobs[i].active && active_jobs[i].job_id == job_id)
        {
            active_jobs[i].cancel_requested = reason;
            pthread_mutex_unlock(&active_jobs_mutex);
            return 0;
        }
    }

    pthread_mutex_unlock(&active_jobs_mutex);
    errno = ESRCH;
    return -1;
}

/* Report a child setup or execution failure to the parent. */
static void report_child_failure(
    int fd,
    child_failure_stage_t stage,
    int error_number)
{
    child_failure_t failure;
    const char *data;
    size_t remaining;

    failure.stage = stage;
    failure.error_number = error_number;

    data = (const char *)&failure;
    remaining = sizeof(failure);

    while (remaining > 0)
    {
        ssize_t bytes = write(fd, data, remaining);

        if (bytes < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            break;
        }

        data += bytes;
        remaining -= (size_t)bytes;
    }

    _exit(stage == CHILD_STAGE_EXECVP ? 127 : 126);
}

/* Read the failure information sent by the child, if any. */
static int read_child_failure(int fd, child_failure_t *failure)
{
    size_t received = 0;

    while (received < sizeof(*failure))
    {
        ssize_t bytes = read(
            fd,
            (char *)failure + received,
            sizeof(*failure) - received);

        if (bytes == 0)
        {
            return received == 0 ? 0 : -1;
        }

        if (bytes < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            return -1;
        }

        received += (size_t)bytes;
    }

    return 1;
}

static const char *child_failure_stage_name(child_failure_stage_t stage)
{
    switch (stage)
    {
    case CHILD_STAGE_SETPGID:
        return "setpgid";

    case CHILD_STAGE_CHDIR:
        return "chdir";

    case CHILD_STAGE_OPEN_OUTPUT:
        return "opening output file";

    case CHILD_STAGE_DUP2:
        return "redirecting output";

    case CHILD_STAGE_SETGID:
        return "setgid";

    case CHILD_STAGE_SETUID:
        return "setuid";

    case CHILD_STAGE_RESOURCE_LIMITS:
        return "applying resource limits";

    case CHILD_STAGE_EXECVP:
        return "execvp";

    default:
        return "unknown child operation";
    }
}

/* Check whether the monotonic clock has reached the deadline. */
static int deadline_reached(struct timespec deadline)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    {
        return -1;
    }

    if (now.tv_sec > deadline.tv_sec ||
        (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))
    {
        return 1;
    }

    return 0;
}

/* Append bytes while keeping the output buffer null-terminated. */
static void save_output(worker_exec_result_t *result,
                        const char *buffer, size_t length)
{
    size_t available = OUTPUT_BUF_SIZE - 1 - result->output_len;
    size_t to_copy = length < available ? length : available;

    if (to_copy > 0)
    {
        memcpy(result->output + result->output_len, buffer, to_copy);
        result->output_len += to_copy;
        result->output[result->output_len] = '\0';
    }

    if (to_copy < length)
    {
        result->output_truncated = 1;
    }
}

/*
 * Split a command into arguments for execvp().
 * Supports whitespace, single quotes, double quotes and backslash escapes.
 * Shell operators such as && and | are not interpreted.
 */
static int parse_command(char *command, char *arguments[], size_t max_arguments)
{
    char *read_pos = command;
    char *write_pos = command;
    size_t count = 0;

    while (*read_pos != '\0')
    {
        while (*read_pos == ' ' || *read_pos == '\t' ||
               *read_pos == '\n')
        {
            read_pos++;
        }

        if (*read_pos == '\0')
        {
            break;
        }

        if (count + 1 >= max_arguments)
        {
            errno = E2BIG;
            return -1;
        }

        arguments[count++] = write_pos;

        char quote = '\0';

        while (*read_pos != '\0')
        {
            if (quote == '\0' &&
                (*read_pos == ' ' || *read_pos == '\t' ||
                 *read_pos == '\n'))
            {
                read_pos++;
                break;
            }

            if (*read_pos == '\\' && quote != '\'')
            {
                read_pos++;

                if (*read_pos == '\0')
                {
                    errno = EINVAL;
                    return -1;
                }

                *write_pos++ = *read_pos++;
            }
            else if ((*read_pos == '\'' || *read_pos == '"') &&
                     (quote == '\0' || quote == *read_pos))
            {
                if (quote == '\0')
                {
                    quote = *read_pos;
                }
                else
                {
                    quote = '\0';
                }

                read_pos++;
            }
            else
            {
                *write_pos++ = *read_pos++;
            }
        }

        if (quote != '\0')
        {
            errno = EINVAL;
            return -1;
        }

        *write_pos++ = '\0';
    }

    arguments[count] = NULL;

    if (count == 0)
    {
        errno = EINVAL;
        return -1;
    }

    return 0;
}

/* Apply the resource limits requested for this job. */
static int apply_job_limits(const job_t *job, int drop_privileges)
{
    struct rlimit limit;

    if (job->timeout_s > 0)
    {
        limit.rlim_cur = (rlim_t)job->timeout_s;
        limit.rlim_max = (rlim_t)job->timeout_s + 1;

        if (setrlimit(RLIMIT_CPU, &limit) != 0)
        {
            return -1;
        }
    }

#ifdef RLIMIT_AS
    if (job->ram_mb > 0)
    {
        limit.rlim_cur = (rlim_t)job->ram_mb * 1024 * 1024;
        limit.rlim_max = limit.rlim_cur;

        /*
         * macOS rejects RLIMIT_AS with EINVAL (and would not enforce it
         * anyway), so there the parent watches resident memory instead.
         */
        if (setrlimit(RLIMIT_AS, &limit) != 0)
        {
#ifndef __APPLE__
            return -1;
#endif
        }
    }
#endif

    /*
     * RLIMIT_NPROC applies to all processes owned by a user,
     * not just this job. Apply it only when jobs run as nobody.
     */
    if (drop_privileges)
    {
        limit.rlim_cur = 64;
        limit.rlim_max = 64;

        if (setrlimit(RLIMIT_NPROC, &limit) != 0)
        {
            return -1;
        }
    }

    return 0;
}

/* Read newly appended output from the job's output file. */
static int read_new_output(
    int fd,
    off_t *offset,
    int job_id,
    worker_exec_result_t *result,
    worker_output_callback_t callback,
    void *context)
{
    char buffer[4096];

    while (1)
    {
        ssize_t bytes = pread(fd, buffer, sizeof(buffer), *offset);

        if (bytes > 0)
        {
            save_output(result, buffer, (size_t)bytes);

            if (callback != NULL &&
                callback(job_id, buffer, (size_t)bytes, context) != 0)
            {
                return -1;
            }

            *offset += bytes;
        }
        else if (bytes == 0)
        {
            return 0;
        }
        else if (errno == EINTR)
        {
            continue;
        }
        else
        {
            return -1;
        }
    }
}

/* Remove the temporary directory and its output file. */
/*
 * Delete a directory and everything in it: the output file, a copied
 * binary, the checkpoint folder and whatever the job itself created.
 */
static void remove_tree(const char *path)
{
    DIR *dir = opendir(path);
    struct dirent *entry;

    if (dir == NULL)
    {
        unlink(path);
        return;
    }

    while ((entry = readdir(dir)) != NULL)
    {
        char child[PATH_MAX];
        struct stat info;

        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
        {
            continue;
        }

        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);

        if (lstat(child, &info) == 0 && S_ISDIR(info.st_mode))
        {
            remove_tree(child);
        }
        else
        {
            unlink(child);
        }
    }

    closedir(dir);
    rmdir(path);
}

/* Remove the temporary job directory and everything inside it. */
static void cleanup_job_directory(const char *directory,
                                  const char *output_path)
{
    (void)output_path;
    remove_tree(directory);
}

/* Update the job's resource usage information when a sample succeeds. */
static void update_resource_usage(int job_id, pid_t pid,
                                  worker_process_usage_t *usage,
                                  worker_exec_result_t *result)
{
    if (worker_get_process_usage(pid, usage) != 0)
    {
        return;
    }

    store_job_usage(job_id, usage);

    result->current_memory_usage_mb = usage->memory_usage_mb;
    result->cpu_usage_percent = usage->cpu_usage_percent;
    result->page_faults = usage->page_faults;

    if (usage->memory_usage_mb > result->peak_memory_usage_mb)
    {
        result->peak_memory_usage_mb = usage->memory_usage_mb;
    }
}

/* Plain-words name for the signals jobs usually die from. */
static const char *signal_description(int signal_number)
{
    switch (signal_number)
    {
    case SIGSEGV:
        return "SIGSEGV - Segmentation Fault";

    case SIGFPE:
        return "SIGFPE - Floating Point Exception";

    case SIGABRT:
        return "SIGABRT - Aborted";

    case SIGILL:
        return "SIGILL - Illegal Instruction";

    case SIGBUS:
        return "SIGBUS - Bus Error";

    case SIGKILL:
        return "SIGKILL - Killed";

    case SIGTERM:
        return "SIGTERM - Terminated";

    case SIGINT:
        return "SIGINT - Interrupted";

    case SIGPIPE:
        return "SIGPIPE - Broken Pipe";

    case SIGXCPU:
        return "SIGXCPU - CPU Time Limit Exceeded";

    default:
        return "unknown signal";
    }
}

/* Set a human-readable explanation of how the job ended. */
static void diagnose_execution_result(const job_t *job,
                                      worker_exec_result_t *result)
{
    char *reason = result->failure_reason;
    size_t size = sizeof(result->failure_reason);

    if (result->cancelled)
    {
        if (result->kill_reason == KILL_PREEMPT)
        {
            snprintf(reason, size, "Preempted by a priority 1 job");
        }
        else if (result->kill_reason == KILL_MIGRATE)
        {
            snprintf(reason, size, "Stopped for migration");
        }
        else
        {
            snprintf(reason, size, "Cancelled by request");
        }

        return;
    }

    if (result->memory_limit_exceeded)
    {
        snprintf(reason, size, "Memory limit exceeded (%dMB limit)",
                 job->ram_mb);
        return;
    }

    /* SIGXCPU from RLIMIT_CPU is reported like the wall-clock timeout. */
    if (result->timed_out)
    {
        snprintf(reason, size, "Wall-clock timeout exceeded (%ds limit)",
                 job->timeout_s);
        return;
    }

    if (result->term_signal != 0)
    {
        snprintf(reason, size, "Terminated by signal %d (%s)",
                 result->term_signal,
                 signal_description(result->term_signal));
        return;
    }

    if (result->exit_code == 0)
    {
        snprintf(reason, size, "Completed successfully");
    }
    else if (result->exit_code == 127)
    {
        snprintf(reason, size, "Exited with code 127 (command not found)");
    }
    else if (result->exit_code == 126)
    {
        snprintf(reason, size,
                 "Exited with code 126 (command could not be executed)");
    }
    else
    {
        snprintf(reason, size, "Exited with code %d", result->exit_code);
    }
}

/* Copy the cached program into the job directory, as an executable. */
static int copy_program(const char *source, const char *destination)
{
    char buffer[8192];
    ssize_t bytes;
    int in = open(source, O_RDONLY);
    int out;

    if (in < 0)
    {
        return -1;
    }

    out = open(destination, O_CREAT | O_WRONLY | O_TRUNC, 0755);

    if (out < 0)
    {
        close(in);
        return -1;
    }

    while ((bytes = read(in, buffer, sizeof(buffer))) > 0)
    {
        if (write(out, buffer, (size_t)bytes) != bytes)
        {
            bytes = -1;
            break;
        }
    }

    close(in);
    close(out);
    return bytes < 0 ? -1 : 0;
}

/* Copy the worker's environment and add OSN_CHECKPOINT_DIR=<dir>. */
static char **build_environment(char *checkpoint_variable)
{
    size_t name_length = strlen(ENV_CHECKPOINT_DIR);
    size_t count = 0;
    size_t used = 0;
    char **list;

    while (environ[count] != NULL)
    {
        count++;
    }

    list = malloc((count + 2) * sizeof(char *));

    if (list == NULL)
    {
        return NULL;
    }

    for (size_t i = 0; i < count; i++)
    {
        if (strncmp(environ[i], ENV_CHECKPOINT_DIR, name_length) != 0 ||
            environ[i][name_length] != '=')
        {
            list[used++] = environ[i];
        }
    }

    list[used++] = checkpoint_variable;
    list[used] = NULL;
    return list;
}

/* Send the job's checkpoint to the scheduler if it wrote a new one. */
static void send_new_checkpoint(int job_id, const char *dir,
                                checkpoint_stamp_t *stamp,
                                const worker_job_files_t *files)
{
    if (files == NULL || files->checkpoint_callback == NULL)
    {
        return;
    }

    char *buffer = malloc(MAX_CHECKPOINT_SIZE);

    if (buffer == NULL)
    {
        return;
    }

    long length = checkpoint_read_if_changed(dir, stamp, buffer,
                                             MAX_CHECKPOINT_SIZE);

    if (length > 0)
    {
        files->checkpoint_callback(job_id, buffer, (size_t)length,
                                   files->checkpoint_context);
    }

    free(buffer);
}

int worker_execute_job_with_callback(
    const job_t *job,
    worker_exec_result_t *result,
    worker_output_callback_t callback,
    void *context)
{
    return worker_execute_job_with_files(job, NULL, result, callback,
                                         context);
}

int worker_execute_job_with_files(
    const job_t *job,
    const worker_job_files_t *files,
    worker_exec_result_t *result,
    worker_output_callback_t callback,
    void *context)
{
    pid_t pid;
    int status = 0;
    int child_finished = 0;
    int timed_out = 0;
    int output_fd = -1;
    int log_fd = -1;
    off_t output_offset = 0;
    int output_ticks = 0;
    int term_sent = 0;
    struct timespec term_deadline = {0, 0};
    struct timespec deadline;
    struct timespec next_resource_sample;
    worker_process_usage_t process_usage = {0};

    int error_pipe[2] = {-1, -1};
    child_failure_t child_failure;
    int child_failure_status = 0;

    char command[MAX_CMD_LEN];
    char *arguments[MAX_CMD_LEN / 2 + 2];
    char job_directory[128];
    char output_path[160];
    char program_path[PATH_MAX] = "";
    char program_argument[PATH_MAX];
    char checkpoint_dir[256];
    char checkpoint_variable[300];
    checkpoint_stamp_t checkpoint_last;
    char **job_environment = NULL;

    struct passwd *nobody = NULL;
    int drop_privileges = (geteuid() == 0);

    if (job == NULL || result == NULL || job->cmd[0] == '\0')
    {
        errno = EINVAL;
        return -1;
    }

    memset(result, 0, sizeof(*result));
    result->exit_code = -1;

    /* Parse the command before creating the child process. */
    memcpy(command, job->cmd, sizeof(command));
    command[sizeof(command) - 1] = '\0';

    if (parse_command(command, arguments,
                      sizeof(arguments) / sizeof(arguments[0])) != 0)
    {
        return -1;
    }

    /* Prepare the per-job working directory and output file. */
    if (snprintf(job_directory, sizeof(job_directory),
                 "/tmp/osn_job_%d", job->id) >= (int)sizeof(job_directory) ||
        snprintf(output_path, sizeof(output_path),
                 "%s/output.log", job_directory) >= (int)sizeof(output_path))
    {
        errno = ENAMETOOLONG;
        return -1;
    }

    /*
     * A directory left behind by a killed worker (or an earlier scheduler
     * run that reused this job ID) must not stop the job from starting.
     */
    remove_tree(job_directory);

    if (mkdir(job_directory, 0700) != 0)
    {
        return -1;
    }

    log_fd = open(output_path, O_CREAT | O_WRONLY | O_TRUNC, 0600);

    if (log_fd < 0)
    {
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    close(log_fd);

    /*
     * A program that arrived as a file runs from a copy in the job
     * directory. PATH commands (like ls) are run by name, with no copy.
     */
    if (files != NULL && files->binary_path != NULL)
    {
        const char *name = strrchr(arguments[0], '/');
        name = name != NULL ? name + 1 : arguments[0];

        snprintf(program_path, sizeof(program_path), "%s/%s",
                 job_directory, name);
        snprintf(program_argument, sizeof(program_argument), "./%s", name);

        if (copy_program(files->binary_path, program_path) != 0)
        {
            cleanup_job_directory(job_directory, output_path);
            return -1;
        }

        arguments[0] = program_argument;
    }

    /*
     * Root creates the job files first, then gives ownership to nobody
     * so the job can access its working directory after dropping privileges.
     */
    if (drop_privileges)
    {
        nobody = getpwnam("nobody");

        if (nobody == NULL ||
            chown(job_directory, nobody->pw_uid, nobody->pw_gid) != 0 ||
            chown(output_path, nobody->pw_uid, nobody->pw_gid) != 0 ||
            (program_path[0] != '\0' &&
             chown(program_path, nobody->pw_uid, nobody->pw_gid) != 0))
        {
            cleanup_job_directory(job_directory, output_path);
            return -1;
        }
    }
    else
    {
        fprintf(stderr,
                "Warning: Worker is not running as root; "
                "job privilege dropping is disabled.\n");
    }

    /*
     * Every job gets $OSN_CHECKPOINT_DIR. A checkpoint from an earlier run
     * is placed there first, so the job resumes from it.
     */
    if (checkpoint_prepare(job_directory,
                           files != NULL ? files->checkpoint_data : NULL,
                           files != NULL ? files->checkpoint_length : 0,
                           drop_privileges ? nobody->pw_uid : (uid_t)-1,
                           drop_privileges ? nobody->pw_gid : (gid_t)-1,
                           checkpoint_dir, sizeof(checkpoint_dir)) != 0)
    {
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    /* A restored checkpoint is not a new one. */
    checkpoint_stamp(checkpoint_dir, &checkpoint_last);
    snprintf(checkpoint_variable, sizeof(checkpoint_variable), "%s=%s",
             ENV_CHECKPOINT_DIR, checkpoint_dir);

    if (job->timeout_s > 0)
    {
        if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0)
        {
            cleanup_job_directory(job_directory, output_path);
            return -1;
        }

        deadline.tv_sec += job->timeout_s;
    }

    output_fd = open(output_path, O_RDONLY);

    if (output_fd < 0)
    {
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    if (pipe(error_pipe) != 0)
    {
        close(output_fd);
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    /* The error pipe's write end must close automatically after execvp(). */
    int flags = fcntl(error_pipe[1], F_GETFD);

    if (flags < 0 ||
        fcntl(error_pipe[1], F_SETFD, flags | FD_CLOEXEC) < 0)
    {
        close(error_pipe[0]);
        close(error_pipe[1]);
        close(output_fd);
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    if (register_active_job(job->id) != 0)
    {
        close(error_pipe[0]);
        close(error_pipe[1]);
        close(output_fd);
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    /* Built before fork(): the child must not call malloc(). */
    job_environment = build_environment(checkpoint_variable);

    pid = fork();

    if (pid > 0)
    {
        free(job_environment);
    }

    if (pid < 0)
    {
        unregister_active_job(job->id);
        close(error_pipe[0]);
        close(error_pipe[1]);
        close(output_fd);
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    if (pid == 0)
    {
        int child_log_fd;

        close(error_pipe[0]);

        /* Give this job its own process group. */
        if (setpgid(0, 0) != 0)
        {
            report_child_failure(
                error_pipe[1], CHILD_STAGE_SETPGID, errno);
        }

        if (chdir(job_directory) != 0)
        {
            report_child_failure(
                error_pipe[1], CHILD_STAGE_CHDIR, errno);
        }

        child_log_fd = open("output.log", O_WRONLY | O_APPEND);

        if (child_log_fd < 0)
        {
            report_child_failure(
                error_pipe[1], CHILD_STAGE_OPEN_OUTPUT, errno);
        }

        if (dup2(child_log_fd, STDOUT_FILENO) < 0 ||
            dup2(child_log_fd, STDERR_FILENO) < 0)
        {
            int saved_errno = errno;
            close(child_log_fd);

            report_child_failure(
                error_pipe[1], CHILD_STAGE_DUP2, saved_errno);
        }

        close(child_log_fd);

        /* Drop root privileges before executing the submitted program. */
        if (drop_privileges)
        {
            if (setgid(nobody->pw_gid) != 0)
            {
                report_child_failure(
                    error_pipe[1], CHILD_STAGE_SETGID, errno);
            }

            if (setuid(nobody->pw_uid) != 0)
            {
                report_child_failure(
                    error_pipe[1], CHILD_STAGE_SETUID, errno);
            }
        }

        if (apply_job_limits(job, drop_privileges) != 0)
        {
            report_child_failure(
                error_pipe[1], CHILD_STAGE_RESOURCE_LIMITS, errno);
        }

        if (job_environment != NULL)
        {
            environ = job_environment;
        }

        execvp(arguments[0], arguments);

        report_child_failure(
            error_pipe[1], CHILD_STAGE_EXECVP, errno);
    }

    /* The parent does not write to the error pipe. */
    close(error_pipe[1]);
    error_pipe[1] = -1;

    /*
     * Successful execvp() closes the write end because of FD_CLOEXEC.
     * A child failure sends a child_failure_t structure before exiting.
     */
    child_failure_status = read_child_failure(
        error_pipe[0],
        &child_failure);

    close(error_pipe[0]);
    error_pipe[0] = -1;

    if (child_failure_status < 0)
    {
        unregister_active_job(job->id);
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);

        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
        {
        }

        close(output_fd);
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    /* The parent also establishes the process group to reduce fork races. */
    if (setpgid(pid, pid) != 0 && errno != EACCES && errno != ESRCH)
    {
        unregister_active_job(job->id);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        close(output_fd);
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    /* Make the first resource sample immediately. */
    next_resource_sample.tv_sec = 0;
    next_resource_sample.tv_nsec = 0;

    /*
     * Keep checking the output file and child status.
     * The process-group check also accounts for descendants that outlive
     * the original process.
     */
    while (!child_finished)
    {
        int kill_reason = cancellation_requested(job->id);

        /* Migration: SIGTERM first so the job can save a last checkpoint. */
        if (kill_reason == KILL_MIGRATE && !term_sent)
        {
            kill(-pid, SIGTERM);
            term_sent = 1;
            clock_gettime(CLOCK_MONOTONIC, &term_deadline);
            term_deadline.tv_sec += MIGRATE_GRACE_SEC;
        }
        else if (kill_reason != 0 &&
                 (kill_reason != KILL_MIGRATE ||
                  deadline_reached(term_deadline) == 1))
        {
            kill(-pid, SIGKILL);

            while (waitpid(pid, &status, 0) < 0)
            {
                if (errno != EINTR)
                {
                    unregister_active_job(job->id);
                    close(output_fd);
                    cleanup_job_directory(job_directory, output_path);
                    return -1;
                }
            }

            child_finished = 1;
            result->cancelled = 1;
            result->kill_reason = kill_reason;
            break;
        }

        if (poll(NULL, 0, 50) < 0 && errno != EINTR)
        {
            kill(-pid, SIGKILL);

            if (!child_finished)
            {
                waitpid(pid, &status, 0);
            }

            unregister_active_job(job->id);
            close(output_fd);
            cleanup_job_directory(job_directory, output_path);
            return -1;
        }

        /* The loop ticks every 50 ms; send new output every ~500 ms. */
        output_ticks++;

        if (output_ticks >= OUTPUT_POLL_MS / 50)
        {
            output_ticks = 0;

            if (read_new_output(
                    output_fd,
                    &output_offset,
                    job->id,
                    result,
                    callback,
                    context) != 0)
            {
                kill(-pid, SIGKILL);
                waitpid(pid, &status, 0);
                unregister_active_job(job->id);
                close(output_fd);
                cleanup_job_directory(job_directory, output_path);
                return -1;
            }
        }

        if (!child_finished)
        {
            pid_t wait_result = waitpid(pid, &status, WNOHANG);

            if (wait_result == pid)
            {
                child_finished = 1;

                /* SIGXCPU means the CPU-time resource limit was reached. */
                if (WIFSIGNALED(status) && WTERMSIG(status) == SIGXCPU)
                {
                    timed_out = 1;
                }

                /*
                 * Terminate any background processes left in this job's
                 * process group after the main process exits.
                 */
                kill(-pid, SIGKILL);
            }
            else if (wait_result < 0 && errno != EINTR)
            {
                kill(-pid, SIGKILL);
                unregister_active_job(job->id);
                close(output_fd);
                cleanup_job_directory(job_directory, output_path);
                return -1;
            }

            /* Sample resource usage every SAMPLE_INTERVAL_NS. */
            if (!child_finished)
            {
                struct timespec now;

                if (clock_gettime(CLOCK_MONOTONIC, &now) == 0 &&
                    (now.tv_sec > next_resource_sample.tv_sec ||
                     (now.tv_sec == next_resource_sample.tv_sec &&
                      now.tv_nsec >= next_resource_sample.tv_nsec)))
                {
                    update_resource_usage(job->id, pid, &process_usage, result);

#ifdef __APPLE__
                    if (job->ram_mb > 0 &&
                        process_usage.memory_usage_mb >
                            (uint64_t)job->ram_mb)
                    {
                        result->memory_limit_exceeded = 1;
                        kill(-pid, SIGKILL);

                        while (waitpid(pid, &status, 0) < 0)
                        {
                            if (errno != EINTR)
                            {
                                unregister_active_job(job->id);
                                close(output_fd);
                                cleanup_job_directory(job_directory, output_path);
                                return -1;
                            }
                        }

                        child_finished = 1;
                    }
#endif

                    send_new_checkpoint(job->id, checkpoint_dir,
                                        &checkpoint_last, files);

                    next_resource_sample = now;
                    next_resource_sample.tv_nsec += SAMPLE_INTERVAL_NS;

                    if (next_resource_sample.tv_nsec >= 1000000000L)
                    {
                        next_resource_sample.tv_sec++;
                        next_resource_sample.tv_nsec -= 1000000000L;
                    }
                }
            }
        }

        if (job->timeout_s > 0 && !timed_out)
        {
            int expired = deadline_reached(deadline);

            if (expired < 0)
            {
                kill(-pid, SIGKILL);

                if (!child_finished)
                {
                    waitpid(pid, &status, 0);
                }

                unregister_active_job(job->id);
                close(output_fd);
                cleanup_job_directory(job_directory, output_path);
                return -1;
            }

            if (expired == 1 &&
                !child_finished)
            {
                timed_out = 1;
                kill(-pid, SIGKILL);

                if (!child_finished)
                {
                    while (waitpid(pid, &status, 0) < 0)
                    {
                        if (errno != EINTR)
                        {
                            unregister_active_job(job->id);
                            close(output_fd);
                            cleanup_job_directory(job_directory, output_path);
                            return -1;
                        }
                    }

                    child_finished = 1;
                }
            }
        }
    }

    unregister_active_job(job->id);

    /* Collect any output written just before the process group exited. */
    if (read_new_output(
            output_fd,
            &output_offset,
            job->id,
            result,
            callback,
            context) != 0)
    {
        close(output_fd);
        cleanup_job_directory(job_directory, output_path);
        return -1;
    }

    close(output_fd);

    result->timed_out = timed_out;

    /* The job exited by itself during the migration grace period. */
    if (term_sent && !result->cancelled)
    {
        result->cancelled = 1;
        result->kill_reason = KILL_MIGRATE;
    }

    if (WIFEXITED(status))
    {
        result->exit_code = WEXITSTATUS(status);
    }
    else if (WIFSIGNALED(status))
    {
        result->term_signal = WTERMSIG(status);
    }

    if (child_failure_status == 1 &&
        child_failure.stage == CHILD_STAGE_EXECVP)
    {
        /* execvp() failed: the child exited with 127. */
        if (child_failure.error_number == ENOENT)
        {
            snprintf(result->failure_reason, sizeof(result->failure_reason),
                     "Exited with code 127 (command not found)");
        }
        else
        {
            snprintf(result->failure_reason, sizeof(result->failure_reason),
                     "Exited with code 127 (could not execute: %s)",
                     strerror(child_failure.error_number));
        }
    }
    else if (child_failure_status == 1)
    {
        snprintf(
            result->failure_reason,
            sizeof(result->failure_reason),
            "Child failed during %s: %s",
            child_failure_stage_name(child_failure.stage),
            strerror(child_failure.error_number));
    }
    else
    {
        diagnose_execution_result(job, result);
    }

    /* A job stopped with SIGTERM (migrate) may have saved one last time. */
    send_new_checkpoint(job->id, checkpoint_dir, &checkpoint_last, files);

    cleanup_job_directory(job_directory, output_path);

    return 0;
}

int worker_execute_job(const job_t *job, worker_exec_result_t *result)
{
    return worker_execute_job_with_callback(
        job,
        result,
        NULL,
        NULL);
}
