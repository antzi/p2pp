#include "p2pp/log.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

#define P2PP_LOG_DEFAULT_MAX_BYTES (10u * 1024u * 1024u)
#define P2PP_LOG_LINE_MAX 4096

static p2pp_log_level_t g_level = P2PP_LOG_INFO;
static FILE *g_logfile = NULL;
static char g_log_path[1024];
static size_t g_log_size = 0;
static size_t g_max_bytes = P2PP_LOG_DEFAULT_MAX_BYTES;
static int g_max_bytes_explicit = 0;
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;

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

void p2pp_log_set_max_bytes(size_t max_bytes)
{
    pthread_mutex_lock(&g_log_mutex);
    g_max_bytes = max_bytes;
    g_max_bytes_explicit = 1;
    pthread_mutex_unlock(&g_log_mutex);
}

size_t p2pp_log_get_max_bytes(void)
{
    return g_max_bytes;
}

static size_t env_log_max_bytes(void)
{
    const char *v = getenv("P2PP_LOG_MAX_BYTES");
    if (!v || !*v)
        return P2PP_LOG_DEFAULT_MAX_BYTES;
    char *end = NULL;
    unsigned long long n = strtoull(v, &end, 10);
    if (!end || *end != '\0' || n < 1024)
        return P2PP_LOG_DEFAULT_MAX_BYTES;
    if (n > (1ULL << 40))
        n = (1ULL << 40);
    return (size_t)n;
}

int p2pp_log_set_file(const char *path)
{
    pthread_mutex_lock(&g_log_mutex);
    if (g_logfile) {
        fclose(g_logfile);
        g_logfile = NULL;
    }
    g_log_path[0] = '\0';
    g_log_size = 0;
    if (!path) {
        pthread_mutex_unlock(&g_log_mutex);
        return 0;
    }
    if (strlen(path) >= sizeof(g_log_path)) {
        pthread_mutex_unlock(&g_log_mutex);
        return -1;
    }
    if (!g_max_bytes_explicit)
        g_max_bytes = env_log_max_bytes();
    strncpy(g_log_path, path, sizeof(g_log_path) - 1);
    g_logfile = fopen(path, "a");
    if (!g_logfile) {
        g_log_path[0] = '\0';
        pthread_mutex_unlock(&g_log_mutex);
        return -1;
    }
    if (fseek(g_logfile, 0, SEEK_END) == 0) {
        long pos = ftell(g_logfile);
        if (pos > 0)
            g_log_size = (size_t)pos;
    }
    pthread_mutex_unlock(&g_log_mutex);
    return 0;
}

FILE *p2pp_log_get_file(void)
{
    return g_logfile;
}

static void rotate_log_locked(void)
{
    if (!g_logfile || !g_log_path[0])
        return;
    fclose(g_logfile);
    g_logfile = NULL;
    char backup[sizeof(g_log_path) + 8];
    snprintf(backup, sizeof(backup), "%s.1", g_log_path);
    (void)rename(g_log_path, backup);
    g_logfile = fopen(g_log_path, "a");
    g_log_size = 0;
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

    char buf[P2PP_LOG_LINE_MAX];
    int prefix = snprintf(buf, sizeof(buf),
                          "%04d-%02d-%02d %02d:%02d:%02d [%-5s] %s:%d: ",
                          tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                          tm.tm_hour, tm.tm_min, tm.tm_sec,
                          level_names[level], base, line);
    if (prefix < 0)
        prefix = 0;
    if ((size_t)prefix >= sizeof(buf))
        prefix = (int)sizeof(buf) - 1;

    size_t used = (size_t)prefix;
    va_list args;
    va_start(args, fmt);
    int body = vsnprintf(buf + used, sizeof(buf) - used, fmt, args);
    va_end(args);
    if (body > 0) {
        size_t add = (size_t)body;
        if (add > sizeof(buf) - used - 2)
            add = sizeof(buf) - used - 2;
        used += add;
    }
    if (used + 1 < sizeof(buf)) {
        buf[used++] = '\n';
        buf[used] = '\0';
    }

    pthread_mutex_lock(&g_log_mutex);
    fwrite(buf, 1, used, stderr);
    fflush(stderr);
    if (g_logfile) {
        if (g_max_bytes > 0 && g_log_size > 0 &&
            used > g_max_bytes - (g_log_size > g_max_bytes ? g_max_bytes : g_log_size)) {
            rotate_log_locked();
        }
        if (g_logfile) {
            size_t written = fwrite(buf, 1, used, g_logfile);
            g_log_size += written;
            fflush(g_logfile);
        }
    }
    pthread_mutex_unlock(&g_log_mutex);
}
