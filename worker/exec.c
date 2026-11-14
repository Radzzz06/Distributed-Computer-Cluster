
#define _POSIX_C_SOURCE 200809L

#include "exec.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Check whether the current time has reached the timeout deadline. */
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

int worker_execute_job(const job_t *job, worker_exec_result_t *result)
{
    pid_t pid;
    int status;
    int wait_result;
    struct timespec deadline;

    if (job == NULL || result == NULL || job->cmd[0] == '\0')
    {
        errno = EINVAL;
        return -1;
    }

    result->exit_code = -1;
    result->term_signal = 0;
    result->timed_out = 0;

    if (job->timeout_s > 0)
    {
        if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0)
        {
            return -1;
        }

        deadline.tv_sec += job->timeout_s;
    }

    pid = fork();

    if (pid < 0)
    {
        return -1;
    }

    if (pid == 0)
    {
        /*
         * Give the job its own process group so that its child
         * processes can also be terminated if the job times out.
         */
        if (setpgid(0, 0) < 0)
        {
            _exit(126);
        }

        execl("/bin/sh", "sh", "-c", job->cmd, (char *)NULL);

        /* Reached only if the shell could not be started. */
        _exit(127);
    }

    /* Monitor the child without blocking indefinitely. */
    while (1)
    {
        wait_result = waitpid(pid, &status, WNOHANG);

        if (wait_result == pid)
        {
            break;
        }

        if (wait_result < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            return -1;
        }

        if (job->timeout_s > 0)
        {
            int expired = deadline_reached(deadline);

            if (expired < 0)
            {
                kill(-pid, SIGKILL);
                waitpid(pid, &status, 0);
                return -1;
            }

            if (expired == 1)
            {
                result->timed_out = 1;

                /* Kill the entire job process group, not just the shell. */
                kill(-pid, SIGKILL);

                while (waitpid(pid, &status, 0) < 0)
                {
                    if (errno != EINTR)
                    {
                        return -1;
                    }
                }

                break;
            }
        }

        /* Avoid busy-waiting while the job is still running. */
        struct timespec pause_time = {0, 10000000L};
        nanosleep(&pause_time, NULL);
    }

    if (WIFEXITED(status))
    {
        result->exit_code = WEXITSTATUS(status);
    }
    else if (WIFSIGNALED(status))
    {
        result->term_signal = WTERMSIG(status);
    }

    return 0;
}
