// The client: finds the scheduler, logs in, then reads commands from the keyboard while also listening for [Event] messages from the scheduler
#include "commands.h"
#include "discovery.h"
#include "display.h"
#include "net.h"
#include "protocol.h"
#include "types.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>

static int valid_username(const char *s);

// Client state
static int sock = -1;  // TCP socket to the scheduler
static char username[MAX_USER_LEN] = "";
static char fallback_ip[64] = "";         
static int fallback_port = 0;
static int discovery_port = DISCOVERY_PORT;

static int following_job = 0;  // job id during "logs -f", else 0
static int waiting_reply = 0;  // 1 while a command's answer hasn't arrived
static time_t waiting_since = 0; // when we started waiting
static char last_cmd[32] = ""; // name of the last command sent

#define REPLY_TIMEOUT_SEC 5

// Keyboard bytes not handled yet. Lines wait here while we wait for a reply or follow logs, so a fast typist (or a script) never loses a command
static char inbuf[8192];
static size_t inlen = 0;

static volatile sig_atomic_t got_sigint = 0;

static void on_sigint(int sig)
{
    (void)sig;
    got_sigint = 1; 
}

static void usage(const char *prog)
{
    fprintf(stderr, "Usage: %s [<scheduler_ip> <scheduler_port>] [-user <username>] " "[-discovery-port <port>]\n", prog);
}

static int parse_port(const char *text)
{
    char *end;
    long p = strtol(text, &end, 10);
    if (*text == '\0' || *end != '\0' || p < 1 || p > 65535)
     {
        return -1;
    }
    return (int)p;
}

static int parse_args(int argc, char *argv[])
{
    int positional = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-user") == 0 && i + 1 < argc) 
        {
            snprintf(username, sizeof(username), "%s", argv[++i]);
            if (!valid_username(username)) return -1;
        } else if (strcmp(argv[i], "-discovery-port") == 0 && i + 1 < argc) 
        {
            discovery_port = parse_port(argv[++i]);
            if (discovery_port < 0) return -1;
        } else if (argv[i][0] != '-' && positional == 0) 
        {
            snprintf(fallback_ip, sizeof(fallback_ip), "%s", argv[i]);
            positional++;
        } else if (argv[i][0] != '-' && positional == 1) 
        {
            fallback_port = parse_port(argv[i]);
            if (fallback_port < 0) return -1;
            positional++;
        } 
        else 
        {
            return -1;
        }
    }

    // IP and port must be given together
    if (positional == 1) 
    {
        return -1;
    }
    return 0;
}

// Reads one line straight from fd 0, one byte at a time.
// Returns the line length (0 for an empty line), or -1 on end of input or Ctrl+C.
// Characters past size-1 are read and dropped, so they don't spill into the next line.
static int read_line_raw(char *buf, size_t size)
{
    size_t len = 0;
    int got_any = 0;
    char c;

    while (1)
    {
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n < 0 && errno == EINTR)
        {
            if (got_sigint) return -1;
            continue;
        }
        if (n <= 0)
        {
            if (!got_any) return -1; // stdin closed before anything was typed
            break;
        }
        got_any = 1;
        if (c == '\n') break;
        if (c != '\r' && len + 1 < size) buf[len++] = c;
    }
    buf[len] = '\0';
    return (int)len;
}

static int valid_username(const char *s)
{
    size_t len = strlen(s);
    if (len == 0 || len >= MAX_USER_LEN)
    {
        return 0;
    }
    for (size_t i = 0; i < len; i++)
    {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '_' && c != '-' && c != '.')
        {
            return 0;
        }
    }
    return 1;
}

// Asks for a username if -user wasn't given
static int ask_username(void)
{
    while (username[0] == '\0') 
    {
        printf("Username: ");
        fflush(stdout);

        char line[128];
        if (read_line_raw(line, sizeof(line)) < 0)
        {
            if (got_sigint) printf("\n");
            return -1; // stdin closed or Ctrl+C
        }
        if (!valid_username(line))
        {
            printf("Username must be 1-%d characters (letters, digits, '_', '-', '.').\n", MAX_USER_LEN - 1);
            continue;
        }
        strcpy(username, line); // length was checked above
    }
    return 0;
}

// Discovery -> TCP connect -> send username -> wait for LOGIN_OK
static int connect_and_login(void)
{
    char ip[64];
    int port = 0;

    const char *fb_ip = (fallback_ip[0] != '\0') ? fallback_ip : NULL;

    if (discovery_find(ip, sizeof(ip), &port, discovery_port, fb_ip, fallback_port) != 0)
    {
        if (got_sigint)
        {
            printf("\n");
            return -1;   // Ctrl+C during discovery: just quit
        }
        display_info("Could not find the scheduler (no discovery reply, no fallback).");
        return -1;
    }

    sock = net_connect(ip, port);
    if (sock < 0) 
    {
        display_info("Could not connect to %s:%d.", ip, port);
        return -1;
    }
    display_info("Connected to Scheduler.");

    // Only prompts the first time after a reconnect the saved name is reused
    if (ask_username() != 0) 
    {
        return -1;
    }

    // Username is the first message, sent with its '\0'
    if (msg_send(sock, MSG_LOGIN, username, (uint32_t)strlen(username) + 1) != 0) 
    {
        return -1;
    }

    uint8_t type;
    void *payload = NULL;
    uint32_t len = 0;

    if (msg_recv(sock, &type, &payload, &len) != 0) 
    {
        display_info("Scheduler closed the connection during login.");
        return -1;
    }

    int ok = (type == MSG_LOGIN_OK);
    if (!ok && type == MSG_ERROR)
    {
        const char *text = payload;
        while (len > 0 && text[len - 1] == '\0') len--;
        display_error(text, len);
    }
    free(payload);

    if (!ok) {
        return -1;
    }
    printf("Logged in as %s.\n", username);
    return 0;
}

// Called when the scheduler connection drops. Runs discovery again
static int reconnect(void)
{
    if (sock >= 0) 
    {
        close(sock);
        sock = -1;
    }
    display_info("Lost connection to scheduler. Reconnecting...");

    for (int attempt = 1; attempt <= 10; attempt++) 
    {
        if (got_sigint) 
        {
            return -1;
        }
        if (connect_and_login() == 0) 
        {
            waiting_reply = 0;

            // Keep following the same job after the reconnect
            if (following_job > 0)
            {
                char line[64];
                snprintf(line, sizeof(line), "logs %d -f", following_job);
                msg_send(sock, MSG_CMD, line, (uint32_t)strlen(line) + 1);
            } 
            else 
            {
                display_prompt();
            }
            return 0;
        }
        if (sock >= 0) 
        {
            close(sock);
            sock = -1;
        }
        sleep(2);
    }
    return -1;
}

// Handles one message that arrived from the scheduler
static void handle_message(uint8_t type, const char *payload, uint32_t len)
{
    // Text messages end with '\0'
    if (type != MSG_LOG_DATA) 
    {
        while (len > 0 && payload[len - 1] == '\0') len--;
    }

    switch (type) 
    {
    case MSG_EVENT:
        display_event(payload, len);
        if (!waiting_reply && following_job == 0)
        {
            display_prompt();
        }
        break;

    case MSG_CMD_REPLY:
        display_reply(payload, len, last_cmd);
        waiting_reply = 0;
        if (following_job == 0) 
        {
            display_prompt();
        }
        break;

    case MSG_ERROR:
        display_error(payload, len);
        waiting_reply = 0;
        following_job = 0;   // a failed "logs -f" ends follow mode
        display_prompt();
        break;

    case MSG_LOG_DATA: 
    {
        int job_id = 0;
        int finished = display_log_data(payload, len, &job_id);
        if (finished < 0) 
        {
            break; 
        }

        if (following_job != 0 && job_id == following_job) 
        {
            // Follow mode: keep printing until the "finished" flag arrives
            waiting_reply = 0;
            if (finished == 1) 
            {
                display_end_line();
                printf("Job %d finished\n", job_id);
                following_job = 0;
                display_prompt();
            }
        }
        else 
        {
            // Plain "logs <id>": one answer, then back to the prompt
            display_end_line();
            waiting_reply = 0;
            display_prompt();
        }
        break;
    }

    default:
        break;   // unknown message types are ignored
    }
}

// Handles one line typed by the user. Returns 1 if the client should exit
static int handle_input_line(const char *line)
{
    cmd_t cmd;
    cmd_result_t r = commands_prepare(line, &cmd);

    if (r == CMD_EXIT) 
    {
        return 1;
    }
    if (r != CMD_SEND)
    {
        display_prompt();
        return 0;
    }

    if (msg_send(sock, MSG_CMD, cmd.line, (uint32_t)strlen(cmd.line) + 1) != 0) 
    {
        return 0;   // the main loop will notice the broken socket and reconnect
    }

    snprintf(last_cmd, sizeof(last_cmd), "%s", cmd.name);
    waiting_reply = cmd.wants_reply;
    waiting_since = time(NULL);
    following_job = cmd.follow_job;
    return 0;
}

// Handles buffered lines, but only while we're free (not waiting, not following)
static int process_buffered_lines(void)
{
    char *start = inbuf;
    char *newline;
    int quit = 0;

    while (!waiting_reply && following_job == 0 && (newline = memchr(start, '\n', inlen - (size_t)(start - inbuf))) != NULL) 
    {
        *newline = '\0';
        if (handle_input_line(start)) 
        {
            quit = 1;
            break;
        }
        start = newline + 1;
    }

    // Move the unhandled bytes to the front of the buffer
    inlen -= (size_t)(start - inbuf);
    memmove(inbuf, start, inlen);
    return quit;
}

// 1 if the buffer holds at least one complete line
static int have_buffered_line(void)
{
    return memchr(inbuf, '\n', inlen) != NULL;
}

// Ctrl+C: stop following if we are, otherwise quit
static int handle_sigint(void)
{
    got_sigint = 0;

    if (following_job == 0) 
    {
        printf("\n");
        return 1;
    }

    char line[64];
    snprintf(line, sizeof(line), "unfollow %d", following_job);
    msg_send(sock, MSG_CMD, line, (uint32_t)strlen(line) + 1);

    display_end_line();
    printf("\n");
    display_info("Stopped following Job %d.", following_job);
    following_job = 0;
    waiting_reply = 0;
    display_prompt();
    return 0;
}

int main(int argc, char *argv[])
{
    if (parse_args(argc, argv) != 0) 
    {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    // SIGINT must interrupt poll(), so no SA_RESTART
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);

    // Ctrl+C stops a scheduler search instead of being ignored
    discovery_set_cancel_flag(&got_sigint);

    // Writing to a closed socket should give an error, not kill us
    signal(SIGPIPE, SIG_IGN);

    if (connect_and_login() != 0) 
    {
        return EXIT_FAILURE;
    }
    display_prompt();

    int stdin_open = 1;

    while (1)
    {
        int busy = waiting_reply || following_job != 0;

        struct pollfd fds[2];
        int nfds = 0;

        fds[nfds].fd = sock;
        fds[nfds].events = POLLIN;
        nfds++;

        // Only read more keyboard input when we're free to act on it
        int poll_stdin = stdin_open && !busy && !have_buffered_line();
        if (poll_stdin) 
        {
            fds[nfds].fd = STDIN_FILENO;
            fds[nfds].events = POLLIN;
            nfds++;
        }

        // Wake up every second while waiting (reply timeout) or after input ended
        int timeout_ms = (busy || !stdin_open) ? 1000 : -1;
        int ready = poll(fds, nfds, timeout_ms);

        if (got_sigint) 
        {
            if (handle_sigint()) break;
            continue;
        }
        if (ready < 0) 
        {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }

        // Message from the scheduler
        if (ready > 0 && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) 
        {
            uint8_t type;
            void *payload = NULL;
            uint32_t len = 0;

            if (msg_recv(sock, &type, &payload, &len) != 0) 
            {
                if (reconnect() != 0) 
                {
                    display_info("Giving up, scheduler unreachable.");
                    break;
                }
                continue;
            }
            handle_message(type, payload, len);
            free(payload);
        }

        // Keyboard input
        if (ready > 0 && poll_stdin && (fds[1].revents & (POLLIN | POLLHUP))) 
        {
            ssize_t n = read(STDIN_FILENO, inbuf + inlen, sizeof(inbuf) - inlen);
            if (n <= 0) 
            {
                stdin_open = 0;   // Ctrl+D or end of a piped script
            }
            else 
            {
                inlen += (size_t)n;
                if (inlen == sizeof(inbuf) && !have_buffered_line()) 
                {
                    inlen = 0;    // one absurdly long line, drop it
                }
            }
        }

        // Don't wait forever for an answer that isn't coming
        if (waiting_reply && time(NULL) - waiting_since >= REPLY_TIMEOUT_SEC) 
        {
            display_info("No reply from scheduler for '%s'.", last_cmd);
            waiting_reply = 0;
            if (following_job == 0) display_prompt();
        }

        if (process_buffered_lines()) break;

        // Script finished: once everything is answered and quiet, exit
        if (!stdin_open && ready == 0 && !waiting_reply && following_job == 0 && !have_buffered_line()) 
        {
            break;
        }
    }

    if (sock >= 0) 
    {
        close(sock);
    }
    return EXIT_SUCCESS;
}
