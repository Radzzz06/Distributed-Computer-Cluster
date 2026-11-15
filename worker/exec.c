#define _POSIX_C_SOURCE 200809L

#include "exec.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

int worker_execute_job(const job_t *job, worker_exec_result_t *result)
{
    int pipe_fd[2];
    pid_t pid;
    int status = 0;
    int child_finished = 0;
    int pipe_finished = 0;
    struct timespec deadline;

    if (job == NULL || result == NULL || job->cmd[0] == '\0')
    {
        errno = EINVAL;
        return -1;
    }

    memset(result, 0, sizeof(*result));
    result->exit_code = -1;

    if (job->timeout_s > 0)
    {
        if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0)
        {
            return -1;
        }

        deadline.tv_sec += job->timeout_s;
    }

    if (pipe(pipe_fd) < 0)
    {
        return -1;
    }

    pid = fork();

    if (pid < 0)
    {
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        return -1;
    }

    if (pid == 0)
    {
        close(pipe_fd[0]);

        /* Put the job in its own process group for timeout termination. */
        if (setpgid(0, 0) < 0)
        {
            _exit(126);
        }

        if (dup2(pipe_fd[1], STDOUT_FILENO) < 0 ||
            dup2(pipe_fd[1], STDERR_FILENO) < 0)
        {
            _exit(126);
        }

        close(pipe_fd[1]);

        execl("/bin/sh", "sh", "-c", job->cmd, (char *)NULL);
        _exit(127);
    }

    close(pipe_fd[1]);

    /*
     * The parent also attempts to establish the process group.
     * This reduces the race between fork() and timeout handling.
     */
    if (setpgid(pid, pid) < 0 && errno != EACCES && errno != ESRCH)
    {
        kill(pid, SIGKILL);
        close(pipe_fd[0]);
        waitpid(pid, NULL, 0);
        return -1;
    }

    int flags = fcntl(pipe_fd[0], F_GETFL, 0);

    if (flags < 0 || fcntl(pipe_fd[0], F_SETFL, flags | O_NONBLOCK) < 0)
    {
        kill(-pid, SIGKILL);
        close(pipe_fd[0]);
        waitpid(pid, NULL, 0);
        return -1;
    }

    while (!child_finished || !pipe_finished)
    {
        struct pollfd descriptor;
        descriptor.fd = pipe_fd[0];
        descriptor.events = POLLIN | POLLHUP;
        descriptor.revents = 0;

        int poll_result = poll(&descriptor, 1, 50);

        if (poll_result < 0 && errno != EINTR)
        {
            kill(-pid, SIGKILL);
            close(pipe_fd[0]);
            if (!child_finished)
            {
                waitpid(pid, NULL, 0);
            }
            return -1;
        }

        /* Read everything currently available without blocking. */
        if (!pipe_finished &&
            (poll_result > 0 || poll_result == 0))
        {
            char buffer[4096];

            while (1)
            {
                ssize_t bytes = read(pipe_fd[0], buffer, sizeof(buffer));

                if (bytes > 0)
                {
                    save_output(result, buffer, (size_t)bytes);
                }
                else if (bytes == 0)
                {
                    pipe_finished = 1;
                    break;
                }
                else
                {
                    if (errno == EINTR)
                    {
                        continue;
                    }

                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                    {
                        break;
                    }

                    kill(-pid, SIGKILL);
                    close(pipe_fd[0]);
                    if (!child_finished)
                    {
                        waitpid(pid, NULL, 0);
                    }
                    return -1;
                }
            }
        }

        if (!child_finished)
        {
            pid_t wait_result = waitpid(pid, &status, WNOHANG);

            if (wait_result == pid)
            {
                child_finished = 1;
            }
            else if (wait_result < 0 && errno != EINTR)
            {
                kill(-pid, SIGKILL);
                close(pipe_fd[0]);
                return -1;
            }
        }

        if (job->timeout_s > 0 && !result->timed_out)
        {
            int expired = deadline_reached(deadline);

            if (expired < 0)
            {
                kill(-pid, SIGKILL);
                close(pipe_fd[0]);
                if (!child_finished)
                {
                    waitpid(pid, NULL, 0);
                }
                return -1;
            }

            /*
             * The shell may exit while background processes still hold
             * the output pipe open. Enforce the timeout on the whole
             * process group, not just the original shell.
             */
            if (expired == 1 && (!child_finished || !pipe_finished))
            {
                result->timed_out = 1;

                /* Terminate the shell and any remaining child processes. */
                kill(-pid, SIGKILL);

                /* Reap the original child only if it has not exited yet. */
                if (!child_finished)
                {
                    while (waitpid(pid, &status, 0) < 0)
                    {
                        if (errno != EINTR)
                        {
                            close(pipe_fd[0]);
                            return -1;
                        }
                    }

                    child_finished = 1;
                }
            }
        }
    }

    close(pipe_fd[0]);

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