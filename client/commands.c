// Checks what the user typed BEFORE it goes to the scheduler, so simple mistakes get a quick, clear error message

#include "commands.h"
#include "display.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TOKENS 64

// Splits line into words. Returns the number of words
static int split_words(char *line, char *words[], int max_words)
{
    int count = 0;
    char *save = NULL;
    char *word = strtok_r(line, " \t\r\n", &save);

    while (word != NULL && count < max_words)
    {
        words[count++] = word;
        word = strtok_r(NULL, " \t\r\n", &save);
    }
    return count;
}

// Reads a whole-number string. Returns 1 if ok, 0 if not a number
static int parse_int(const char *text, int *value)
{
    char *end;
    long n = strtol(text, &end, 10);

    if (text[0] == '\0' || *end != '\0' || n < INT_MIN || n > INT_MAX)
    {
        return 0;
    }
    *value = (int)n;
    return 1;
}

// Checks "1,2,g3" style dependency lists
static int valid_depends_list(const char *list)
{
    char copy[256];
    snprintf(copy, sizeof(copy), "%s", list);

    char *save = NULL;
    char *item = strtok_r(copy, ",", &save);
    if (item == NULL) 
    {
        return 0;
    }

    while (item != NULL)
    {
        int id;
        const char *num = (item[0] == 'g') ? item + 1 : item;   // "g3" means group 3
        if (!parse_int(num, &id) || id <= 0)
        {
            return 0;
        }
        item = strtok_r(NULL, ",", &save);
    }
    return 1;
}

// Appends " word" to out (safely)
static void append_word(char *out, size_t size, const char *word)
{
    size_t used = strlen(out);
    if (used > 0 && used < size - 1) 
    {
        out[used++] = ' ';
        out[used] = '\0';
    }
    for (const char *p = word; *p != '\0' && used + 2 < size; p++)
    {
        if (*p == ' ' || *p == '\t')
        {
            out[used++] = '\\';
        }
        out[used++] = *p;
    }
    out[used] = '\0';
}

// Is this word one of the submit flags?
static int is_submit_flag(const char *w)
{
    const char *flags[] = { "-cores", "-ram", "-time", "-prio", "-gpu", "-depends-on", "-group", "-every", "-preemptible", NULL };
    for (int i = 0; flags[i] != NULL; i++) 
    {
        if (strcmp(w, flags[i]) == 0) return 1;
    }
    return 0;
}

// Validates "submit ..." and rewrites the binary path to an absolute path
static cmd_result_t prepare_submit(char *words[], int n, cmd_t *cmd)
{
    if (n < 2 || is_submit_flag(words[1])) 
    {
        display_info("Usage: submit <binary> -cores N -ram MB -time SEC -prio 1-3 [options]");
        return CMD_INVALID;
    }

    // The scheduler may run in a different folder, so turn "./prog" into "/full/path/prog"
    // A bare name like "ls" has no '/', so it is left alone (found through PATH)
    char binary[PATH_MAX];
    snprintf(binary, sizeof(binary), "%s", words[1]);
    if (strchr(words[1], '/') != NULL) 
    {
        // Resolve it when the file is on this machine. Otherwise send the path as typed: the scheduler may be on another laptop where it does exist.
        char resolved[PATH_MAX];
        if (realpath(words[1], resolved) != NULL)
        {
            snprintf(binary, sizeof(binary), "%s", resolved);
        }
    }

    snprintf(cmd->line, sizeof(cmd->line), "submit");
    append_word(cmd->line, sizeof(cmd->line), binary);

    int i = 2;

    // Words between the binary and the first flag are the program's own arguments
    while (i < n && !is_submit_flag(words[i])) 
    {
        append_word(cmd->line, sizeof(cmd->line), words[i]);
        i++;
    }

    int has_cores = 0, has_ram = 0, has_time = 0, has_prio = 0;
    int has_every = 0, has_depends = 0;

    for (; i < n; i++) 
    {
        const char *flag = words[i];

        // -preemptible is the only flag without a value
        if (strcmp(flag, "-preemptible") == 0) 
        {
            append_word(cmd->line, sizeof(cmd->line), flag);
            continue;
        }

        if (!is_submit_flag(flag)) 
        {
            display_info("Error: unknown option '%s'.", flag);
            return CMD_INVALID;
        }
        if (i + 1 >= n) 
        {
            display_info("Error: %s needs a value.", flag);
            return CMD_INVALID;
        }

        const char *value = words[++i];
        int v = 0;

        if (strcmp(flag, "-depends-on") == 0) 
        {
            if (!valid_depends_list(value)) 
            {
                display_info("Error: -depends-on expects a list like 1,2,g3.");
                return CMD_INVALID;
            }
            has_depends = 1;
        } 
        else 
        {
            // Every other flag takes a number
            if (!parse_int(value, &v)) {
                display_info("Error: %s expects a number, got '%s'.", flag, value);
                return CMD_INVALID;
            }

            if (strcmp(flag, "-cores") == 0)
                { has_cores = 1; if (v < 1) goto bad_range;}
            else if (strcmp(flag, "-ram") == 0)
                { has_ram = 1;   if (v < 1) goto bad_range;}
            else if (strcmp(flag, "-time") == 0)  
                { has_time = 1;  if (v < 1) goto bad_range;}
            else if (strcmp(flag, "-prio") == 0)
                { has_prio = 1;  if (v < 1 || v > 3) goto bad_range;}
            else if (strcmp(flag, "-gpu") == 0)   
                { if (v < 0) goto bad_range;}
            else if (strcmp(flag, "-group") == 0) 
                { if (v < 1) goto bad_range;}
            else if (strcmp(flag, "-every") == 0) 
                { has_every = 1; if (v < 1) goto bad_range;}
        }

        append_word(cmd->line, sizeof(cmd->line), flag);
        append_word(cmd->line, sizeof(cmd->line), value);
        continue;

    bad_range:
        display_info("Error: value %d is out of range for %s.", v, flag);
        return CMD_INVALID;
    }

    if (!has_cores || !has_ram || !has_time || !has_prio) 
    {
        display_info("Error: -cores, -ram, -time and -prio are all required.");
        return CMD_INVALID;
    }

    // A cron template can't have dependencies
    if (has_every && has_depends) 
    {
        display_info("Error: -every cannot be combined with -depends-on.");
        return CMD_INVALID;
    }

    return CMD_SEND;
}

// For commands that take exactly one positive id: status, cancel, migrate, cancel-cron
static cmd_result_t prepare_one_id(char *words[], int n, cmd_t *cmd)
{
    int id;

    if (n != 2 || !parse_int(words[1], &id) || id <= 0) 
    {
        display_info("Usage: %s <id>", words[0]);
        return CMD_INVALID;
    }
    snprintf(cmd->line, sizeof(cmd->line), "%s %d", words[0], id);
    return CMD_SEND;
}

static cmd_result_t prepare_logs(char *words[], int n, cmd_t *cmd)
{
    int id;
    int follow = (n == 3 && strcmp(words[2], "-f") == 0);

    if ((n != 2 && !follow) || !parse_int(words[1], &id) || id <= 0) 
    {
        display_info("Usage: logs <job_id> [-f]");
        return CMD_INVALID;
    }

    snprintf(cmd->line, sizeof(cmd->line), "logs %d%s", id, follow ? " -f" : "");
    cmd->follow_job = follow ? id : 0;
    return CMD_SEND;
}

cmd_result_t commands_prepare(const char *input, cmd_t *cmd)
{
    char copy[1024];
    char *words[MAX_TOKENS];

    memset(cmd, 0, sizeof(*cmd));
    snprintf(copy, sizeof(copy), "%s", input);

    int n = split_words(copy, words, MAX_TOKENS);
    if (n == 0) {
        return CMD_LOCAL;   // empty line, just show the prompt again
    }

    snprintf(cmd->name, sizeof(cmd->name), "%s", words[0]);
    cmd->wants_reply = 1;

    const char *c = words[0];

    if (strcmp(c, "exit") == 0 || strcmp(c, "quit") == 0) 
    {
        return CMD_EXIT;
    }
    if (strcmp(c, "help") == 0) 
    {
        display_help();
        return CMD_LOCAL;
    }
    if (strcmp(c, "nodes") == 0 || strcmp(c, "crons") == 0) 
    {
        if (n != 1) 
        {
            display_info("Usage: %s", c);
            return CMD_INVALID;
        }
        snprintf(cmd->line, sizeof(cmd->line), "%s", c);
        return CMD_SEND;
    }
    if (strcmp(c, "submit") == 0) 
    {
        return prepare_submit(words, n, cmd);
    }
    if (strcmp(c, "logs") == 0) 
    {
        return prepare_logs(words, n, cmd);
    }
    if (strcmp(c, "status") == 0 || strcmp(c, "cancel") == 0 || strcmp(c, "migrate") == 0 || strcmp(c, "cancel-cron") == 0) 
    {
        return prepare_one_id(words, n, cmd);
    }

    display_info("Unknown command '%s'. Type 'help' for the list.", c);
    return CMD_INVALID;
}
