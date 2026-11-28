#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <arpa/inet.h>

#include "resources.h"
#include "discovery.h"
#include "protocol.h"
#include "log.h"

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
        log_line("[WORKER] Warning: could not detect system resources, "
                 "using the values given.");
        return 0;
    }

    if (args->cores > resources.total_cores)
    {
        log_line("[WORKER] Warning: -cores %d is more than this machine has; "
                 "clamping to %d.",
                 args->cores, resources.total_cores);
        args->cores = resources.total_cores;
    }

    if ((uint64_t)args->ram_mb > resources.total_ram_mb)
    {
        log_line("[WORKER] Warning: -ram %d MB is more than this machine has; "
                 "clamping to %llu MB.",
                 args->ram_mb, (unsigned long long)resources.total_ram_mb);
        args->ram_mb = (int)resources.total_ram_mb;
    }

    return 0;
}

int main(int argc, char *argv[])
{
    worker_args_t args;

    if (parse_args(argc, argv, &args) != 0)
    {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    clamp_capacity(&args);

    char scheduler_ip[INET_ADDRSTRLEN];
    int scheduler_port = args.fallback_port;

    if (discovery_find(
            scheduler_ip,
            sizeof(scheduler_ip),
            &scheduler_port,
            args.discovery_port,
            args.has_fallback ? args.fallback_ip : NULL,
            args.fallback_port) != 0)
    {
        fprintf(stderr, "Error: Could not find Scheduler.\n");
        return EXIT_FAILURE;
    }

    log_line("[WORKER] Scheduler at %s:%d. Capacity: %d cores, %d MB RAM, %d GPU.",
             scheduler_ip, scheduler_port, args.cores, args.ram_mb, args.gpus);

    return EXIT_SUCCESS;
}
