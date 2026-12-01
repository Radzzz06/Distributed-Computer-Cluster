#include "conn.h"
#include "cron.h"
#include "sched.h"
#include "workers.h"
#include "../common/discovery.h"
#include "../common/net.h"

#include <signal.h>
#include <time.h>

static void usage(const char *prog){
    fprintf(stderr, "Usage: %s <port> <FIFO|PRIORITY> [-discovery-port <port>]\n", prog);
}

// port number 1-65535, or -1
static int parse_port(const char *s){
    char *end;
    long p = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || p < 1 || p > 65535) return -1;
    return (int)p;
}

// runs about once a second, whatever else is going on
static void every_second(void){
    cron_tick();
    sched_request_pass();
}

// listen, start discovery, then run the poll loop
int main(int argc, char *argv[]){
    if (argc != 3 && argc != 5) {
        usage(argv[0]);
        return 1;
    }

    int port = parse_port(argv[1]);
    int discovery_port = DISCOVERY_PORT;
    if (argc == 5) {
        if (strcmp(argv[3], "-discovery-port") != 0) {
            usage(argv[0]);
            return 1;
        }
        discovery_port = parse_port(argv[4]);
    }
    if (port < 0 || discovery_port < 0) {
        fprintf(stderr, "Ports must be 1-65535.\n");
        return 1;
    }

    if (strcmp(argv[2], "FIFO") == 0) sched_init(ALGO_FIFO);
    else if (strcmp(argv[2], "PRIORITY") == 0) sched_init(ALGO_PRIORITY);
    else {
        usage(argv[0]);
        return 1;
    }

    // a client vanishing mid-send must not kill the scheduler
    signal(SIGPIPE, SIG_IGN);

    int listen_fd = net_listen(port);
    if (listen_fd < 0) {
        fprintf(stderr, "Could not listen on port %d: %s\n", port, strerror(errno));
        return 1;
    }
    log_line("[SCHEDULER] Started on port %d. Algorithm: %s", port, sched_algo_name());

    if (discovery_serve(discovery_port, port) == 0) log_line("[SCHEDULER] Discovery responder listening on UDP port %d.", discovery_port);
    else log_line("[SCHEDULER] Discovery responder could not start on UDP port %d, use the fallback address.", discovery_port);

    log_line("[SCHEDULER] Listening for incoming connections...");

    struct pollfd pfds[MAX_CONNS + 1];
    conn_t *map[MAX_CONNS + 1];
    time_t last_tick = time(NULL);

    while (1) {
        pfds[0].fd = listen_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        int n = 1 + conn_fill_pollfds(pfds + 1, map + 1);

        int ready = poll(pfds, (nfds_t)n, 200);
        if (ready < 0 && errno != EINTR) {
            perror("poll");
            break;
        }

        if (ready > 0) {
            if (pfds[0].revents & POLLIN) conn_accept(listen_fd);
            for (int i = 1; i < n; i++) {
                if (pfds[i].revents != 0) conn_handle_poll(map[i], pfds[i].revents);
            }
        }

        workers_check_heartbeats();

        time_t now = time(NULL);
        if (now != last_tick) {
            last_tick = now;
            every_second();
        }

        sched_run_if_needed();
        conn_reap();
    }

    close(listen_fd);
    return 0;
}
