#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <arpa/inet.h>

#include "resources.h"
#include "discovery.h"
#include "protocol.h"

int main(int argc, char *argv[])
{
    if (argc != 3)
    {
        fprintf(stderr, "Usage: %s <scheduler-ip> <scheduler-port>\n", argv[0]);
        return EXIT_FAILURE;
    }

    struct in_addr scheduler_address;

    if (inet_pton(AF_INET, argv[1], &scheduler_address) != 1)
    {
        fprintf(stderr, "Error: Invalid scheduler IP address.\n");
        return EXIT_FAILURE;
    }

    char *end;
    errno = 0;
    long port = strtol(argv[2], &end, 10);

    if (errno != 0 || *argv[2] == '\0' || *end != '\0' ||
        port < 1 || port > 65535)
    {
        fprintf(stderr, "Error: Invalid scheduler port.\n");
        return EXIT_FAILURE;
    }

    char scheduler_ip[INET_ADDRSTRLEN];
    int scheduler_port = (int)port;

    printf("Searching for Scheduler...\n");

    if (discovery_find(
            scheduler_ip,
            sizeof(scheduler_ip),
            &scheduler_port,
            DISCOVERY_PORT,
            argv[1],
            (int)port
        ) != 0)
    {
        fprintf(stderr, "Error: Could not find Scheduler.\n");
        return EXIT_FAILURE;
    }

    worker_resources_t resources;

    if (worker_get_resources(&resources) != 0)
    {
        perror("Error: Could not detect system resources");
        return EXIT_FAILURE;
    }

    printf("Worker starting...\n");
    printf("Scheduler IP: %s\n", scheduler_ip);
    printf("Scheduler port: %d\n", scheduler_port);

    printf("Available CPU cores: %d\n", resources.total_cores);
    printf("Total RAM: %llu MB\n", (unsigned long long)resources.total_ram_mb);
    printf("Available RAM: %llu MB\n", (unsigned long long)resources.available_ram_mb);

    printf("1-minute load average: %.2f\n", resources.load_avg_1min);
    printf("5-minute load average: %.2f\n", resources.load_avg_5min);
    printf("15-minute load average: %.2f\n", resources.load_avg_15min);

    printf("Normalized 1-minute load: %.2f\n", resources.normalized_load_1min);
    printf("Normalized 5-minute load: %.2f\n", resources.normalized_load_5min);
    printf("Normalized 15-minute load: %.2f\n", resources.normalized_load_15min);

    return EXIT_SUCCESS;
}
