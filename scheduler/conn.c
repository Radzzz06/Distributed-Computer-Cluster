#include "conn.h"
#include "commands.h"
#include "workers.h"
#include <ctype.h>

conn_t *conns[MAX_CONNS];

// sockets must never block the poll loop
static void set_nonblocking(int fd){
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

// new connection, its first message tells us what it is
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

// sends what fits now, the rest waits for pollout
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

// appends bytes to the write buffer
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

// queues one frame and tries to send it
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

// conn_send with a printf style payload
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

// open connection on this socket, or null
conn_t *conn_by_fd(int fd){
    if (fd < 0) return NULL;
    for (int i = 0; i < MAX_CONNS; i++) {
        if (conns[i] != NULL && !conns[i]->dead && conns[i]->fd == fd) return conns[i];
    }
    return NULL;
}

// marks it dead, conn_reap frees it later
void conn_close(conn_t *c){
    if (c == NULL || c->dead) return;
    c->dead = 1;
    // forget the fd now, a new connection may get the same number
    if (c->kind == CONN_WORKER) workers_conn_closed(c);
    if (c->kind == CONN_CLIENT) log_line("[SCHEDULER] Client '%s' disconnected", c->user);
    close(c->fd);
    c->fd = -1;
}

// frees dead connections, once per loop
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

// one pollfd per open connection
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

static int valid_username(const char *s){
    size_t len = strlen(s);
    if (len == 0 || len >= MAX_USER_LEN) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '_' && c != '-' && c != '.') return 0;
    }
    return 1;
}

// first message of a client: its username
static void client_login(conn_t *c, char *name){
    size_t len = strlen(name);
    while (len > 0 && (name[len - 1] == '\n' || name[len - 1] == '\r' || name[len - 1] == ' ')) name[--len] = '\0';

    if (!valid_username(name)) {
        conn_send_text(c, MSG_ERROR, "Username must be 1-%d characters (letters, digits, '_', '-', '.').", MAX_USER_LEN - 1);
        conn_close(c);
        return;
    }
    // two clients may share a name, both stay logged in
    c->kind = CONN_CLIENT;
    snprintf(c->user, sizeof(c->user), "%s", name);
    conn_send(c, MSG_LOGIN_OK, NULL, 0);
    log_line("[SCHEDULER] Client '%s' logged in from %s", c->user, c->addr);
}

// one complete frame from this connection
static void handle_frame(conn_t *c, uint8_t type, const unsigned char *payload, uint32_t len){
    // copy with a '\0' at the end so text payloads can use string functions
    char *text = malloc((size_t)len + 1);
    if (text == NULL) {
        conn_close(c);
        return;
    }
    if (len > 0) memcpy(text, payload, len);
    text[len] = '\0';

    if (c->kind == CONN_UNKNOWN) {
        // the first message tells us who is on the other end
        if (type == MSG_REGISTER && len >= sizeof(register_msg_t)) {
            register_msg_t m;
            memcpy(&m, payload, sizeof(m));
            workers_register(c, &m);
        } else if (type == MSG_LOGIN) {
            client_login(c, text);
        } else {
            conn_send_text(c, MSG_ERROR, "First message must be a login or a worker registration.");
            conn_close(c);
        }
    } else if (c->kind == CONN_WORKER) {
        workers_handle_msg(c, type, text, len);
    } else if (type == MSG_CMD) {
        commands_handle(c, text);
    } else {
        conn_send_text(c, MSG_ERROR, "Unexpected message type %d.", type);
    }
    free(text);
}

// reads what arrived and handles every complete frame
static int read_frames(conn_t *c){
    if (c->rcap - c->rlen < READ_CHUNK) {
        size_t cap = c->rcap ? c->rcap * 2 : 2 * READ_CHUNK;
        unsigned char *p = realloc(c->rbuf, cap);
        if (p == NULL) return -1;
        c->rbuf = p;
        c->rcap = cap;
    }

    ssize_t n = recv(c->fd, c->rbuf + c->rlen, c->rcap - c->rlen, 0);
    if (n == 0) return -1;
    if (n < 0) return (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    c->rlen += (size_t)n;

    // handle every complete frame: <1 byte type> <4 byte length> <payload>
    size_t off = 0;
    while (!c->dead && c->rlen - off >= 5) {
        uint32_t be;
        memcpy(&be, c->rbuf + off + 1, 4);
        uint32_t plen = ntohl(be);
        if (plen > MAX_FRAME_SIZE) return -1;
        if (c->rlen - off < 5 + (size_t)plen) break;

        handle_frame(c, c->rbuf[off], c->rbuf + off + 5, plen);
        off += 5 + plen;
    }
    if (off > 0 && !c->dead) {
        memmove(c->rbuf, c->rbuf + off, c->rlen - off);
        c->rlen -= off;
    }
    return 0;
}

// poll says this socket is ready
void conn_handle_poll(conn_t *c, short revents){
    if (c->dead) return;

    if (revents & POLLOUT) {
        if (flush_writes(c) < 0) {
            conn_close(c);
            return;
        }
    }
    if (revents & (POLLIN | POLLHUP | POLLERR)) {
        if (read_frames(c) < 0) conn_close(c);
    }
}
