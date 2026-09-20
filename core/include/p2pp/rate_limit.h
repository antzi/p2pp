#ifndef P2PP_RATE_LIMIT_H
#define P2PP_RATE_LIMIT_H

#include <stdint.h>
#include <stddef.h>
#include <time.h>

#define P2PP_RATE_WINDOW_S   10
#define P2PP_RATE_BUCKETS    8

typedef struct {
    size_t bytes[P2PP_RATE_BUCKETS];
    int head;
    int count;
    time_t window_start;
} p2pp_rate_tracker_t;

void p2pp_rate_init(p2pp_rate_tracker_t *rt);
void p2pp_rate_add(p2pp_rate_tracker_t *rt, size_t bytes);
uint32_t p2pp_rate_get(const p2pp_rate_tracker_t *rt);

typedef struct {
    uint32_t max_download_bps;
    uint32_t max_upload_bps;
    p2pp_rate_tracker_t dl_tracker;
    p2pp_rate_tracker_t ul_tracker;
} p2pp_rate_limiter_t;

void p2pp_rate_limiter_init(p2pp_rate_limiter_t *rl,
                            uint32_t max_dl, uint32_t max_ul);
int p2pp_rate_limiter_check_download(p2pp_rate_limiter_t *rl, size_t bytes);
int p2pp_rate_limiter_check_upload(p2pp_rate_limiter_t *rl, size_t bytes);
void p2pp_rate_limiter_consume_download(p2pp_rate_limiter_t *rl, size_t bytes);
void p2pp_rate_limiter_consume_upload(p2pp_rate_limiter_t *rl, size_t bytes);

#endif
