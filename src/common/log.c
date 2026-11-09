#include "log.h"

void log_line(const char *fmt, ...) {
    time_t now = time(NULL);
    struct tm tm; localtime_r(&now, &tm);
    printf("[%02d:%02d:%02d] ", tm.tm_hour, tm.tm_min, tm.tm_sec);
    va_list ap; va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}
