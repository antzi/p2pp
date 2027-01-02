#ifndef P2PP_SHA1_H
#define P2PP_SHA1_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Legacy SHA-1 helper used for BitTorrent v1 compatibility (torrent
   infohashes and piece hashes). New internal integrity checks use SHA-256. */
typedef struct {
    uint32_t h[5];
    uint64_t total;
    unsigned char buf[64];
    size_t buflen;
} p2pp_sha1_ctx;

void p2pp_sha1_init(p2pp_sha1_ctx *ctx);
void p2pp_sha1_update(p2pp_sha1_ctx *ctx,
                      const unsigned char *data, size_t len);
void p2pp_sha1_final(p2pp_sha1_ctx *ctx, unsigned char out[20]);
void p2pp_sha1(const unsigned char *data, size_t len, unsigned char out[20]);

#ifdef __cplusplus
}
#endif

#endif
