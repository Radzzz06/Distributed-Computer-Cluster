
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <arpa/inet.h>

int main(int argc, char *argv[])
{
    if (argc != 3)
    {
        fprintf(stderr, "Usage: %s <scheduler-ip> <scheduler-port>\n", argv[0]);
        return EXIT_FAILURE;
    }

    struct in_addr scheduler_address;

    // Check that the supplied scheduler address is a valid IPv4 address.
    if (inet_pton(AF_INET, argv[1], &scheduler_address) != 1)
    {
        fprintf(stderr, "Error: Invalid scheduler IP address.\n");
        return EXIT_FAILURE;
    }

    char *end;
    errno = 0;
    long port = strtol(argv[2], &end, 10);

    // Reject invalid numbers and ports outside the TCP port range.
    if (errno != 0 || *argv[2] == '\0' || *end != '\0' ||
        port < 1 || port > 65535)
    {
        fprintf(stderr, "Error: Invalid scheduler port.\n");
        return EXIT_FAILURE;
    }

    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);

    // Resource detection must succeed before the Worker can register.
    if (cores < 1 || pages < 1 || page_size < 1)
    {
        fprintf(stderr, "Error: Could not detect system resources.\n");
        return EXIT_FAILURE;
    }

    long long ram_mb = ((long long)pages * page_size) / (1024 * 1024);

    printf("Worker starting...\n");
    printf("Scheduler IP: %s\n", argv[1]);
    printf("Scheduler port: %ld\n", port);
    printf("Available CPU cores: %ld\n", cores);
    printf("Total RAM: %lld MB\n", ram_mb);

    return EXIT_SUCCESS;
}
