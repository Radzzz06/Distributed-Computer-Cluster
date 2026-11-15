#include "discovery.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

int discovery_find(
    char *ip,
    size_t ip_size,
    int *port,
    int discovery_port,
    const char *fallback_ip,
    int fallback_port
)
{
    int fd;
    int retries;
    int broadcast = 1;

    struct sockaddr_in destination;
    struct sockaddr_in sender;

    char reply[256];

    if (ip == NULL || ip_size == 0 || port == NULL)
    {
        return -1;
    }

    if (discovery_port <= 0 || discovery_port > 65535)
    {
        return -1;
    }

    if (fallback_port < 0 || fallback_port > 65535)
    {
        return -1;
    }

    fd = socket(AF_INET, SOCK_DGRAM, 0);

    if (fd < 0)
    {
        goto fallback;
    }

    if (setsockopt(
            fd,
            SOL_SOCKET,
            SO_BROADCAST,
            &broadcast,
            sizeof(broadcast)
        ) < 0)
    {
        close(fd);
        goto fallback;
    }

    memset(&destination, 0, sizeof(destination));

    destination.sin_family = AF_INET;
    destination.sin_port = htons(discovery_port);
    destination.sin_addr.s_addr = htonl(INADDR_BROADCAST);

    for (retries = 0; retries < DISCOVERY_RETRIES; retries++)
    {
        ssize_t sent;

        sent = sendto(
            fd,
            DISCOVERY_REQ,
            strlen(DISCOVERY_REQ),
            0,
            (struct sockaddr *)&destination,
            sizeof(destination)
        );

        if (sent < 0)
        {
            continue;
        }

        while (1)
        {
            fd_set readfds;
            struct timeval timeout;
            socklen_t sender_len = sizeof(sender);

            FD_ZERO(&readfds);
            FD_SET(fd, &readfds);

            timeout.tv_sec = DISCOVERY_TIMEOUT_SEC;
            timeout.tv_usec = 0;

            int ready = select(fd + 1, &readfds, NULL, NULL, &timeout);

            if (ready < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                break;
            }

            if (ready == 0)
            {
                break;
            }

            ssize_t received = recvfrom(
                fd,
                reply,
                sizeof(reply) - 1,
                0,
                (struct sockaddr *)&sender,
                &sender_len
            );

            if (received < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }

                break;
            }

            reply[received] = '\0';

            int tcp_port = 0;

            if (sscanf(reply, DISCOVERY_REPLY_FORMAT, &tcp_port) != 1 ||
                tcp_port <= 0 || tcp_port > 65535)
            {
                continue;
            }

            if (inet_ntop(
                    AF_INET,
                    &sender.sin_addr,
                    ip,
                    ip_size
                ) == NULL)
            {
                continue;
            }

            *port = tcp_port;

            close(fd);
            return 0;
        }
    }

    close(fd);

fallback:

    if (fallback_ip != NULL &&
        fallback_ip[0] != '\0' &&
        fallback_port > 0)
    {
        if (strlen(fallback_ip) >= ip_size)
        {
            return -1;
        }

        strcpy(ip, fallback_ip);
        *port = fallback_port;

        return 0;
    }

    return -1;
}