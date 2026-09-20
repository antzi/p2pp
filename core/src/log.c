#include "p2pp/log.h"
#include <stdio.h>
#include <time.h>
#include <string.h>

static p2pp_log_level_t g_level = P2PP_LOG_INFO;
static FILE *g_logfile = NULL;

static const char *level_names[] = {
    "TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL"
};

void p2pp_log_set_level(p2pp_log_level_t level)
{
    g_level = level;
}

p2pp_log_level_t p2pp_log_get_level(void)
{
    return g_level;
}

int p2pp_log_set_file(const char *path)
{
    if (g_logfile) {
        fclose(g_logfile);
        g_logfile = NULL;
    }
    if (!path) return 0;

    g_logfile = fopen(path, "a");
    if (!g_logfile) return -1;
    return 0;
}

FILE *p2pp_log_get_file(void)
{
    return g_logfile;
}

void p2pp_log(p2pp_log_level_t level, const char *file, int line,
              const char *fmt, ...)
{
    if (level < g_level) return;

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);

    const char *base = strrchr(file, '/');
    if (!base) base = strrchr(file, '\\');
    if (base) base++; else base = file;

    /* Write to both stderr and log file */
    FILE *targets[2] = { stderr, g_logfile };
    int count = g_logfile ? 2 : 1;

    for (int i = 0; i < count; i++) {
        FILE *out = targets[i];
        if (!out) continue;

        fprintf(out, "%04d-%02d-%02d %02d:%02d:%02d [%-5s] %s:%d: ",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec,
                level_names[level], base, line);

        va_list args;
        va_start(args, fmt);
        vfprintf(out, fmt, args);
        va_end(args);

        fprintf(out, "\n");
        fflush(out);
    }
}
