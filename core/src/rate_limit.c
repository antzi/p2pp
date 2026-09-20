#include "p2pp/rate_limit.h"
#include <string.h>
#include <time.h>

void p2pp_rate_init(p2pp_rate_tracker_t *rt)
{
    memset(rt, 0, sizeof(*rt));
    rt->window_start = time(NULL);
}

void p2pp_rate_add(p2pp_rate_tracker_t *rt, size_t bytes)
{
    time_t now = time(NULL);
    int elapsed = (int)(now - rt->window_start);

    if (elapsed >= P2PP_RATE_WINDOW_S) {
        int skip = elapsed / P2PP_RATE_WINDOW_S;
        if (skip >= P2PP_RATE_BUCKETS) {
            memset(rt->bytes, 0, sizeof(rt->bytes));
            rt->count = 0;
        } else {
            for (int i = 0; i < skip; i++) {
                rt->head = (rt->head + 1) % P2PP_RATE_BUCKETS;
                rt->bytes[rt->head] = 0;
                if (rt->count > 0) rt->count--;
            }
        }
        rt->window_start = now - (elapsed % P2PP_RATE_WINDOW_S);
    }

    rt->bytes[rt->head] += bytes;
}

uint32_t p2pp_rate_get(const p2pp_rate_tracker_t *rt)
{
    size_t total = 0;
    for (int i = 0; i < P2PP_RATE_BUCKETS; i++) {
        total += rt->bytes[i];
    }
    return (uint32_t)(total / P2PP_RATE_WINDOW_S);
}

void p2pp_rate_limiter_init(p2pp_rate_limiter_t *rl,
                            uint32_t max_dl, uint32_t max_ul)
{
    memset(rl, 0, sizeof(*rl));
    rl->max_download_bps = max_dl;
    rl->max_upload_bps = max_ul;
    p2pp_rate_init(&rl->dl_tracker);
    p2pp_rate_init(&rl->ul_tracker);
}

int p2pp_rate_limiter_check_download(p2pp_rate_limiter_t *rl, size_t bytes)
{
    if (rl->max_download_bps == 0) return 1;
    uint32_t current = p2pp_rate_get(&rl->dl_tracker);
    return (current + bytes) <= rl->max_download_bps;
}

int p2pp_rate_limiter_check_upload(p2pp_rate_limiter_t *rl, size_t bytes)
{
    if (rl->max_upload_bps == 0) return 1;
    uint32_t current = p2pp_rate_get(&rl->ul_tracker);
    return (current + bytes) <= rl->max_upload_bps;
}

void p2pp_rate_limiter_consume_download(p2pp_rate_limiter_t *rl, size_t bytes)
{
    p2pp_rate_add(&rl->dl_tracker, bytes);
}

void p2pp_rate_limiter_consume_upload(p2pp_rate_limiter_t *rl, size_t bytes)
{
    p2pp_rate_add(&rl->ul_tracker, bytes);
}
