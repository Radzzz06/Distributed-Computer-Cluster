#include "commands.h"

void commands_handle(conn_t *c, char *line)
{
    (void)line;
    conn_send_text(c, MSG_ERROR, "Unknown command.");
}
