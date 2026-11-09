#ifndef LOG_H
#define LOG_H
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
