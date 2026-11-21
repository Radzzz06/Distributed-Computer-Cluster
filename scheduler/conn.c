#include "conn.h"

conn_t *conns[MAX_CONNS];

static void set_nonblocking(int fd){
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

void conn_accept(int listen_fd){
    struct sockaddr_in sa;
    socklen_t salen = sizeof(sa);
    int fd = accept(listen_fd, (struct sockaddr *)&sa, &salen);
    if (fd < 0) return;

    int slot = -1;
    for (int i = 0; i < MAX_CONNS; i++) {
        if (conns[i] == NULL) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        log_line("[SCHEDULER] Too many connections, refusing one");
        close(fd);
        return;
    }

    conn_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        close(fd);
        return;
    }
    set_nonblocking(fd);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    c->fd = fd;
    c->kind = CONN_UNKNOWN;
    inet_ntop(AF_INET, &sa.sin_addr, c->addr, sizeof(c->addr));
    conns[slot] = c;
}

static int flush_writes(conn_t *c){
    while (c->woff < c->wlen) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags = MSG_NOSIGNAL;
#endif
        ssize_t n = send(c->fd, c->wbuf + c->woff, c->wlen - c->woff, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        c->woff += (size_t)n;
    }
    c->woff = c->wlen = 0;
    return 0;
}

static int queue_bytes(conn_t *c, const void *data, size_t n){
    if (c->wlen - c->woff + n > MAX_WRITE_BACKLOG) return -1;
    if (c->woff > 0 && c->wlen + n > c->wcap) {
        memmove(c->wbuf, c->wbuf + c->woff, c->wlen - c->woff);
        c->wlen -= c->woff;
        c->woff = 0;
    }
    if (c->wlen + n > c->wcap) {
        size_t cap = c->wcap ? c->wcap : 4096;
        while (cap < c->wlen + n) cap *= 2;
        unsigned char *p = realloc(c->wbuf, cap);
        if (p == NULL) return -1;
        c->wbuf = p;
        c->wcap = cap;
    }
    memcpy(c->wbuf + c->wlen, data, n);
    c->wlen += n;
    return 0;
}

int conn_send(conn_t *c, uint8_t type, const void *payload, uint32_t plen){
    if (c == NULL || c->dead || plen > MAX_FRAME_SIZE) return -1;

    unsigned char head[5];
    uint32_t be = htonl(plen);
    head[0] = type;
    memcpy(head + 1, &be, 4);

    if (queue_bytes(c, head, sizeof(head)) < 0 ||
        (plen > 0 && queue_bytes(c, payload, plen) < 0)) {
        log_line("[SCHEDULER] Connection %s is too far behind, closing it", c->addr);
        conn_close(c);
        return -1;
    }
    if (flush_writes(c) < 0) {
        conn_close(c);
        return -1;
    }
    return 0;
}

int conn_send_text(conn_t *c, uint8_t type, const char *fmt, ...){
    char buf[MAX_TEXT_PAYLOAD];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    return conn_send(c, type, buf, (uint32_t)n);
}

void conn_close(conn_t *c){
    if (c == NULL || c->dead) return;
    c->dead = 1;
    close(c->fd);
    c->fd = -1;
}

void conn_reap(void){
    for (int i = 0; i < MAX_CONNS; i++) {
        if (conns[i] != NULL && conns[i]->dead) {
            free(conns[i]->rbuf);
            free(conns[i]->wbuf);
            free(conns[i]);
            conns[i] = NULL;
        }
    }
}

int conn_fill_pollfds(struct pollfd *pfds, conn_t **map){
    int n = 0;
    for (int i = 0; i < MAX_CONNS; i++) {
        conn_t *c = conns[i];
        if (c == NULL || c->dead) continue;
        pfds[n].fd = c->fd;
        pfds[n].events = POLLIN;
        if (c->woff < c->wlen) pfds[n].events |= POLLOUT;
        pfds[n].revents = 0;
        map[n] = c;
        n++;
    }
    return n;
}
