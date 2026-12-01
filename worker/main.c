#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <poll.h>
#include <errno.h>
#include <arpa/inet.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "cache.h"
#include "resources.h"
#include "discovery.h"
#include "protocol.h"
#include "log.h"
#include "net.h"
#include "runner.h"
#include "sched_link.h"
#include "telemetry.h"

/* Set by the SIGINT handler; Ctrl+C means "drain", like typing it. */
static volatile sig_atomic_t got_sigint = 0;
static int draining = 0;

typedef struct
{
    char fallback_ip[256];
    int fallback_port;
    int has_fallback;

    int cores;
    int ram_mb;
    int gpus;
    int discovery_port;
} worker_args_t;

static void print_usage(const char *program)
{
    fprintf(stderr,
            "Usage: %s [<scheduler_ip> <scheduler_port>] -cores <num> -ram <MB> "
            "[-gpu <num>] [-discovery-port <port>]\n",
            program);
}

/* Parse a whole decimal number and check that it lies in [min, max]. */
static int parse_int(const char *text, long min, long max, int *out)
{
    char *end;
    long value;

    if (text == NULL || *text == '\0')
    {
        return -1;
    }

    errno = 0;
    value = strtol(text, &end, 10);

    if (errno != 0 || *end != '\0' || value < min || value > max)
    {
        return -1;
    }

    *out = (int)value;
    return 0;
}

/*
 * ./worker [<scheduler_ip> <scheduler_port>] -cores <num> -ram <MB>
 *          [-gpu <num>] [-discovery-port <port>]
 */
static int parse_args(int argc, char *argv[], worker_args_t *args)
{
    int have_cores = 0;
    int have_ram = 0;
    int positional = 0;

    memset(args, 0, sizeof(*args));
    args->discovery_port = DISCOVERY_PORT;

    for (int i = 1; i < argc; i++)
    {
        const char *arg = argv[i];

        if (arg[0] == '-' && i + 1 >= argc)
        {
            fprintf(stderr, "Error: %s needs a value.\n", arg);
            return -1;
        }

        if (strcmp(arg, "-cores") == 0)
        {
            if (parse_int(argv[++i], 1, 4096, &args->cores) != 0)
            {
                fprintf(stderr, "Error: -cores must be a positive number.\n");
                return -1;
            }
            have_cores = 1;
        }
        else if (strcmp(arg, "-ram") == 0)
        {
            if (parse_int(argv[++i], 1, INT_MAX, &args->ram_mb) != 0)
            {
                fprintf(stderr, "Error: -ram must be a positive number of MB.\n");
                return -1;
            }
            have_ram = 1;
        }
        else if (strcmp(arg, "-gpu") == 0)
        {
            if (parse_int(argv[++i], 0, 1024, &args->gpus) != 0)
            {
                fprintf(stderr, "Error: -gpu must be 0 or more.\n");
                return -1;
            }
        }
        else if (strcmp(arg, "-discovery-port") == 0)
        {
            if (parse_int(argv[++i], 1, 65535, &args->discovery_port) != 0)
            {
                fprintf(stderr, "Error: -discovery-port must be 1-65535.\n");
                return -1;
            }
        }
        else if (arg[0] == '-')
        {
            fprintf(stderr, "Error: unknown option %s.\n", arg);
            return -1;
        }
        else if (positional == 0)
        {
            if (strlen(arg) >= sizeof(args->fallback_ip))
            {
                fprintf(stderr, "Error: scheduler address is too long.\n");
                return -1;
            }
            strcpy(args->fallback_ip, arg);
            positional++;
        }
        else if (positional == 1)
        {
            if (parse_int(arg, 1, 65535, &args->fallback_port) != 0)
            {
                fprintf(stderr, "Error: invalid scheduler port %s.\n", arg);
                return -1;
            }
            positional++;
        }
        else
        {
            fprintf(stderr, "Error: unexpected argument %s.\n", arg);
            return -1;
        }
    }

    if (positional == 1)
    {
        fprintf(stderr, "Error: give both the scheduler IP and port, or neither.\n");
        return -1;
    }

    if (!have_cores || !have_ram)
    {
        fprintf(stderr, "Error: -cores and -ram are required.\n");
        return -1;
    }

    args->has_fallback = (positional == 2);
    return 0;
}

/* Never advertise more cores or RAM than this machine really has. */
static int clamp_capacity(worker_args_t *args)
{
    worker_resources_t resources;

    if (worker_get_resources(&resources) != 0)
    {
        wlog("Warning: could not detect system resources, "
                 "using the values given.");
        return 0;
    }

    if (args->cores > resources.total_cores)
    {
        wlog("Warning: -cores %d is more than this machine has; "
                 "clamping to %d.",
                 args->cores, resources.total_cores);
        args->cores = resources.total_cores;
    }

    if ((uint64_t)args->ram_mb > resources.total_ram_mb)
    {
        wlog("Warning: -ram %d MB is more than this machine has; "
                 "clamping to %llu MB.",
                 args->ram_mb, (unsigned long long)resources.total_ram_mb);
        args->ram_mb = (int)resources.total_ram_mb;
    }

    return 0;
}

/*
 * Find the scheduler: UDP discovery first, the command-line address only
 * after every discovery retry has failed.
 */
static int find_scheduler(const worker_args_t *args, char *ip, size_t ip_size,
                          int *port)
{
    wlog("Looking for scheduler via UDP discovery (port %d)...",
         args->discovery_port);

    if (discovery_find(ip, ip_size, port, args->discovery_port, NULL, 0) == 0)
    {
        wlog("Scheduler found at %s:%d.", ip, *port);
        return 0;
    }

    if (!args->has_fallback)
    {
        wlog("No discovery reply and no fallback address given.");
        return -1;
    }

    if (strlen(args->fallback_ip) >= ip_size)
    {
        return -1;
    }

    strcpy(ip, args->fallback_ip);
    *port = args->fallback_port;
    wlog("No discovery reply, using fallback %s:%d", ip, *port);
    return 0;
}

/* Send MSG_REGISTER and wait for the worker ID. */
static int register_with_scheduler(int fd, const worker_args_t *args)
{
    register_msg_t request;
    uint8_t type;
    void *payload = NULL;
    uint32_t length = 0;
    struct timeval timeout = {10, 0};
    struct timeval no_timeout = {0, 0};

    memset(&request, 0, sizeof(request));
    request.cores = (uint32_t)args->cores;
    request.ram_mb = (uint32_t)args->ram_mb;
    request.gpus = (uint32_t)args->gpus;

    if (sched_link_send(MSG_REGISTER, &request, sizeof(request)) != 0)
    {
        wlog("Could not send registration: %s", strerror(errno));
        return -1;
    }

    /* Do not hang forever if the other side never answers. */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    if (msg_recv(fd, &type, &payload, &length) != 0)
    {
        wlog("No registration reply from scheduler.");
        return -1;
    }

    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &no_timeout, sizeof(no_timeout));

    if (type == MSG_ERROR)
    {
        wlog("Scheduler refused registration: %.*s", (int)length,
             payload ? (char *)payload : "");
        free(payload);
        return -1;
    }

    if (type != MSG_REGISTER_OK || length < sizeof(register_ok_msg_t))
    {
        wlog("Unexpected reply to registration (type %d).", type);
        free(payload);
        return -1;
    }

    register_ok_msg_t reply;
    memcpy(&reply, payload, sizeof(reply));
    free(payload);

    if (reply.worker_id == 0)
    {
        wlog("Scheduler sent an invalid worker ID.");
        return -1;
    }

    sched_link_set_worker_id((int)reply.worker_id);
    wlog("Registered successfully. ID: %u. Capacity: %d Cores, %dMB RAM, %d GPU.",
         reply.worker_id, args->cores, args->ram_mb, args->gpus);
    return 0;
}

/* Discover, connect and register. Returns 0 once registered. */
static int connect_and_register(const worker_args_t *args)
{
    char ip[256];
    int port = 0;
    int fd;

    if (find_scheduler(args, ip, sizeof(ip), &port) != 0)
    {
        return -1;
    }

    wlog("Connecting to scheduler at %s:%d...", ip, port);

    fd = net_connect(ip, port);
    if (fd < 0)
    {
        wlog("Could not connect to %s:%d.", ip, port);
        return -1;
    }

    sched_link_attach(fd);

    if (register_with_scheduler(fd, args) != 0)
    {
        sched_link_detach();
        return -1;
    }

    /* Tell the scheduler which programs survived in our cache. */
    cache_send_report();

    return 0;
}

static void on_sigint(int signal_number)
{
    (void)signal_number;
    got_sigint = 1;
}

/* Stop taking new jobs, finish the running ones, then exit. */
static void start_drain(void)
{
    if (draining)
    {
        wlog("Already draining (%d active jobs).", runner_active_count());
        return;
    }

    draining = 1;
    wlog("Draining initiated locally.");
    sched_link_send(MSG_DRAIN_NOTICE, NULL, 0);
}

/* Handle one admin command typed on stdin. Returns -1 once stdin closed. */
static int handle_stdin(void)
{
    char line[128];
    ssize_t length = read(STDIN_FILENO, line, sizeof(line) - 1);

    if (length <= 0)
    {
        return -1;
    }

    line[length] = '\0';
    line[strcspn(line, "\r\n")] = '\0';

    if (strcmp(line, "drain") == 0)
    {
        start_drain();
    }
    else if (line[0] != '\0')
    {
        wlog("Unknown command '%s' (only 'drain' is supported).", line);
    }

    return 0;
}

/*
 * Read and handle scheduler messages and stdin commands.
 * Returns 1 once a drain has finished, 0 if the connection dropped.
 */
static int serve_scheduler(void)
{
    int fd = sched_link_fd();
    int stdin_open = 1;

    while (1)
    {
        struct pollfd fds[2];
        int count = 1;
        uint8_t type;
        void *payload = NULL;
        uint32_t length = 0;

        fds[0].fd = fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        if (stdin_open)
        {
            fds[1].fd = STDIN_FILENO;
            fds[1].events = POLLIN;
            fds[1].revents = 0;
            count = 2;
        }

        int ready = poll(fds, (nfds_t)count, 200);

        if (got_sigint)
        {
            got_sigint = 0;
            printf("\n");
            start_drain();
        }

        if (draining && runner_active_count() == 0)
        {
            wlog("Drain complete (0 active jobs). Exiting gracefully.");
            return 1;
        }

        if (ready <= 0)
        {
            continue;
        }

        if (stdin_open && (fds[1].revents & (POLLIN | POLLHUP)) &&
            handle_stdin() != 0)
        {
            stdin_open = 0;
        }

        if (!(fds[0].revents & (POLLIN | POLLHUP | POLLERR)))
        {
            continue;
        }

        if (msg_recv(fd, &type, &payload, &length) != 0)
        {
            wlog("Lost connection to scheduler.");
            return 0;
        }

        switch (type)
        {
        case MSG_JOB_ASSIGN:
            runner_handle_assign(payload ? (char *)payload : "", length);
            break;

        case MSG_BINARY_SEND:
            runner_handle_binary(payload ? (char *)payload : "", length);
            break;

        case MSG_BINARY_CACHED:
            runner_handle_cached(payload ? (char *)payload : "", length);
            break;

        case MSG_CHECKPOINT_PUSH:
            runner_handle_checkpoint(payload ? (char *)payload : "", length);
            break;

        case MSG_KILL:
            runner_handle_kill(payload ? (char *)payload : "", length);
            break;

        case MSG_ERROR:
            wlog("Scheduler error: %.*s", (int)length,
                 payload ? (char *)payload : "");
            break;

        default:
            wlog("Ignoring unexpected message type %d (%u bytes).", type,
                 length);
            break;
        }

        free(payload);
    }
}

int main(int argc, char *argv[])
{
    worker_args_t args;

    if (parse_args(argc, argv, &args) != 0)
    {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    /* A closed socket must give an error from send(), not kill the worker. */
    signal(SIGPIPE, SIG_IGN);

    /* No SA_RESTART, so Ctrl+C interrupts poll() and we can start draining. */
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_sigint;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);

    clamp_capacity(&args);
    cache_init();

    if (geteuid() != 0)
    {
        wlog("Warning: not running as root. Jobs will run without "
             "privilege dropping (no chown, no switch to nobody).");
    }

    if (connect_and_register(&args) != 0)
    {
        fprintf(stderr, "Error: Could not find Scheduler.\n");
        return EXIT_FAILURE;
    }

    if (telemetry_start_heartbeats() != 0)
    {
        fprintf(stderr, "Error: could not start the heartbeat thread.\n");
        return EXIT_FAILURE;
    }

    wlog("Heartbeat active. Waiting for jobs...");

    while (serve_scheduler() == 0)
    {
        /* Connection lost: kill our jobs and come back as a new worker. */
        sched_link_detach();
        runner_stop_all();

        if (draining)
        {
            wlog("Lost connection while draining. Exiting.");
            return EXIT_SUCCESS;
        }

        wlog("Running jobs killed. Registering again as a new worker...");

        while (connect_and_register(&args) != 0)
        {
            if (got_sigint)
            {
                return EXIT_FAILURE;
            }

            sleep(2);
        }

        wlog("Heartbeat active. Waiting for jobs...");
    }

    sched_link_detach();
    return EXIT_SUCCESS;
}
