#ifndef P2PP_LOG_H
#define P2PP_LOG_H

#include <stdarg.h>
#include <stdio.h>

typedef enum {
    P2PP_LOG_TRACE,
    P2PP_LOG_DEBUG,
    P2PP_LOG_INFO,
    P2PP_LOG_WARN,
    P2PP_LOG_ERROR,
    P2PP_LOG_FATAL,
} p2pp_log_level_t;

void p2pp_log_set_level(p2pp_log_level_t level);
p2pp_log_level_t p2pp_log_get_level(void);

/* Redirect log output to a file (in addition to stderr).
 * If path is NULL, closes the log file and logs only to stderr. */
int p2pp_log_set_file(const char *path);

/* Get the current log file handle (NULL if no file logging). */
FILE *p2pp_log_get_file(void);

/* Cap the log file size; when the active file would exceed max_bytes it is
 * rotated to <path>.1 and a fresh file is started. 0 disables the cap.
 * Default is 10 MiB (override with P2PP_LOG_MAX_BYTES). */
void p2pp_log_set_max_bytes(size_t max_bytes);
size_t p2pp_log_get_max_bytes(void);

void p2pp_log(p2pp_log_level_t level, const char *file, int line,
              const char *fmt, ...);

#define P2PP_LOG(level, ...) \
    p2pp_log(level, __FILE__, __LINE__, __VA_ARGS__)

#define P2PP_TRACE(...) P2PP_LOG(P2PP_LOG_TRACE, __VA_ARGS__)
#define P2PP_DEBUG(...) P2PP_LOG(P2PP_LOG_DEBUG, __VA_ARGS__)
#define P2PP_INFO(...)  P2PP_LOG(P2PP_LOG_INFO, __VA_ARGS__)
#define P2PP_WARN(...)  P2PP_LOG(P2PP_LOG_WARN, __VA_ARGS__)
#define P2PP_ERROR(...) P2PP_LOG(P2PP_LOG_ERROR, __VA_ARGS__)
#define P2PP_FATAL(...) P2PP_LOG(P2PP_LOG_FATAL, __VA_ARGS__)

#endif
