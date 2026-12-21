#ifndef P2PP_SHA1_COMPAT_H
#define P2PP_SHA1_COMPAT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Small self-contained SHA-1 used by the core protocol paths that do not
   otherwise need OpenSSL (for example Android builds). */
void p2pp_sha1(const unsigned char *data, size_t len, unsigned char out[20]);

#ifdef __cplusplus
}
#endif

#endif
