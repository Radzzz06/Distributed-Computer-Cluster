#include "discovery.h"
#include "protocol.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "serve") == 0)
    {
        if (discovery_serve(DISCOVERY_PORT, DEFAULT_TCP_PORT) != 0)
        {
            fprintf(stderr, "discovery_serve failed\n");
            return 1;
        }
        while (1)
        {
            pause();
        }
    }

    if (argc == 2 && strcmp(argv[1], "find") == 0)
    {
        char ip[64];
        int port = 0;

        // No fallback here, so we test real discovery only
        if (discovery_find(ip, sizeof(ip), &port, DISCOVERY_PORT, NULL, 0) == 0)
        {
            printf("RESULT: scheduler is at %s:%d\n", ip, port);
            return 0;
        }

        printf("RESULT: not found\n");
        return 1;
    }

    fprintf(stderr, "usage: %s serve | find\n", argv[0]);
    return 1;
}