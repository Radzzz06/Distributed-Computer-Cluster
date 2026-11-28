#ifndef CLIENT_COMMANDS_H
#define CLIENT_COMMANDS_H

#include <stddef.h>

// What the main loop should do with a typed line
typedef enum 
{
    CMD_SEND,     // valid: send the (maybe rewritten) line to the scheduler
    CMD_LOCAL,    // handled inside the client (help, empty line)
    CMD_INVALID,  // bad input: error already printed, send nothing
    CMD_EXIT      // user typed exit/quit
} cmd_result_t;

typedef struct
{
    char line[1024];   // line to send in MSG_CMD
    char name[32];     // command word
    int  follow_job;   // job id if this is "logs <id> -f", else 0
    int  wants_reply;  // 1 if the scheduler will answer this command
} cmd_t;

// Checks a typed line and fills *cmd. Prints its own error messages.
cmd_result_t commands_prepare(const char *input, cmd_t *cmd);

#endif
