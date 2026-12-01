#include "log.h"
#include <string.h>

// one line with a [hh:mm:ss] timestamp, used by every component
void log_line(const char *fmt, ...) {
    char line[4096];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    size_t n = strftime(line, sizeof(line), "[%H:%M:%S] ", &tm);

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
    va_end(ap);
    n = strlen(line);
    line[n++] = '\n';
    
    flockfile(stdout);
    fwrite(line, 1, n, stdout);
    fflush(stdout);
    funlockfile(stdout);
}
