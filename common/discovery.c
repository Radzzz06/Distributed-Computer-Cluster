#include "discovery.h"
#include "protocol.h"
#include "log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

// Set by the caller (e.g. the client's Ctrl+C flag). When it becomes non-zero, discovery stops.
static volatile sig_atomic_t *cancel_flag = NULL;

void discovery_set_cancel_flag(volatile sig_atomic_t *flag)
{
    cancel_flag = flag;
}

static int cancelled(void)
{
    return cancel_flag != NULL && *cancel_flag;
}

// Returns 0 if the packet was sent
static int send_to_addr(int fd, struct in_addr addr, int discovery_port)
{
    struct sockaddr_in destination;

    memset(&destination, 0, sizeof(destination));
    destination.sin_family = AF_INET;
    destination.sin_port = htons(discovery_port);
    destination.sin_addr = addr;

    if (sendto(fd, DISCOVERY_REQ, strlen(DISCOVERY_REQ), 0, (struct sockaddr *)&destination, sizeof(destination)) < 0)
    {
        return -1;
    }
    return 0;
}

static void send_to(int fd, const char *ip, int discovery_port)
{
    struct in_addr addr;

    if (inet_pton(AF_INET, ip, &addr) != 1)
    {
        return;
    }
    if (send_to_addr(fd, addr, discovery_port) != 0)
    {
        log_line("discovery: send to %s failed: %s", ip, strerror(errno));
    }
}

// Broadcast to every network the machine is on
static void send_broadcasts(int fd, int discovery_port)
{
    struct ifaddrs *list = NULL;
    int sent = 0;

    if (getifaddrs(&list) == 0)
    {
        for (struct ifaddrs *ifa = list; ifa != NULL; ifa = ifa->ifa_next)
        {
            if (ifa->ifa_addr == NULL || ifa->ifa_addr->sa_family != AF_INET ||
                !(ifa->ifa_flags & IFF_UP) || !(ifa->ifa_flags & IFF_BROADCAST) ||
                (ifa->ifa_flags & IFF_LOOPBACK) || ifa->ifa_broadaddr == NULL)
            {
                continue;
            }

            struct in_addr bcast = ((struct sockaddr_in *)ifa->ifa_broadaddr)->sin_addr;
            if (send_to_addr(fd, bcast, discovery_port) == 0)
            {
                sent++;
            }
        }
        freeifaddrs(list);
    }

    struct in_addr all;
    all.s_addr = htonl(INADDR_BROADCAST);
    if (send_to_addr(fd, all, discovery_port) == 0)
    {
        sent++;
    }

    if (sent == 0)
    {
        log_line("discovery: no network to broadcast on (only this machine will be asked)");
    }
}

int discovery_find( char *ip, size_t ip_size, int *port, int discovery_port, const char *fallback_ip, int fallback_port)
{
    int fd;
    int retries;
    int broadcast = 1;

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

    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast) ) < 0)
    {
        close(fd);
        goto fallback;
    }

    for (retries = 0; retries < DISCOVERY_RETRIES; retries++)
    {
        if (cancelled())
        {
            close(fd);
            return -1;
        }

        log_line("discovery: looking for scheduler (try %d/%d)",retries + 1, DISCOVERY_RETRIES);

        send_broadcasts(fd, discovery_port);       // every laptop on the network
        send_to(fd, "127.0.0.1", discovery_port);  // this same laptop

        while (1)
        {
            if (cancelled())
            {
                close(fd);
                return -1;
            }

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

            ssize_t received = recvfrom( fd, reply, sizeof(reply) - 1, 0, (struct sockaddr *)&sender, &sender_len);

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

            if (sscanf(reply, DISCOVERY_REPLY_FORMAT, &tcp_port) != 1 || tcp_port <= 0 || tcp_port > 65535)
            {
                continue;
            }

            if (inet_ntop( AF_INET, &sender.sin_addr, ip, ip_size ) == NULL)
            {
                continue;
            }

            *port = tcp_port;

            log_line("discovery: scheduler found at %s:%d", ip, tcp_port);
            close(fd);
            return 0;
        }
    }

    close(fd);

fallback:

    if (fallback_ip != NULL && fallback_ip[0] != '\0' && fallback_port > 0)
    {
        if (strlen(fallback_ip) >= ip_size)
        {
            return -1;
        }

        strcpy(ip, fallback_ip);
        *port = fallback_port;

        log_line("discovery: No discovery reply, using fallback %s:%d", ip, fallback_port);
        return 0;
    }

    log_line("discovery: no reply and no fallback address given");
    return -1;
}

// SCHEDULER SIDE: discovery_serve()
typedef struct 
{
    int fd;          
    int tcp_port;  
} discovery_server_args_t;

static void strip_newline(char *s)
{
    size_t len = strlen(s);

    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r'))
    {
        s[--len] = '\0';
    }
}

static void *discovery_server_thread(void *arg)
{
    discovery_server_args_t args = *(discovery_server_args_t *)arg;
    free(arg);

    char reply[64];
    int reply_len = snprintf(reply, sizeof(reply),DISCOVERY_REPLY_FORMAT, args.tcp_port);

    while (1)
    {
        char request[128];
        struct sockaddr_in client;
        socklen_t client_len = sizeof(client);

        ssize_t received = recvfrom( args.fd, request, sizeof(request) - 1, 0, (struct sockaddr *)&client, &client_len);

        if (received < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            log_line("discovery: recvfrom failed: %s", strerror(errno));
            break;
        }

        request[received] = '\0';
        strip_newline(request);

        char client_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client.sin_addr, client_ip, sizeof(client_ip));

        if (strcmp(request, DISCOVERY_REQ) != 0)
        {
            log_line("discovery: ignored unknown packet from %s", client_ip);
            continue;
        }

        if (sendto (args.fd, reply, (size_t)reply_len, 0, (struct sockaddr *)&client, client_len) < 0)
        {
            log_line("discovery: reply to %s failed: %s",client_ip, strerror(errno));
        }
        else
        {
            log_line("discovery: answered %s (tcp port %d)",client_ip, args.tcp_port);
        }
    }

    close(args.fd);
    return NULL;
}

int discovery_serve(int discovery_port, int tcp_port)
{
    int fd;
    struct sockaddr_in address;
    pthread_t thread;

    if (discovery_port <= 0 || discovery_port > 65535 || tcp_port <= 0 || tcp_port > 65535)
    {
        return -1;
    }

    fd = socket(AF_INET, SOCK_DGRAM, 0);

    if (fd < 0)
    {
        log_line("discovery: socket failed: %s", strerror(errno));
        return -1;
    }

    // Allow restarting the scheduler right away
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    #ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));
    #endif

    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(discovery_port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0)
    {
        log_line("discovery: bind on UDP %d failed: %s", discovery_port, strerror(errno));
        close(fd);
        return -1;
    }

    discovery_server_args_t *args = malloc(sizeof(*args));

    if (args == NULL)
    {
        close(fd);
        return -1;
    }

    args->fd = fd;
    args->tcp_port = tcp_port;

    if (pthread_create(&thread, NULL, discovery_server_thread, args) != 0)
    {
        free(args);
        close(fd);
        return -1;
    }

    
    pthread_detach(thread);

    log_line("discovery: listening on UDP port %d, advertising TCP port %d",discovery_port, tcp_port);
    return 0;
}