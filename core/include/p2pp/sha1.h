#ifndef P2PP_SHA1_H
#define P2PP_SHA1_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Legacy SHA-1 helper used for BitTorrent v1 compatibility (torrent
   infohashes and piece hashes). New internal integrity checks use SHA-256. */
void p2pp_sha1(const unsigned char *data, size_t len, unsigned char out[20]);

#ifdef __cplusplus
}
#endif

#endif
