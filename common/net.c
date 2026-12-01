#define _POSIX_C_SOURCE 200112L
#include "net.h"

// calls send until everything is out
int send_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    size_t sent = 0;

    while (sent < n)
    {
        int flags = 0;

#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif

        ssize_t result = send(fd, p + sent, n - sent, flags);

        if (result < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            return -1;
        }

        if (result == 0)
        {
            return -1;
        }

        sent += result;
    }

    return 0;
}

// calls recv until n bytes arrived
int recv_all(int fd, void *buf, size_t n)
{
    char *p = buf;
    size_t received = 0;

    while (received < n)
    {
        ssize_t result = recv(
            fd,
            p + received,
            n - received,
            0
        );

        if (result < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            return -1;
        }

        if (result == 0)
        {
            return -1;
        }

        received += result;
    }

    return 0;
}

// one frame: 1 byte type, 4 byte length, payload
int msg_send(int fd, uint8_t type, const void *payload, uint32_t plen)
{
    uint32_t length = htonl(plen);

    if (plen > MAX_FRAME_SIZE)
    {
        return -1;
    }

    if (plen > 0 && payload == NULL)
    {
        return -1;
    }

    unsigned char header[5];
    header[0] = type;
    memcpy(header + 1, &length, sizeof(length));

    if (send_all(fd, header, sizeof(header)) < 0)
    {
        return -1;
    }

    if (plen > 0)
    {
        if (send_all(fd, payload, plen) < 0)
        {
            return -1;
        }
    }

    return 0;
}

// reads one frame, the caller frees the payload
int msg_recv(
    int fd,
    uint8_t *type,
    void **payload,
    uint32_t *plen
)
{
    uint32_t length;

    if (type == NULL || payload == NULL || plen == NULL)
    {
        return -1;
    }

    *payload = NULL;
    *plen = 0;

    if (recv_all(fd, type, sizeof(*type)) < 0)
    {
        return -1;
    }

    if (recv_all(fd, &length, sizeof(length)) < 0)
    {
        return -1;
    }

    length = ntohl(length);

    if (length > MAX_FRAME_SIZE)
    {
        return -1;
    }

    if (length > 0)
    {
        *payload = malloc(length);

        if (*payload == NULL)
        {
            return -1;
        }

        if (recv_all(fd, *payload, length) < 0)
        {
            free(*payload);
            *payload = NULL;

            return -1;
        }
    }

    *plen = length;

    return 0;
}

// tcp socket listening on port
int net_listen(int port)
{
    int fd;
    int opt = 1;

    struct sockaddr_in address;

    if (port <= 0 || port > 65535)
    {
        return -1;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0)
    {
        return -1;
    }

    setsockopt(
        fd,
        SOL_SOCKET,
        SO_REUSEADDR,
        &opt,
        sizeof(opt)
    );

    memset(&address, 0, sizeof(address));

    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0)
    {
        close(fd);
        return -1;
    }

    if (listen(fd, 64) < 0)
    {
        close(fd);
        return -1;
    }

    return fd;
}

// connects to host:port, -1 on failure
int net_connect(const char *host, int port)
{
    int fd;
    struct addrinfo hints;
    struct addrinfo *result;
    struct addrinfo *current;

    char port_str[16];

    if (host == NULL || port <= 0 || port > 65535)
    {
        return -1;
    }

    snprintf(port_str, sizeof(port_str), "%d", port);

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(host, port_str, &hints, &result) != 0)
    {
        return -1;
    }

    fd = -1;

    for (current = result; current != NULL; current = current->ai_next)
    {
        fd = socket(
            current->ai_family,
            current->ai_socktype,
            current->ai_protocol
        );

        if (fd < 0)
        {
            continue;
        }

        if (connect(fd, current->ai_addr, current->ai_addrlen) == 0)
        {
            break;
        }

        close(fd);
        fd = -1;
    }

    freeaddrinfo(result);

    return fd;
}