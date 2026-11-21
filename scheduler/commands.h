#ifndef SCHED_COMMANDS_H
#define SCHED_COMMANDS_H

#include "conn.h"
#include <string.h>

void commands_handle(conn_t *c, char *line);

#endif
