#ifndef CLIENT_DISPLAY_H
#define CLIENT_DISPLAY_H

#include <stdint.h>


void display_prompt(void);                       
void display_info(const char *fmt, ...)         
    __attribute__((format(printf, 1, 2)));
void display_help(void);

// Scheduler messages
void display_event(const char *text, uint32_t len);
void display_error(const char *text, uint32_t len);
void display_reply(const char *text, uint32_t len, const char *last_cmd);


// MSG_LOG_DATA payload is "<job_id> <0|1>\n<bytes>"
// Prints the bytes, fills *job_id, returns the finished flag (0/1), or -1 if malformed
int display_log_data(const char *payload, uint32_t len, int *job_id);

// Job output may stop mid-line; this prints a newline only if needed
void display_end_line(void);

#endif
